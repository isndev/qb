#!/usr/bin/env bash
set -euo pipefail
export DEBIAN_FRONTEND="${DEBIAN_FRONTEND:-noninteractive}"

LLVM_VERSION="${LLVM_VERSION:-22}"

# apt on a hosted runner, bounded three ways.
#
# Measured twice on the sibling repo's identical step, and the first diagnosis was wrong. The
# step produced ZERO output between the command echo and the cancellation twenty minutes later
# -- not one `Hit:` or `Get:` line -- so it was never fetching: it was waiting on the dpkg/apt
# lock that unattended-upgrades holds while a fresh runner settles, and apt waits for that
# FOREVER by default. Acquire::http::Timeout, the first fix, bounds network fetches and so
# changed nothing; the second run timed out at 20m11s exactly like the first.
#
# DPkg::Lock::Timeout makes apt give up on the lock rather than wait. `timeout` caps the call
# whatever the reason it hangs, which is the guard that does not depend on the diagnosis being
# right. Only then does retrying mean anything, because the first two guarantee there is a
# second turn. `sudo timeout`, never `timeout sudo`: the latter signals sudo, which need not
# pass it on to the apt-get it spawned, so the call would look bounded and not be.
APT_LOCK_OPTS=(-o DPkg::Lock::Timeout=120 -o Acquire::Retries=3)

#
# Three attempts at most, 15 s then 30 s apart -- never a pause after the third -- each failure saying what apt said
# last: its last `E:` line, or `timeout`'s "timed out after <limit> s".
apt_retry() {
  local attempt limit=300 rc out last=""
  [ "${1:-}" = install ] && limit=420
  out="$(mktemp)"
  for attempt in 1 2 3; do
    rc=0
    "${SUDO[@]}" timeout "$limit" apt-get "${APT_LOCK_OPTS[@]}" "$@" 2>&1 | tee "${out}" || rc=$?
    if ((rc == 0)); then
      rm -f "${out}"
      return 0
    fi
    if ((rc == 124)); then
      last="timed out after ${limit} s"
    else
      last="$(grep -E '^E: ' "${out}" | tail -n 1 || true)"
      last="${last:-apt-get exit ${rc}}"
    fi
    if ((attempt < 3)); then
      echo "::warning::apt-get $1 failed (attempt ${attempt}/3): ${last}; again in $((attempt * 15)) s" >&2
      sleep $((attempt * 15))
    fi
  done
  rm -f "${out}"
  echo "::error::apt-get $1 failed three times, the last -- ${last}" >&2
  return 1
}

install_gcc=false
install_llvm_clang=false
install_llvm_format=false
install_coverage=false
install_google_test=false
install_google_benchmark=false
install_quic=false

apply_profile() {
  case "$1" in
    build)
      install_gcc=true
      install_llvm_clang=true
      install_google_test=true
      install_google_benchmark=true
      install_quic=true
      ;;
    sanitize|sanitize-thread)
      install_llvm_clang=true
      install_google_test=true
      install_quic=true
      ;;
    coverage)
      install_gcc=true
      install_coverage=true
      install_google_test=true
      install_quic=true
      ;;
    format|format-check)
      install_llvm_format=true
      ;;
    *)
      echo "Unknown profile: $1" >&2
      usage >&2
      exit 2
      ;;
  esac
}

usage() {
  cat <<'EOF'
Usage: ci-install-linux-dependencies.sh [options]

Options:
  --profile <name> Select a CI dependency profile:
                   build, sanitize, sanitize-thread, coverage, format-check.
  --gcc-14        Install GCC/G++ 14.
  --llvm-clang    Install clang/clang++ from apt.llvm.org using LLVM_VERSION.
  --llvm-format   Install clang-format from apt.llvm.org using LLVM_VERSION.
  --coverage      Install gcovr/lcov.
  --google-test   Install system GoogleTest/GoogleMock packages.
  --google-benchmark
                  Install system Google Benchmark package.
  --quic          Install libngtcp2 and its OpenSSL crypto helper (needs OpenSSL >= 3.5).
EOF
}

while (($#)); do
  case "$1" in
    --profile)
      if [[ $# -lt 2 ]]; then
        echo "--profile requires a value" >&2
        usage >&2
        exit 2
      fi
      apply_profile "$2"
      shift
      ;;
    --profile=*)
      apply_profile "${1#*=}"
      ;;
    --gcc-14)
      install_gcc=true
      ;;
    --llvm-clang)
      install_llvm_clang=true
      ;;
    --llvm-format)
      install_llvm_format=true
      ;;
    --coverage)
      install_coverage=true
      ;;
    --google-test)
      install_google_test=true
      ;;
    --google-benchmark)
      install_google_benchmark=true
      ;;
    --quic)
      install_quic=true
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    *)
      echo "Unknown option: $1" >&2
      usage >&2
      exit 2
      ;;
  esac
  shift
done

notice() {
  if [[ -n "${GITHUB_ACTIONS:-}" ]]; then
    echo "::notice::$*"
  else
    echo "$*"
  fi
}

if [[ "${EUID}" -eq 0 ]]; then
  SUDO=()
elif command -v sudo >/dev/null 2>&1; then
  SUDO=(sudo)
else
  echo "This script needs root privileges or sudo." >&2
  exit 1
fi

export_env() {
  local key="$1"
  local value="$2"
  if [[ -n "${GITHUB_ENV:-}" ]]; then
    echo "${key}=${value}" >> "${GITHUB_ENV}"
  fi
}

apt_has_package() {
  apt-cache show "$1" >/dev/null 2>&1
}

# apt.llvm.org's repository, added here -- not through its llvm.sh (Huly QB-1283). llvm.sh was fetched unpinned and
# run as root, and it checks its repository with a `wget --method=HEAD --timeout=15 --tries=3` of
# https://apt.llvm.org/<codename>/ whose every failure it reports as "Distribution ... is not supported" (exit 2): on
# 2026-12-04 a job of qb's cmake run died that way on Ubuntu 26.04 -- the HEAD failed once, after 15 s, and was not made
# again: wget makes a connection or a read that timed out again, so it was a name lookup or a TLS handshake that did not
# complete (the runner's resolver, or apt.llvm.org), where the same check on the same release had answered in 38 ms on
# 2026-11-13.
# The archive key is not fetched. llvm-snapshot.gpg.key beside this script is https://apt.llvm.org/llvm-snapshot.gpg.key
# as apt.llvm.org served it to a job of qb's sanitize run on 2026-11-13 (llvm.sh's `tee` printed it into the job's log),
# and it is dearmored into the keyring only when gpg reads exactly ONE primary key in it, of the fingerprint below and
# valid -- not expired, not revoked, able to sign: the one apt.llvm.org publishes; a second key in the file would be
# trusted beside it. The source is written with `signed-by` (the key trusted for this source alone; llvm.sh put it in
# trusted.gpg.d, for every source), in zz-apt.llvm.org.list: apt reads sources.list, then sources.list.d's *.list and
# *.sources in one name order, and that name comes after the host's lists (why: the warning below).
# A HOST THAT LISTS THE SOURCE -- an entry of the same suite whose URI apt keys as this script's (the access method and
# any user dropped: http:// and https:// are ONE source to apt, measured); another suite of apt.llvm.org is no conflict
# and is only named -- is read before apt-get update reads it (llvm_before_update): the host's entries are parsed as apt
# reads them (llvm_other_sources: the files of sources.list.d apt reads -- a name of letters, digits, `_`, `-`, `:` and
# `.` --, a stanza whose non-empty `Enabled:` apt's StringToBool reads as false skipped); an entry of the suite, in any
# spelling of its URI (a host in capitals or an explicit port is another source to apt, said), that the host trusts
# unverified (trusted=yes, `Trusted: yes`: with no lists of the suite there apt takes its index unverified -- with them it
# keeps the old index against a re-signed one and refuses an unsigned Release, measured --, and it refuses this script's
# entry beside it), that weakens its verification (allow-insecure, allow-weak, allow-downgrade-to-insecure), that carries
# a one-line option with no value (apt refuses the whole file), or, of the source, whose Signed-By is not one keyring
# path or an inline key is refused by name (llvm_host_forms); a trusted=no on every entry of the source is carried by
# this script's own entry (apt reads one value of Trusted for a source); then the keyring each names is read by gpg as
# the vendored key is, with NO network, and one of any other key, of none gpg reads, or whose pinned key is no longer
# valid refuses the step at once, naming the file, its line, the keyring and the fingerprints against the pin. This
# script's own list of an earlier run is set aside first, whatever the profile asks (the general update would read it),
# and put back when the step ends without writing the source anew. Where gpg is not installed yet it
# comes with the base packages (gnupg), and the keyrings are read then, before anything of the suite is installed. The
# suite's index is then fetched through a copy of those entries -- apt's order kept, each with its keyring, an inline
# key written 0644 in a root-owned 0755 directory, for apt's verifier runs as _apt -- BEFORE the general update: a
# refusal, a key error or anything else of the suite is told by its class below (the key error naming the HOST's
# keyrings), never by the general update's three generic attempts, which would read the same entries first. An entry
# `deb` signed-by a keyring of the pinned key alone is REUSED -- the organisation's io runners ship one,
# /etc/apt/sources.list.d/llvm-22.list, and apt refuses a second entry of the source under another keyring ("Conflicting
# values set for option Signed-By", the keyring compared by its PATH): every root lane that installed clang there failed
# on it with round 58's script --: no entry of this script's, the host's file never touched, the index the one fetched
# before the general update. An entry with no signed-by (llvm.sh's own line, add-apt-repository's
# archive_uri-https_apt_llvm_org_<codename>_-<codename>.list) is a warning: the host's global keys verify it alone, any
# of them; beside this script's entry, read after it, the source is verified by the pin -- apt 2.8.4 (the hosted
# ubuntu-24.04's and the io runners') refuses the pair only when the entry with no signed-by is read second, apt 3.0
# never; any refusal of apt's is carried at once, never taken for an outage. apt compares a source's keyrings across
# its `deb` and `deb-src` entries (measured on apt 2.8.4): a host that lists the suite deb-src only, signed-by a
# keyring of the pin, gets this script's deb entry signed-by THAT keyring; with no signed-by, this script's own beside
# it; with its key written in its Signed-By field, a refusal that says so.
# The index of the source alone is fetched by apt, with its own retries, and what apt-get update printed decides (apt
# is read in the C locale). A REFUSAL is told at once with apt's line, never asked again: the suite not published
# ("does not have a Release file" -- apt 2.8.4 prints it once the InRelease was a 404, whatever the Release fallback
# then answered, 404, 403 or a 5xx: measured --, and "no longer has a Release file" where the suite's lists of an
# earlier fetch are there: measured), a 4xx other than 408 and 429 on dists/<suite>/InRelease or Release, apt
# refusing the entries of the source together ("Conflicting values set for option Signed-By"). So is a KEY error -- a
# `W:` line naming the host that says GPG error, signature verification, NO_PUBKEY, EXPKEYSIG, BADSIG or Missing key:
# gpgv's (apt 2.8.4: `W: GPG error: ... NO_PUBKEY`, then `E: ... is not signed`) and sqv's (apt 3.0: `W: OpenPGP
# signature verification failed`), and their form when the suite's lists of an earlier fetch are there -- `W:` lines
# alone and exit 0, the old index kept ("An error occurred during the signature verification. The repository is not
# updated and the previous index files will be used", apt 2.8.4, measured) -- whose error names the keyring that did
# not verify: llvm-snapshot.gpg.key and the pin below, which move together, or the host's. A suite served with NO
# signature -- "is not signed" for an InRelease or a Release the host answered with no fetch failed, "is no longer
# signed" with the suite's lists there (before apt looks at a `trusted` option), a Release.gpg answered 404 or 5xx alike
# (measured) -- is no key error: asked again, as a suite being published, its status naming it ("the suite was served
# unsigned"). Every other `E:` or `W:` line naming the host is asked again,
# apt's line its status: an index whose size or hash is not the one the InRelease gives ("Mirror sync in progress?" --
# a suite being published again), a Release "not valid yet", a 5xx -- `E: Failed to fetch ... 503` when the host sent
# no body, `W: Failed to fetch ...` and exit 0 when it sent one and apt retried it itself (the 408 and 429 the same) --,
# a fetch nothing answered (`Err:` and `W: Failed to fetch`, exit 0); and so is a failure that names no host -- apt's
# lists lock, which apt-get update does not wait for whatever DPkg::Lock::Timeout says (measured), or `timeout`'s 124
# --, its status apt's last `E:` line or "timed out after 120 s". Asked again means three fetches at most, 10 s then
# 20 s apart, the third failure naming the host, the URL and the last status. An index that arrived and names no clang
# of the version is told at once. Then each package's candidate must be the suite's of THIS source -- apt-cache policy
# lists the candidate version with the sources that hold it, and one must be the suite under a URI apt keys as this
# script's -- so a higher version of the same package elsewhere (the distribution's archive) and the suite under
# another source of apt.llvm.org are refused by name, never installed in its place. On any failure after this script's
# source was written, it is removed again, and the earlier run's list put back: apt reads its sources as before (a
# host's entry that was reused is left as it was, this script having written nothing; an earlier run's list beside it,
# once the suite was fetched through it, is dropped, said: a second entry of the source, refused beside it when the
# keyrings differ). The
# script's list is written 0644 whatever the caller's umask. The packages are llvm.sh's (clang, lldb, lld and
# clangd of LLVM_VERSION) and clang-format when asked; the suite is apt.llvm.org's for the release's codename and a
# released branch, llvm-toolchain-<codename>-<version> (the snapshot's, no version in its name, is not one this script
# adds). QB_CI_APT_ETC (/etc/apt by default) is scripts/test-ci-linux-dependencies.py's alone: it runs this script
# against a directory of its own, apt, sudo and the network stubbed; no lane sets it.
LLVM_APT_HOST="apt.llvm.org"
LLVM_APT_KEY_FILE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/llvm-snapshot.gpg.key"
LLVM_APT_KEY_FINGERPRINT="6084F3CF814B57C1CF12EFD515CF4D18AF4F7421" # Sylvestre Ledru - Debian LLVM packages
LLVM_APT_ETC="${QB_CI_APT_ETC:-/etc/apt}"
LLVM_APT_KEYRING="${LLVM_APT_ETC}/keyrings/apt.llvm.org.gpg"
LLVM_APT_LIST="${LLVM_APT_ETC}/sources.list.d/zz-apt.llvm.org.list"
LLVM_SUITE=""
LLVM_URI=""
LLVM_SRCKEY=""
LLVM_WORK=""   # this step's scratch directory (the runner's user, 0700): the copy of the host's entries, gpg's reading
LLVM_KEYDIR="" # root-owned, 0755: an inline key the copy names, 0644 -- apt's verifier reads it as _apt
LLVM_KEYS_READ=false
LLVM_FETCHED=false
LLVM_FETCH_KEYS=""
LLVM_FETCH_REMEDY=""
LLVM_EARLIER=""         # this script's list of an earlier run, set aside in LLVM_WORK (llvm_set_aside_earlier_list)
LLVM_LIST_WRITTEN=false # this step wrote the source anew and kept it: the earlier list's bytes are dropped
LLVM_REUSED=""          # the host's entry this step reused and fetched the suite through: the earlier list is dropped

# The EXIT trap: the earlier run's list put back whenever the step ends having neither written the source anew nor
# reused a host's entry of it (any failure, a profile without clang) -- apt then reads its sources as before this
# script --, dropped when it did either: the host's entry the step reused and fetched through IS the source, and the
# earlier list would be a second entry of it, which apt refuses beside the host's when the two name different keyrings
# (the host's next update would fail on it); then this step's scratch directories removed (never the earlier list's
# bytes while it is not back)
llvm_cleanup() {
  local earlier
  if [[ -n "${LLVM_EARLIER}" && "${LLVM_LIST_WRITTEN}" != true ]]; then
    if [[ -n "${LLVM_REUSED}" ]]; then
      earlier="$(grep -v '^#' "${LLVM_EARLIER}" | tr -s '\n' ' ' || true)"
      echo "::notice::${LLVM_APT_LIST}, this script's list of an earlier run, dropped -- not put back: this step reused" \
        "${LLVM_REUSED}, the host's entry of the source, and fetched the suite through it; the earlier list" \
        "(${earlier% }) would be a second entry of that source, which apt refuses beside the host's when the two name" \
        "different keyrings" >&2
    elif "${SUDO[@]}" mv -f "${LLVM_EARLIER}" "${LLVM_APT_LIST}"; then
      echo "::notice::${LLVM_APT_LIST}, this script's list of an earlier run, put back as it was: this step neither" \
        "wrote the source anew nor reused a host's entry of it" >&2
    else
      echo "::error::${LLVM_APT_LIST}, this script's list of an earlier run, could not be put back: its bytes are" \
        "${LLVM_EARLIER}" >&2
      LLVM_WORK=""
    fi
  fi
  if [[ -n "${LLVM_WORK}" ]]; then rm -rf "${LLVM_WORK}" || true; fi
  if [[ -n "${LLVM_KEYDIR}" ]]; then "${SUDO[@]}" rm -rf "${LLVM_KEYDIR}" || true; fi
}
trap llvm_cleanup EXIT

# This script's own list of an earlier run (a host where the step ran before), SET ASIDE before the general update
# reads it -- moved into LLVM_WORK, its bytes kept -- whatever the profile asks (one that asks no LLVM included: that
# update would read it all the same, a refusal of the suite then ending in apt_retry's three generic attempts), said;
# put back by the EXIT trap whenever the step ends having neither written the source anew nor reused a host's entry of
# it, dropped, said, when it did either. The file is this script's: install_llvm_repo writes it whole
llvm_set_aside_earlier_list() {
  [[ -e "${LLVM_APT_LIST}" ]] || return 0
  [[ -n "${LLVM_WORK}" ]] || LLVM_WORK="$(mktemp -d)"
  echo "::notice::${LLVM_APT_LIST}, this script's list of an earlier run, set aside before apt-get update reads it:" \
    "$(grep -v '^#' "${LLVM_APT_LIST}" | tr -s '\n' ' ' || true)-- put back as it was when this step ends having" \
    "neither written the source anew nor reused a host's entry of it" >&2
  "${SUDO[@]}" mv -f "${LLVM_APT_LIST}" "${LLVM_WORK}/earlier.list"
  LLVM_EARLIER="${LLVM_WORK}/earlier.list"
}

# <what> <url> <command...>: the command three times at most, 10 s then 20 s apart, while it ends in a failure that
# may pass (exit 1, LLVM_FETCH_STATUS saying which); one that will not (exit 2, the command said it) is not made again.
# Past the third, an error naming the host, the URL and the last status
LLVM_FETCH_STATUS=""
fetch_retry() {
  local what="$1" url="$2" attempt rc
  shift 2
  for attempt in 1 2 3; do
    rc=0
    "$@" || rc=$?
    if ((rc == 0)); then
      return 0
    fi
    if ((rc == 2)); then
      return 1
    fi
    if ((attempt < 3)); then
      echo "::warning::${what}: ${url} -- ${LLVM_FETCH_STATUS:-a failure nothing named} (attempt ${attempt}/3);" \
        "again in $((attempt * 10)) s" >&2
      sleep $((attempt * 10))
    fi
  done
  echo "::error::${what}: ${LLVM_APT_HOST}, ${url}: 3 attempts failed, the last --" \
    "${LLVM_FETCH_STATUS:-a failure nothing named}" >&2
  return 1
}

# $1: the suite, $2: the list that holds the source alone (this script's, or its copy of the host's entries). apt-get
# update of that list and of nothing else (sourceparts=-), every other source's lists kept (List-Cleanup=0), its
# output shown. LLVM_FETCH_KEYS names the keyring(s) the list verifies with, LLVM_FETCH_REMEDY what to do about a key
# error. 0: the index arrived (apt-cache policy names the suite under a URI apt keys as the source's; for a list of
# `deb-src` entries alone, no line naming the host). 2, not asked again, the error said: apt refusing the list's
# entries together ("Conflicting values"), a refusal (the suite not published -- "does not have a Release file", or
# "no longer has a Release file" when the lists of an earlier fetch are there --, a 4xx but 408 and 429 on
# dists/<suite>/(In)Release), a key error (a `W:` line naming the host that says GPG error, signature verification,
# NO_PUBKEY, EXPKEYSIG, BADSIG or Missing key -- with an exit 0 too: the old index kept --), apt-cache unable to read
# the sources, an index that arrived and names no clang of the version. 1, asked again, LLVM_FETCH_STATUS apt's line: a
# suite served unsigned ("is not signed", or "is no longer signed" with the lists of an earlier fetch there, for an
# InRelease or a Release the host answered and no fetch failed: "the suite was served unsigned"), any other `E:` line
# naming the host, then a failure that names none (apt's lock: its last `E:` line; `timeout`: "timed out after 120
# s"), then -- the index not there -- a `W:` line naming the host (a fetch nothing answered; a 5xx, 408 or 429 apt
# retried itself)
llvm_fetch_index() {
  local out rc=0 host_re suite_re line code policy
  host_re="${LLVM_APT_HOST//./[.]}" # a dot as itself: [.] -- under bash 5.2, "${x//./\\.}" gives the dot back bare
  suite_re="${1//./[.]}"
  LLVM_FETCH_STATUS=""
  out="$("${SUDO[@]}" env LC_ALL=C timeout 120 apt-get "${APT_LOCK_OPTS[@]}" -o Acquire::https::Timeout=30 update \
    -o Dir::Etc::sourcelist="$2" -o Dir::Etc::sourceparts=- -o APT::Get::List-Cleanup=0 2>&1)" || rc=$?
  printf '%s\n' "${out}"
  line="$(grep -m1 -E "^E: Conflicting values set for option Signed-By regarding source [^ ]*${host_re}" <<< "${out}" ||
    true)"
  if [[ -n "${line}" ]]; then
    echo "::error::the ${LLVM_APT_HOST} index of $1: apt refuses the entries of the source together (${LLVM_FETCH_KEYS})," \
      "not asked again -- ${line}" >&2
    return 2
  fi
  line="$(grep -m1 -E "^E: The repository '[^']*${host_re}[^']*' (does not have|no longer has) a Release file" <<< "${out}" ||
    true)"
  while IFS= read -r code; do
    [[ -n "${line}" ]] && break
    case "$(sed -E 's/^.*  (4[0-9][0-9])  .*$/\1/' <<< "${code}")" in
      408 | 429) ;;
      *) line="${code}" ;;
    esac
  done < <(grep -E "^E: Failed to fetch [^ ]*${host_re}[^ ]*/dists/${suite_re}/(In)?Release  4[0-9][0-9]  " <<< "${out}" || true)
  if [[ -n "${line}" ]]; then
    echo "::error::the ${LLVM_APT_HOST} index of $1: the host refused it, not asked again -- ${line}" >&2
    return 2
  fi
  line="$(grep -E "^W: .*${host_re}" <<< "${out}" |
    grep -m1 -E "GPG error|signature verification|NO_PUBKEY|EXPKEYSIG|BADSIG|Missing key" || true)"
  if [[ -n "${line}" ]]; then
    echo "::error::the ${LLVM_APT_HOST} index of $1: its signature does not verify with ${LLVM_FETCH_KEYS}, not asked" \
      "again -- ${line}${LLVM_FETCH_REMEDY}" >&2
    return 2
  fi
  # A suite served with NO signature -- its InRelease not answered, a Release answered with no Release.gpg, no fetch
  # failed: "is not signed", "is no longer signed" with the lists of an earlier fetch there -- is no signature that does
  # not verify with the pin, and no key remedy: asked again, as a suite being published (its three files one after the
  # other), the last attempt naming it (review 61 d7)
  if grep -qE "^(Get|Hit):[0-9]+ [^ ]*${host_re}[^ ]* ${suite_re} (In)?Release" <<< "${out}" &&
    ! grep -qE "^[EW]: Failed to fetch [^ ]*${host_re}" <<< "${out}"; then
    line="$(grep -m1 -E "^E: The repository '[^']*${host_re}[^']*' is (not|no longer) signed" <<< "${out}" || true)"
    if [[ -n "${line}" ]]; then
      LLVM_FETCH_STATUS="the suite was served unsigned: no InRelease, no Release.gpg -- ${line}"
      return 1
    fi
  fi
  line="$(grep -m1 -E "^E: .*${host_re}" <<< "${out}" || true)"
  if [[ -n "${line}" ]]; then
    LLVM_FETCH_STATUS="${line}"
    return 1
  fi
  if ((rc != 0)); then
    if ((rc == 124)); then
      LLVM_FETCH_STATUS="timed out after 120 s"
    else
      LLVM_FETCH_STATUS="$(grep -E '^E: ' <<< "${out}" | tail -n 1 || true)"
      LLVM_FETCH_STATUS="${LLVM_FETCH_STATUS:-apt-get update exit ${rc}}"
    fi
    return 1
  fi
  if ! grep -qE '^deb ' "$2"; then
    # deb-src alone: no binary index to read in the policy -- arrived when nothing names the host
    line="$(grep -m1 -E "^W: .*${host_re}" <<< "${out}" || true)"
    if [[ -n "${line}" ]]; then
      LLVM_FETCH_STATUS="${line}"
      return 1
    fi
    return 0
  fi
  if ! policy="$(LC_ALL=C apt-cache policy "clang-${LLVM_VERSION}" 2>&1)"; then
    echo "::error::apt-cache policy cannot read the sources -- $(grep -m1 -E '^E: ' <<< "${policy}" || true)" >&2
    return 2
  fi
  if awk -v key="${LLVM_SRCKEY}" -v suite="$1/main" "${LLVM_AWK_BOOL}"'
      /^ +-?[0-9]+ / && $3 == suite && apt_key($2) == key { found = 1 }
      END { exit found ? 0 : 1 }' <<< "${policy}"; then
    return 0
  fi
  line="$(grep -m1 -E "^W: .*${host_re}" <<< "${out}" || true)"
  if [[ -n "${line}" ]]; then
    LLVM_FETCH_STATUS="${line}"
    return 1
  fi
  echo "::error::the ${LLVM_APT_HOST} index of $1 arrived and names no clang-${LLVM_VERSION}: not asked again" >&2
  return 2
}

# The files apt reads its sources from, in its order: sources.list, then sources.list.d's *.list and *.sources in one
# name order (apt sorts the names of both kinds together, bytewise). apt skips, silently, a file of sources.list.d whose
# name holds a byte outside ASCII letters, digits, `_`, `-`, `:` and `.` (GetListOfFilesInDir, as run-parts does), and
# so does this list: such a file is never read here -- a name with a space never reaches a `read` below --, and one
# that names apt.llvm.org is said (a ::notice::)
llvm_source_files() {
  local f
  echo "${LLVM_APT_ETC}/sources.list"
  for f in "${LLVM_APT_ETC}"/sources.list.d/*.list "${LLVM_APT_ETC}"/sources.list.d/*.sources; do
    [[ -e "${f}" ]] || continue
    if [[ "${f##*/}" == *$'\n'* ]] || ! LC_ALL=C grep -qxE '[A-Za-z0-9_:.-]+' <<< "${f##*/}"; then
      if grep -qiE "^[^#]*://([^/@[:space:]]*@)?${LLVM_APT_HOST//./[.]}" "${f}" 2> /dev/null; then
        echo "::notice::${f} names ${LLVM_APT_HOST}, and apt reads no file of that name (a character outside letters," \
          "digits, _, -, : and .): not read" >&2
      fi
      continue
    fi
    printf '%s\n' "${f}"
  done | LC_ALL=C sort
}

# apt's StringToBool (apt-pkg/contrib/strutl.cc), the reading of a deb822 `Enabled:` and of the options that say how
# a source is verified: a value strtol reads whole (base 0: 0x.. hex, 0.. octal, 0b.. binary under the hosted image's
# glibc) as 0 or 1 is that -- the EMPTY value included: strtol converts nothing, its end is the text's end, and it
# reads 0, false --, then no / false / without / off / disable and yes / true / with / on / enable in any case, anything
# else the caller's default. `Enabled:` keeps sourcelist.cc's own guard before it (`Enabled.empty() == false`): an empty
# `Enabled:` leaves the stanza enabled
LLVM_AWK_BOOL='
  function bool_off(v) {
    v = tolower(v)
    return v == "" || v == "no" || v == "false" || v == "without" || v == "off" || v == "disable" || v ~ /^[-+]?(0x0+|0b0+|0+)$/
  }
  function bool_on(v) {
    v = tolower(v)
    return v == "yes" || v == "true" || v == "with" || v == "on" || v == "enable" || v ~ /^[+]?(0x0*1|0b0*1|0*1)$/
  }
  function weakens(name) {
    return name == "allow-insecure" || name == "allow-weak" || name == "allow-downgrade-to-insecure"
  }
  # the key apt compares two entries of a source by (URItoFileName, in debmetaindex.cc): the URI with its access
  # method and any user dropped, the host and the port as written, a trailing slash -- http:// and https:// of one
  # suite are ONE source, a host in capitals or an explicit port another (measured on apt 2.8.4)
  function apt_key(v,   i, rest, auth, p) {
    i = index(v, "://")
    if (!i) return ""
    rest = substr(v, i + 3)
    i = index(rest, "/")
    auth = (i ? substr(rest, 1, i - 1) : rest)
    p = (i ? substr(rest, i) : "/")
    sub(/^.*@/, "", auth)
    if (p !~ /\/$/) p = p "/"
    return auth p
  }
  # apt.llvm.org/<codename> in any spelling of its host and port, whatever apt keys it as
  function names_host(v,   i, rest, auth, p) {
    i = index(v, "://")
    if (!i) return 0
    rest = substr(v, i + 3)
    i = index(rest, "/")
    auth = tolower(i ? substr(rest, 1, i - 1) : rest)
    p = (i ? substr(rest, i) : "")
    sub(/^.*@/, "", auth)
    sub(/:[0-9]*$/, "", auth)
    sub(/\/+$/, "", p)
    return auth == host && p == path
  }
  # the spelling of an entry of the suite: "=" for the URI of this script, "~<uri>" for another spelling of the same
  # source to apt, "!<uri>" for another source naming the host, "" for none of them
  function spelling(v,   s) {
    s = v
    sub(/\/$/, "", s)
    if (s == uri) return "="
    if (apt_key(v) == apt_key(uri)) return "~" v
    if (names_host(v)) return "!" v
    return ""
  }'

# $1: the URI (no trailing slash), $2: the suite, $3: a scratch directory. No network, no gpg. Every file naming
# apt.llvm.org in the sources apt reads but this script's list is named (a ::notice::), and each enabled entry of THIS
# suite of the host is one line, in apt's reading order: "<file>:<line> <deb|deb-src> <trusted> <options> <spelling>
# <keyring>". apt keys a source by its suite and its URI with the access method and any user dropped, the host and the
# port as written, a trailing slash added (URItoFileName; measured on apt 2.8.4 -- review 61 m3): another suite of the
# host is no conflict, http:// and https:// (and HTTPS://) of the suite are ONE source -- an entry of either goes to
# LLVM_HOST_ENTRIES, judged, copied and reused as the source (spelling `=` for the script's own URI, `~<the URI as
# written>` for another) --, and a host in capitals or an explicit port is ANOTHER source of the suite: LLVM_HOST_SPELLINGS
# (spelling `!<the URI>`), judged for what takes verification away, never copied or reused. trusted: `yes` when the
# entry says trusted=yes (deb822
# `Trusted: yes`, any value apt reads as true), `no` for a value apt reads as false (the empty one too), "?<the value>"
# for a value apt reads as neither (how apt takes it is not this script's to guess), `-` with none. options: `-`, or the
# options that take verification away and are not read as false -- allow-insecure, allow-weak,
# allow-downgrade-to-insecure (deb822 Allow-Insecure, Allow-Weak, Allow-Downgrade-To-Insecure) -- and every one-line
# option with no value (`[trusted=]`: apt refuses the whole file), each "<name>=<value>", comma-separated. keyring: its
# signed-by when it is ONE absolute path, `-` for none, "inline:<a file of $3>" for a deb822 Signed-By that holds the
# key itself, or "?<the value>" for any other form (fingerprints, a list: apt reads them, this script does not). A
# one-line file is read entry by entry, a deb822 file (*.sources) stanza by stanza -- its field names in any case, a
# stanza whose `Enabled:` apt reads as false skipped, its Types read (deb, deb-src or both: one line each), a
# Signed-By read over its continuation lines (an inline key when the value begins its armour, else a path, wherever it
# stands). Nothing of the host's is written or removed here; llvm_host_forms then llvm_host_keyrings say what each
# entry is
LLVM_HOST_ENTRIES=""
LLVM_HOST_SPELLINGS=""
llvm_other_sources() {
  local f hits entries where type trusted opts spell key path
  LLVM_HOST_ENTRIES=""
  LLVM_HOST_SPELLINGS=""
  path="${1#*://*/}"
  path="/${path}"
  while IFS= read -r f; do
    [[ -f "${f}" && "${f}" != "${LLVM_APT_LIST}" ]] || continue
    # the host in any case, after any user: every spelling apt.llvm.org can be written in (review 61 m3)
    hits="$(grep -n -i -E "^[^#]*://([^/@[:space:]]*@)?${LLVM_APT_HOST//./[.]}" "${f}" || true)"
    [[ -n "${hits}" ]] || continue
    echo "::notice::${f} names ${LLVM_APT_HOST} too: $(tr '\n' ' ' <<< "${hits}")" >&2
    # one line per entry of this source: "<line> <type> <trusted> <its signed-by, - for none>"; a key written in a
    # deb822 field is put in a file of $3 and given as "inline:<that file>"
    if [[ "${f}" == *.sources ]]; then
      entries="$(awk -v uri="$1" -v suite="$2" -v dir="$3" -v name="${f##*/}" -v host="${LLVM_APT_HOST}" -v path="${path}" "${LLVM_AWK_BOOL}"'
        function key_of(t, kf, body) {
          t = sbv
          if (inl != "") t = t "\n" inl
          gsub(/^[ \t\n]+|[ \t\n]+$/, "", t)
          if (t == "") return "-"
          if (index(t, "-----BEGIN PGP PUBLIC KEY BLOCK-----") == 1) {
            kf = dir "/inline-" name "-" at ".asc"
            body = inl
            if (sbv != "") body = sbv "\n" inl
            printf "%s", body > kf
            close(kf)
            return "inline:" kf
          }
          if (t ~ /^\/[^ \t\n,]+$/) return t
          gsub(/[ \t\n]+/, " ", t)
          return "?" t
        }
        function done_(   k, j) {
          if (at && on && s) {
            key = key_of()
            n = split(types, t, /[ \t]+/)
            for (k = 1; k <= nu; k++)
              for (i = 1; i <= n; i++) if (t[i] == "deb" || t[i] == "deb-src") print at, t[i], trusted, (opts == "" ? "-" : opts), us[k], key
          }
          at = 0; on = 1; nu = 0; s = 0; sbv = ""; field = ""; inl = ""; types = ""; trusted = "-"; opts = ""
        }
        BEGIN { on = 1; trusted = "-" }
        /^[ \t]*$/ { done_(); next }
        /^#/ { next }
        /^[ \t]/ {
          if (field == "signed-by") { l = $0; sub(/^[ \t]/, "", l); if (l == ".") l = ""; inl = inl l "\n" }
          next
        }
        {
          if (!at) at = NR
          field = tolower(substr($0, 1, index($0, ":") - 1)); value = substr($0, index($0, ":") + 1)
          n = split(value, w, /[ \t]+/)
          for (i = 1; i <= n; i++) {
            v = w[i]; sub(/\/$/, "", v)
            if (field == "uris" && spelling(w[i]) != "") us[++nu] = spelling(w[i])
            if (field == "suites" && v == suite) s = 1
          }
          gsub(/^[ \t]+|[ \t]+$/, "", value)
          tv = value
          gsub(/[ \t]+/, "_", tv)
          if (field == "enabled" && value != "" && bool_off(value)) on = 0
          if (field == "trusted") trusted = (bool_off(value) ? "no" : (bool_on(value) ? "yes" : "?" tv))
          if (weakens(field) && !bool_off(value)) opts = opts (opts == "" ? "" : ",") field "=" tv
          if (field == "types") types = value
          if (field == "signed-by") sbv = value
        }
        END { done_() }' "${f}")"
    else
      entries="$(awk -v uri="$1" -v suite="$2" -v host="${LLVM_APT_HOST}" -v path="${path}" "${LLVM_AWK_BOOL}"'
        /^[ \t]*#/ { next }
        $1 == "deb" || $1 == "deb-src" {
          i = 2; key = "-"; trusted = "-"; bad = ""
          if ($2 ~ /^\[/) {
            opts = ""
            for (; i <= NF; i++) { opts = opts " " $i; if ($i ~ /\]$/) { i++; break } }
            gsub(/\[/, " ", opts); gsub(/\]/, " ", opts)
            n = split(opts, o, /[ \t]+/)
            for (j = 1; j <= n; j++) {
              if (o[j] == "") continue
              e = index(o[j], "=")
              name = (e ? substr(o[j], 1, e - 1) : o[j]); value = (e ? substr(o[j], e + 1) : "")
              if (e && value == "") { bad = bad (bad == "" ? "" : ",") name "="; continue }
              if (name == "signed-by") key = value
              if (name == "trusted") trusted = (bool_off(value) ? "no" : (bool_on(value) ? "yes" : "?" value))
              if (weakens(name) && !bool_off(value)) bad = bad (bad == "" ? "" : ",") name "=" value
            }
            if (key != "-" && key !~ /^\/[^,]+$/) key = "?" key
          }
          if ($(i + 1) != suite || spelling($i) == "") next
          print NR, $1, trusted, (bad == "" ? "-" : bad), spelling($i), key
        }' "${f}")"
    fi
    while read -r where type trusted opts spell key; do
      [[ -n "${where}" ]] || continue
      if [[ "${spell}" == !* ]]; then
        LLVM_HOST_SPELLINGS+="${f}:${where} ${type} ${trusted} ${opts} ${spell} ${key}"$'\n'
      else
        LLVM_HOST_ENTRIES+="${f}:${where} ${type} ${trusted} ${opts} ${spell} ${key}"$'\n'
      fi
    done <<< "${entries}"
  done < <(llvm_source_files)
}

# Each entry of LLVM_HOST_ENTRIES and LLVM_HOST_SPELLINGS -- this suite of apt.llvm.org in any spelling of its URI --
# read for what this script judges with no network and no gpg, before anything else (exit 1, nothing written; this
# script's list of an earlier run, set aside before, is put back by the EXIT trap, said):
#  - trusted=yes (deb822 `Trusted: yes`): the host trusts the suite unverified -- with no lists of the suite there apt
#    takes its index unverified (with them, it keeps the old index against a re-signed one and refuses an unsigned
#    Release: measured on apt 2.8.4), and refuses this script's entry beside it, of its URI ("Conflicting values set
#    for option Trusted") --: refused by name; so is any trusted value StringToBool reads as neither;
#  - allow-insecure, allow-weak, allow-downgrade-to-insecure (deb822 Allow-Insecure, Allow-Weak,
#    Allow-Downgrade-To-Insecure) not read as false: the host weakens the suite's verification -- the restricted fetch
#    drops them, but the general update and the install read the host's entry with them: allow-downgrade-to-insecure
#    takes an unsigned Release after a signed one, what "is no longer signed" stops --: refused by name; the deb822
#    fields too, though apt 2.8.4 reads none of them (measured: an unsigned Release refused under each) -- the host's
#    file asks for it, and an apt that reads them would take what the pin refuses: fail-closed, the message says so;
#  - a one-line option with no value (`[trusted=]`, `[signed-by=]`): apt refuses the whole file ("[option] no value"),
#    the general update with it: refused by name, the file and the option named, never read as no option;
#  - of the source (LLVM_HOST_ENTRIES, http:// or https://): a Signed-By that is not ONE absolute path or an inline key
#    (a fingerprint, a list, ...): refused by name -- this script reads one keyring path or an inline key --; an
#    explicit trusted value read as false beside an entry with none: apt refuses the two together (two values of Trusted
#    for one source): refused by name; an explicit false on every entry: this script's own entry, when it writes one,
#    carries trusted=no too (LLVM_TRUSTED_NO), apt reading one value;
#  - of another source of the suite (LLVM_HOST_SPELLINGS: a host in capitals, an explicit port -- verified by its own
#    keyring or the global keys, never the pin) refused for none of the above: said (a ::notice::) -- this script
#    installs only a candidate its own source holds (llvm_candidates_from).
LLVM_TRUSTED_NO=false
llvm_host_forms() {
  local where type trusted opts spell key item uri explicit=false absent=false items
  LLVM_TRUSTED_NO=false
  while read -r where type trusted opts spell key; do
    [[ -n "${where}" ]] || continue
    uri="${LLVM_URI}/"
    [[ "${spell}" == = ]] || uri="${spell:1}"
    if [[ "${trusted}" == yes ]]; then
      echo "::error::${where} lists ${uri} ${LLVM_SUITE} (${type}) trusted=yes: the host trusts the source" \
        "unverified -- refused, nothing written" >&2
      return 1
    fi
    if [[ "${trusted}" == \?* ]]; then
      echo "::error::${where} lists ${uri} ${LLVM_SUITE} (${type}) trusted=${trusted#\?}, a value apt's" \
        "StringToBool reads as neither: the host may trust the source unverified -- refused, nothing written" >&2
      return 1
    fi
    if [[ "${opts}" != - ]]; then
      IFS=, read -r -a items <<< "${opts}"
      for item in "${items[@]}"; do
        if [[ "${item}" == *= ]]; then
          echo "::error::${where} lists ${uri} ${LLVM_SUITE} (${type}) with the option ${item} and no value: apt refuses" \
            "the whole file (\"[option] no value\") -- refused, nothing written" >&2
        elif [[ "${where%:*}" == *.sources ]]; then
          # the deb822 field: apt 2.8.4 reads none of the three (measured: an unsigned Release refused under each), but
          # the host's file asks to weaken the source's verification, and an apt that reads the field would take what
          # the pin refuses -- fail-closed, as for the one-line option apt does read
          echo "::error::${where} lists ${uri} ${LLVM_SUITE} (${type}) ${item}: the host weakens the source's" \
            "verification -- a deb822 field apt 2.8.4 does not read (an unsigned Release is refused under it), refused" \
            "all the same: an apt that reads it would take what the pin refuses; nothing written" >&2
        else
          echo "::error::${where} lists ${uri} ${LLVM_SUITE} (${type}) ${item}: the host weakens the source's" \
            "verification -- refused, nothing written" >&2
        fi
        return 1
      done
    fi
    if [[ "${spell}" == !* ]]; then
      echo "::notice::${where} lists ${uri} ${LLVM_SUITE} (${type}): another source to apt (its host or port is not" \
        "${LLVM_URI}/'s), verified by $(if [[ "${key}" == - ]]; then echo "the global keys"; else echo "its own keyring"; fi)," \
        "never the pin -- this script installs only a candidate ${LLVM_URI}/ holds" >&2
      continue
    fi
    if [[ "${key}" == \?* ]]; then
      echo "::error::${where} lists ${uri} ${LLVM_SUITE} (${type}) signed-by ${key#\?}: this script reads one" \
        "keyring path or an inline key -- refused, nothing written" >&2
      return 1
    fi
    if [[ "${trusted}" == no ]]; then explicit=true; else absent=true; fi
  done <<< "${LLVM_HOST_ENTRIES}${LLVM_HOST_SPELLINGS}"
  if [[ "${explicit}" == true && "${absent}" == true ]]; then
    echo "::error::the host's entries of ${LLVM_URI}/ ${LLVM_SUITE} give trusted= a value read as false on some and none" \
      "on others: apt refuses them together (\"Conflicting values set for option Trusted\") -- refused, nothing written" >&2
    return 1
  fi
  [[ "${explicit}" != true ]] || LLVM_TRUSTED_NO=true
}

# Each entry of LLVM_HOST_ENTRIES judged, gpg reading its keyring as it reads the vendored key (llvm_primaries):
#  - signed-by a keyring that holds the pinned key, valid, and no other primary key: a `deb` entry is the source,
#    REUSED (LLVM_REUSE_KEYRING, LLVM_REUSE_WHERE: the first) -- no entry and no keyring of this script's, the host's
#    file never touched, the index the one llvm_before_update fetched through it; a `deb-src` entry's keyring is kept
#    (LLVM_SRC_KEYRING): with no `deb` entry to reuse, this script's own entry is signed-by THAT keyring, for apt
#    compares a source's keyrings across deb and deb-src by path (measured on apt 2.8.4);
#  - signed-by a keyring of any other key, of more than one, of a pinned key no longer valid, or of none gpg reads:
#    refused (exit 1), naming the file, its line, the keyring and the fingerprints read against the pin;
#  - with no signed-by (llvm.sh's own line): a ::warning:: -- the host's global keys verify it alone, any of them (an
#    entry the host trusts unverified never comes here: llvm_host_forms refused it); beside this script's entry, read
#    after it, the source is verified by the pin.
LLVM_REUSE_KEYRING=""
LLVM_REUSE_WHERE=""
LLVM_SRC_KEYRING=""
llvm_host_keyrings() {
  local where type trusted opts spell key label found uri
  LLVM_REUSE_KEYRING=""
  LLVM_REUSE_WHERE=""
  LLVM_SRC_KEYRING=""
  while read -r where type trusted opts spell key; do
    [[ -n "${where}" ]] || continue
    uri="${LLVM_URI}/"
    [[ "${spell}" == = ]] || uri="${spell:1}"
    if [[ "${key}" == - ]]; then
      echo "::warning::${where} lists ${uri} ${LLVM_SUITE} (${type}) with no signed-by (llvm.sh's own line): the" \
        "host's global keys verify it alone, any of them; beside this script's entry, read after it" \
        "(${LLVM_APT_LIST##*/}), the source is verified by the pin -- apt 2.8.4 refuses that pair of keyrings only when" \
        "the entry with no signed-by is read second, apt 3.0 never; a trusted=no there is carried by this script's" \
        "entry too, apt reading one value -- remove it" >&2
      continue
    fi
    label="${key}"
    if [[ "${key}" == inline:* ]]; then
      key="${key#inline:}"
      label="a key written in its Signed-By field"
    fi
    found="$(llvm_primaries "${key}")"
    if [[ "${found}" != "${LLVM_APT_KEY_FINGERPRINT}" ]]; then
      echo "::error::${where} lists ${uri} ${LLVM_SUITE} (${type}) signed-by ${label}, in which gpg reads" \
        "$(if [[ -n "${found}" ]]; then tr '\n' ' ' <<< "${found}"; else echo "no key "; fi)-- the pin is" \
        "${LLVM_APT_KEY_FINGERPRINT}, alone and valid: another key for the source, refused, nothing written" >&2
      return 1
    fi
    if [[ "${type}" == deb ]]; then
      echo "::notice::${where} lists ${uri} ${LLVM_SUITE} signed-by ${label}, which holds the pinned key alone" \
        "(${LLVM_APT_KEY_FINGERPRINT}): that entry is the source -- reused, no entry of this script's written" >&2
      if [[ -z "${LLVM_REUSE_KEYRING}" ]]; then
        LLVM_REUSE_KEYRING="${key}"
        LLVM_REUSE_WHERE="${where}"
      fi
    else
      echo "::notice::${where} lists ${uri} ${LLVM_SUITE} deb-src only, signed-by ${label}, which holds the" \
        "pinned key alone: apt installs nothing from it" >&2
      [[ -n "${LLVM_SRC_KEYRING}" ]] || LLVM_SRC_KEYRING="${key}"
    fi
  done <<< "${LLVM_HOST_ENTRIES}"
  if [[ -n "${LLVM_REUSE_KEYRING}" ]]; then
    LLVM_SRC_KEYRING=""
  elif [[ -n "${LLVM_SRC_KEYRING}" && "${LLVM_SRC_KEYRING}" == "${LLVM_WORK}"/* ]]; then
    # an inline key: apt compares it as the key's text, never as a path this script could name -- refused by name
    echo "::error::the host lists ${LLVM_URI}/ ${LLVM_SUITE} deb-src only, its key written in its Signed-By field:" \
      "this script's deb entry cannot name that keyring, and apt refuses two keyrings for one source -- add deb to" \
      "that stanza's Types, refused, nothing written" >&2
    return 1
  fi
  return 0
}

# $1: a list of this step's. The host's entries of the source copied into it, apt's order kept, each with the keyring
# it names -- an inline key installed 0644 in LLVM_KEYDIR, a root-owned 0755 directory: apt's verifier runs as _apt,
# which cannot read the runner's 0700 scratch directory, and a key it cannot read is a NO_PUBKEY (measured on apt 2.8.4).
# The copy keeps each entry's type and keyring and nothing else: trusted=yes and the options that take verification
# away cannot be there (llvm_host_forms refused them), a trusted=no asks no more of the fetch than none (the copy is the
# only list it reads: no other entry to disagree with), and the options it drops -- arch=, lang=, target=, by-hash=,
# and the freshness ones, check-valid-until=, valid-until-min= / -max=, check-date=, date-max-future= -- change what the
# restricted fetch asks, never which key verifies it: with no arch= apt asks the indexes of the architectures dpkg is
# configured for that the suite's Release lists (apt 2.8.4 with i386 added to dpkg, measured: amd64's alone, no line
# about i386), where the host's entry may have asked fewer; with no freshness option the fetch is STRICTER than the
# host's own update (an expired Release the host's entry accepts is asked again through the copy, then told)
llvm_copy_host_entries() {
  local where type trusted opts spell key uri n=0
  : > "$1"
  while read -r where type trusted opts spell key; do
    [[ -n "${where}" ]] || continue
    uri="${LLVM_URI}/" # the entry's URI as written: another spelling of the source is fetched as the host fetches it
    [[ "${spell}" == = ]] || uri="${spell:1}"
    if [[ "${key}" == inline:* ]]; then
      if [[ -z "${LLVM_KEYDIR}" ]]; then
        LLVM_KEYDIR="$("${SUDO[@]}" mktemp -d)"
        "${SUDO[@]}" chmod 0755 "${LLVM_KEYDIR}"
      fi
      n=$((n + 1))
      "${SUDO[@]}" install -m 0644 "${key#inline:}" "${LLVM_KEYDIR}/inline-${n}.asc"
      key="${LLVM_KEYDIR}/inline-${n}.asc"
    fi
    if [[ "${key}" == - ]]; then
      echo "${type} ${uri} ${LLVM_SUITE} main" >> "$1"
    else
      echo "${type} [signed-by=${key}] ${uri} ${LLVM_SUITE} main" >> "$1"
    fi
  done <<< "${LLVM_HOST_ENTRIES}"
}

# Before the general update, on a host that lists the source (review 59 m1: that update reads the host's entries
# first, and every failure of the suite would end there in apt_retry's three generic attempts): its entries read, their
# keyrings judged -- with no network, gpg's reading, when gpg is installed; else once the base packages bring it --,
# then the suite's index fetched through a copy of them, its failures told by their class. A host that lists none
# returns at once: the general update reads no entry of the source. Entries of another spelling of the suite's URI
# are judged too (llvm_host_forms), never copied. tree59's name, apt.llvm.org.list, is read as a host's entry (reused
# when it is signed-by a keyring of the pin alone); this script's own list of an earlier run was set aside before
# (llvm_set_aside_earlier_list)
llvm_before_update() {
  local codename wheres
  codename="$( (. /etc/os-release && echo "${UBUNTU_CODENAME:-${VERSION_CODENAME:-}}") 2>/dev/null || true)"
  [[ -n "${codename}" ]] || codename="$(lsb_release -cs 2>/dev/null || true)"
  if [[ -z "${codename}" ]]; then
    echo "::error::no release codename (/etc/os-release, lsb_release -cs): apt.llvm.org names its suites by it" >&2
    return 1
  fi
  LLVM_SUITE="llvm-toolchain-${codename}-${LLVM_VERSION}"
  LLVM_URI="https://${LLVM_APT_HOST}/${codename}"
  LLVM_SRCKEY="${LLVM_APT_HOST}/${codename}/" # the key apt reads the source by (apt_key in LLVM_AWK_BOOL)
  [[ -n "${LLVM_WORK}" ]] || LLVM_WORK="$(mktemp -d)"
  llvm_other_sources "${LLVM_URI}" "${LLVM_SUITE}" "${LLVM_WORK}"
  [[ -n "${LLVM_HOST_ENTRIES}${LLVM_HOST_SPELLINGS}" ]] || return 0
  llvm_host_forms || return 1
  [[ -n "${LLVM_HOST_ENTRIES}" ]] || return 0
  if command -v gpg > /dev/null 2>&1; then
    llvm_host_keyrings || return 1
    LLVM_KEYS_READ=true
  else
    echo "::notice::gpg is not installed yet: the keyrings the host's entries of ${LLVM_SUITE} name are read once the" \
      "base packages brought it (gnupg), before anything of the suite is installed; its index is fetched through" \
      "them now" >&2
  fi
  llvm_copy_host_entries "${LLVM_WORK}/host.list"
  wheres="$(awk 'NF == 0 { next } {
      w = "signed-by " $6
      if ($6 == "-") w = "with no signed-by: the global keys"
      else if ($6 ~ /^inline:/) w = "its key written in its Signed-By field"
      printf "%s%s %s", (NR > 1 ? "; " : ""), $1, w
    }' <<< "${LLVM_HOST_ENTRIES}")"
  LLVM_FETCH_KEYS="the host's entries of the source (${wheres})"
  LLVM_FETCH_REMEDY=" -- the host's entries are left as they were: this script wrote nothing"
  if ! fetch_retry "the ${LLVM_APT_HOST} index of ${LLVM_SUITE}, through the host's entries" \
    "${LLVM_URI}/dists/${LLVM_SUITE}/" llvm_fetch_index "${LLVM_SUITE}" "${LLVM_WORK}/host.list"; then
    echo "::error::the host's entries of ${LLVM_URI}/ ${LLVM_SUITE} (${wheres}) left as they were: this script wrote" \
      "nothing" >&2
    return 1
  fi
  LLVM_FETCHED=true
}

# $1: the suite, then the packages. Each one's candidate must be the suite's of THIS source: apt-cache policy lists the
# candidate version with the sources that hold it, and one of them must be "<a URI apt keys as this source's>
# <the suite>/main" -- the source the pin verifies (or the host's entry of it reused; http:// and https:// are one
# source to apt), never the suite's name under a host or a port apt reads as another source (review 61 m3); the first
# that is not is named
llvm_candidates_from() {
  local suite="$1" pkg policy
  shift
  for pkg in "$@"; do
    policy="$(LC_ALL=C apt-cache policy "${pkg}" 2>&1)" || {
      echo "::error::apt-cache policy ${pkg}: $(tr '\n' ' ' <<< "${policy}")" >&2
      return 1
    }
    if ! awk -v key="${LLVM_SRCKEY}" -v suite="${suite}/main" "${LLVM_AWK_BOOL}"'
        $1 == "Candidate:" { cand = $2 }
        /^ (\*\*\*|   ) [^ ]+ -?[0-9]+/ { ver = ($1 == "***") ? $2 : $1 }
        /^        +-?[0-9]+ / && cand != "" && ver == cand && $3 == suite && apt_key($2) == key { found = 1 }
        END { exit found ? 0 : 1 }' <<< "${policy}"; then
      echo "::error::${pkg}: its candidate is not ${LLVM_URI}/ ${suite}'s -- $(tr -s ' \n' '  ' <<< "${policy}")" >&2
      return 1
    fi
  done
}

# $1: a key file, armored or binary (a keyring). The fingerprint of each primary key gpg reads in it, one a line, in
# order -- the fpr record that follows a pub record (a subkey's follows its sub record, and is not one) --, followed by
# why the key is no longer valid when it is not: "(expired)", "(revoked)", "(invalid)", "(disabled)" (the pub record's
# validity field) or "(no usable signing key)" (no S among its capabilities: no current key of it can sign); nothing
# for a file gpg cannot read. The one reading of the vendored key and of a keyring the host's sources name
llvm_primaries() {
  local home
  home="$(mktemp -d)"
  GNUPGHOME="${home}" gpg --batch --with-colons --show-keys "$1" 2>/dev/null |
    awk -F: '
      $1 == "pub" {
        p = 1
        why = ""
        if ($2 == "e") why = "expired"
        else if ($2 == "r") why = "revoked"
        else if ($2 == "i" || $2 == "n") why = "invalid"
        else if ($2 == "d") why = "disabled"
        else if ($12 !~ /S/) why = "no usable signing key"
      }
      $1 == "fpr" && p { print $10 (why == "" ? "" : " (" why ")"); p = 0 }' || true
  rm -rf "${home}"
}

# the packages, after the source of their suite is added -- or the host's own entry of it reused, its index fetched
# before the general update (llvm_before_update) -- and its index fetched
install_llvm_repo() {
  local primaries pubs fingerprint keyring
  primaries="$(llvm_primaries "${LLVM_APT_KEY_FILE}")"
  pubs="$(grep -c . <<< "${primaries}" || true)"
  fingerprint="$(head -n 1 <<< "${primaries}")"
  if [[ "${pubs}" != 1 || "${fingerprint}" != "${LLVM_APT_KEY_FINGERPRINT}" ]]; then
    echo "::error::${LLVM_APT_KEY_FILE}: ${pubs} primary key(s), the first ${fingerprint:-none gpg reads} -- one is" \
      "accepted, ${LLVM_APT_KEY_FINGERPRINT}, valid: refused" >&2
    return 1
  fi
  if [[ -n "${LLVM_HOST_ENTRIES}" && "${LLVM_KEYS_READ}" != true ]]; then
    # gpg came with the base packages: the host's keyrings are read now, before anything of the suite is installed
    llvm_host_keyrings || return 1
  fi
  if [[ -n "${LLVM_REUSE_KEYRING}" ]]; then
    if [[ "${LLVM_FETCHED}" != true ]] || ! llvm_candidates_from "${LLVM_SUITE}" "$@"; then
      echo "::error::${LLVM_REUSE_WHERE}, the host's entry that was used, left as it was: this script wrote nothing" >&2
      return 1
    fi
    LLVM_REUSED="${LLVM_REUSE_WHERE}" # proven: an earlier list of this script's is dropped (llvm_cleanup)
    return 0
  fi
  keyring="${LLVM_APT_KEYRING}"
  if [[ -n "${LLVM_SRC_KEYRING}" ]]; then
    keyring="${LLVM_SRC_KEYRING}" # the host's deb-src entry's keyring of the pin: apt reads one keyring for a source
  else
    GNUPGHOME="${LLVM_WORK}" gpg --batch --yes --dearmor -o "${LLVM_WORK}/key.gpg" "${LLVM_APT_KEY_FILE}"
    "${SUDO[@]}" install -d -m 0755 "$(dirname "${LLVM_APT_KEYRING}")"
    "${SUDO[@]}" install -m 0644 "${LLVM_WORK}/key.gpg" "${LLVM_APT_KEYRING}"
  fi
  # written 0644 whatever the caller's umask and sudo's (apt-cache policy reads it as the runner's user, apt's verifier
  # as _apt); trusted=no when the host's entries of the source say it (llvm_host_forms): apt reads one Trusted value
  # for a source, and refuses two that differ
  echo "deb [$([[ "${LLVM_TRUSTED_NO}" != true ]] || echo 'trusted=no ')signed-by=${keyring}] ${LLVM_URI}/ ${LLVM_SUITE} main" \
    > "${LLVM_WORK}/own.list"
  "${SUDO[@]}" install -m 0644 "${LLVM_WORK}/own.list" "${LLVM_APT_LIST}"
  if [[ "${keyring}" == "${LLVM_APT_KEYRING}" ]]; then
    LLVM_FETCH_KEYS="${LLVM_APT_KEY_FILE##*/} (${LLVM_APT_KEY_FINGERPRINT})"
    LLVM_FETCH_REMEDY=" -- a new archive key moves that file and LLVM_APT_KEY_FINGERPRINT together, in one commit"
  else
    LLVM_FETCH_KEYS="${keyring}, the keyring of the host's deb-src entry"
    LLVM_FETCH_REMEDY=""
  fi
  if ! fetch_retry "the ${LLVM_APT_HOST} index of ${LLVM_SUITE}" "${LLVM_URI}/dists/${LLVM_SUITE}/" llvm_fetch_index \
    "${LLVM_SUITE}" "${LLVM_APT_LIST}" || ! llvm_candidates_from "${LLVM_SUITE}" "$@"; then
    "${SUDO[@]}" rm -f "${LLVM_APT_LIST}"
    echo "::error::${LLVM_APT_LIST} removed again: apt reads its sources as before this script" >&2
    return 1
  fi
  LLVM_LIST_WRITTEN=true
}

install_ngtcp2() {
  # qb's QUIC transport is built solely on the ngtcp2 *OpenSSL* crypto helper
  # (ngtcp2_crypto_ossl), which requires OpenSSL >= 3.5 (the native QUIC-TLS API).
  # qb has no GnuTLS/BoringSSL/wolfSSL backend, so only the OpenSSL helper is usable;
  # when it is unavailable, QUIC simply stays auto-disabled (QB_WITH_QUIC=AUTO).
  local crypto_backend="none"

  if ! apt_has_package libngtcp2-dev; then
    notice "libngtcp2-dev not available on this image; QUIC stays auto-disabled."
    export_env QB_CI_NGTCP2_CRYPTO_BACKEND none
    return 0
  fi
  apt_retry install -y libngtcp2-dev

  if apt_has_package libngtcp2-crypto-ossl-dev; then
    apt_retry install -y libngtcp2-crypto-ossl-dev
    crypto_backend="ossl"
  else
    # Do NOT install the GnuTLS helper: qb cannot use it, so it would only add a
    # useless package and a misleading "fallback".
    notice "libngtcp2-crypto-ossl-dev not available (needs OpenSSL >= 3.5); QUIC stays auto-disabled."
  fi

  export_env QB_CI_NGTCP2_CRYPTO_BACKEND "${crypto_backend}"
}

# this script's list of an earlier run: set aside before the general update reads it, whatever the profile asks
llvm_set_aside_earlier_list
if [[ "${install_llvm_clang}" == true || "${install_llvm_format}" == true ]]; then
  # a host that lists apt.llvm.org's source: read, judged and fetched before the general update reads it
  llvm_before_update
fi

apt_retry update

# software-properties-common is an Ubuntu package that does not exist on Debian -- and the
# self-hosted Debian runner proved it: three retries of "Unable to locate package". It only
# ever mattered for add-apt-repository, which llvm.sh does not need on Debian. Install it
# where the archive has it, skip it loudly where it does not.
if apt-cache show software-properties-common >/dev/null 2>&1; then
  extra_repo_pkgs=(software-properties-common)
else
  echo "software-properties-common not in this distribution's archive (Debian) - skipping"
  extra_repo_pkgs=()
fi

packages=(
  ca-certificates
  cmake
  gnupg
  libargon2-dev
  lsb-release
  libssl-dev
  ninja-build
  # qb::json IS nlohmann::json, so this is not optional -- and since 3.0 qb no longer vendors a
  # fallback copy. Without it a build FetchContent's the pinned tag (fine for build+test) but an
  # INSTALLABLE build hard-stops, because a fetched nlohmann cannot be exported and shipping its
  # headers would put nlohmann/ back in the consumer's include root. install-consume and
  # package-consume both install, so both need the real package here.
  nlohmann-json3-dev
  openssl
  pkg-config
  wget
  zlib1g-dev
  # The opt-in zstd and brotli codecs (Huly QB-79): the CI lanes and the superproject presets build them.
  libzstd-dev
  libbrotli-dev
)

if [[ "${install_gcc}" == true ]]; then
  packages+=(gcc-14 g++-14)
fi

if [[ "${install_coverage}" == true ]]; then
  packages+=(gcovr lcov)
fi

if [[ "${install_google_test}" == true ]]; then
  packages+=(libgtest-dev libgmock-dev)
fi

if [[ "${install_google_benchmark}" == true ]]; then
  packages+=(libbenchmark-dev)
fi

apt_retry install -y "${packages[@]}" "${extra_repo_pkgs[@]}"

if [[ "${install_llvm_clang}" == true || "${install_llvm_format}" == true ]]; then
  # what llvm.sh installed whatever was asked (the lanes ran with it), and clang-format when asked
  llvm_packages=("clang-${LLVM_VERSION}" "lldb-${LLVM_VERSION}" "lld-${LLVM_VERSION}" "clangd-${LLVM_VERSION}")
  [[ "${install_llvm_format}" == true ]] && llvm_packages+=("clang-format-${LLVM_VERSION}")
  install_llvm_repo "${llvm_packages[@]}"
  apt_retry install -y "${llvm_packages[@]}"
fi

if [[ "${install_quic}" == true ]]; then
  install_ngtcp2
fi

if command -v openssl >/dev/null 2>&1; then
  export_env OPENSSL_EXECUTABLE "$(command -v openssl)"
fi

if [[ "${install_coverage}" == true ]]; then
  export_env GCOV_PATH "$(command -v gcov-14 || command -v gcov)"
fi
