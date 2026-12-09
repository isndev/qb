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
# any user dropped, the port as atoi reads it: http:// and https://, `:` and `:0` are ONE source to apt, measured);
# another suite of apt.llvm.org is no conflict and is only named -- is read before apt-get update reads it
# (llvm_before_update): the host's entries are parsed as apt reads them (llvm_other_sources: the files of sources.list.d
# apt reads -- a name of letters, digits, `_`, `-`, `:` and `.` --, a one-line entry's words decoded as apt decodes them
# -- %XX, `"`, a %00 kept as a NUL in the word, which goes on (`[tru%00sted=yes]` is an option apt does not know), a
# value read by StringToBool to its NUL --, a stanza whose non-empty `Enabled:` apt's StringToBool reads as false
# skipped; a one-line file apt refuses whole -- at the first line it refuses: a type it does not know or a type alone,
# an option it refuses (unparsable, too short, not assignment, no key, no value), no URI, no suite, a URI with no `:`,
# no component, a component after a flat suite -- holds no entry apt reads, and none of its entries is read: that line,
# naming no host, refuses the step at once -- the file, the line and apt's words, before any network: neither apt-get
# nor apt-cache reads the host's sources until it is mended (review 64-B i8) --); that line when it names the host, and
# an entry of the suite in a spelling of its URI or its suite this script reads -- judged by the path apt requests, the
# URI, `dists/` and the suite joined, as a server that normalises it reads it (a host in capitals, a port such as
# `:0443`, `//<codename>/`, `/<codename>/./`, a deb822 %XX escape, a path split across the URI and the suite such as
# `https://apt.llvm.org/ ../<codename>/dists/<suite>`, are another source to apt, which requests the path as written and
# such a server serves as the suite's, said; a flat entry whose joined Release URL is the source's own, such as
# `https://apt.llvm.org/ <codename>/dists/<suite>/` or `https://apt.llvm.org/<codename>/dists/ <suite>/`, is the source
# to apt -- measured on apt 2.8.4, QB-1283 round 66's probe (qb run 48348612925): beside the source's entry under
# another keyring, "Conflicting values set for option Signed-By" -- and judged as the source, its keyring against the
# pin, never copied or reused: it lists no `<suite>/main`, and this script's entry carries its keyring) -- that the host
# trusts unverified (trusted=yes, `Trusted: yes`: with no lists of the suite there apt takes its index unverified --
# with them it keeps the old index against a re-signed one and refuses an unsigned Release, measured --, and it refuses
# this script's entry beside it), that weakens its verification (allow-insecure, allow-weak,
# allow-downgrade-to-insecure), or, of the source, whose Signed-By is not one keyring path or an inline key is refused
# by name (llvm_host_forms); a trusted=no on every entry of the source is carried by this script's own entry (apt reads
# one value of Trusted for a source); then the keyring each names is read by gpg as the vendored key is, with NO
# network, and one of any other key, of none gpg reads, or whose pinned key is no longer valid refuses the step at once,
# naming the file, its line, the keyring and the fingerprints against the pin. Any other spelling of the host -- an
# entry, of any suite, whose URI holds the host's name before its path (its scheme, user and authority, a `/` between
# `[` and `]` not ending them; as apt holds it, its %XX decoded, in any case) while this script reads another host in it
# (names_host: the host in brackets, a URI with no `//`, a `/` in brackets in the user part; review 64-B m1) -- is
# refused by name before any network, whatever its suite, its options or its keyring: this script cannot read what apt
# requests through it. That rule closes the class (QB-1283 round 66): no further spelling is modelled. Outside it by
# construction: another repository -- a mirror, an address --, whose URI does not hold the name before its path (a
# mirror whose path holds it included), verified by its own key, and never the source of a candidate this script
# installs. One spelling of the port no host writes is read otherwise than apt reads it (round 65's lab), failing
# closed: a port past 2^32 (`:4294967296`, no port to apt's atoi, an int) is another source to this script -- judged as
# a spelling, its trusted=yes refused by name, never judged or reused as the source -- and the source to apt, which then
# holds it beside this script's entry or a reused one: apt-cache policy, the first reader of the pair (after the
# restricted fetch of this script's entry, or, beside a reused one, before the general update), refuses another keyring
# path or a Trusted value at once with apt's line, the same path or none leaving the source verified as its other
# entries are (review 64-B i1 a). A `: <port>` whose space a one-line word decodes (`:%20443`) is the port 443 to apt's
# atoi and to this script's, which skips white space as atoi does: another source to both (`:443`, https's own port: the
# same server), judged as a spelling, never reused (review 64-B i1 b). This script's own list of an earlier run is set
# aside first, whatever the profile asks (the general update would read it): its bytes are dropped when the step writes
# the source anew; it is dropped, said, when it is an entry of the source and the step reused a host's entry of that
# source -- the reuse proven (LLVM_REUSED): the suite's index fetched through it before the general update, and every
# package's candidate the suite's of the source after it --, whatever fails after that (the packages' install); it is
# put back, byte for byte, on every other path (any failure before the reuse is proven, a profile without clang, an
# earlier list of another suite). Where gpg is not installed yet it comes with the base packages (gnupg), and the
# keyrings are read then, before anything of the suite is installed. The suite's index is then fetched through a copy of
# those entries -- apt's order kept, each with its keyring, an inline key written 0644 in a root-owned 0755 directory,
# for apt's verifier runs as _apt -- BEFORE the general update: a refusal, a key error or anything else of the suite is
# told by its class below (the key error naming the HOST's keyrings), never by the general update's three generic
# attempts, which would read the same entries first. An entry `deb` signed-by a keyring of the pinned key alone is
# REUSED -- the organisation's io runners ship one, /etc/apt/sources.list.d/llvm-22.list, and apt refuses a second entry
# of the source under another keyring ("Conflicting values set for option Signed-By", the keyring compared by its PATH):
# every root lane that installed clang there failed on it with round 58's script --: no entry of this script's, the
# host's file never touched, the index the one fetched before the general update. An entry with no signed-by (llvm.sh's
# own line, add-apt-repository's archive_uri-https_apt_llvm_org_<codename>_-<codename>.list) is a warning: the host's
# global keys verify it alone, any of them; beside this script's entry, read after it, the source is verified by the pin
# -- apt 2.8.4 (the hosted ubuntu-24.04's and the io runners') refuses the pair only when the entry with no signed-by is
# read second, apt 3.0 never; any refusal of apt's is carried at once, never taken for an outage. apt compares a
# source's keyrings across its `deb` and `deb-src` entries (measured on apt 2.8.4): a host that lists the suite deb-src
# only, signed-by a keyring of the pin, gets this script's deb entry signed-by THAT keyring; with no signed-by, this
# script's own beside it; with its key written in its Signed-By field, a refusal that says so. The index of the source
# alone is fetched by apt, with its own retries, and what apt-get update printed decides (apt is read in the C locale).
# A REFUSAL is told at once with apt's line, never asked again: the suite not published ("does not have a Release file"
# -- apt 2.8.4 prints it once the InRelease was a 404, whatever the Release fallback then answered, 404, 403 or a 5xx:
# measured --, and "no longer has a Release file" where the suite's lists of an earlier fetch are there: measured), a
# 4xx other than 408 and 429 on dists/<suite>/InRelease or Release, apt refusing the entries of the source together
# ("Conflicting values set for option Signed-By"). So is a KEY error -- a `W:` line naming the host that says GPG error,
# signature verification, NO_PUBKEY, EXPKEYSIG, BADSIG or Missing key: gpgv's (apt 2.8.4: `W: GPG error: ... NO_PUBKEY`,
# then `E: ... is not signed`) and sqv's (apt 3.0: `W: OpenPGP signature verification failed`), and their form when the
# suite's lists of an earlier fetch are there -- `W:` lines alone and exit 0, the old index kept ("An error occurred
# during the signature verification. The repository is not updated and the previous index files will be used", apt
# 2.8.4, measured) -- whose error names the keyring that did not verify: llvm-snapshot.gpg.key and the pin below, which
# move together, or the host's. A suite served with NO signature -- "is not signed" for an InRelease or a Release the
# host answered with no fetch failed, "is no longer signed" with the suite's lists there (before apt looks at a
# `trusted` option), a Release.gpg answered 404 or 5xx alike (measured) -- is no key error: asked again, as a suite
# being published, its status naming it ("the suite was served unsigned"). Every other `E:` or `W:` line naming the host
# is asked again, apt's line its status: an index whose size or hash is not the one the InRelease gives ("Mirror sync in
# progress?" -- a suite being published again), a Release "not valid yet", a 5xx -- `E: Failed to fetch ... 503` when
# the host sent no body, `W: Failed to fetch ...` and exit 0 when it sent one and apt retried it itself (the 408 and 429
# the same) --, a fetch nothing answered (`Err:` and `W: Failed to fetch`, exit 0); and so is a failure that names no
# host -- apt's lists lock, which apt-get update does not wait for whatever DPkg::Lock::Timeout says (measured), or
# `timeout`'s 124 --, its status apt's last `E:` line or "timed out after 120 s". Asked again means three fetches at
# most, 10 s then 20 s apart, the third failure naming the host, the URL and the last status. An index that arrived and
# names no clang of the version is told at once. Then each package's candidate must be the suite's of THIS source --
# apt-cache policy lists the candidate version with the sources that hold it, and one must be the suite under a URI apt
# keys as this script's -- so a higher version of the same package elsewhere (the distribution's archive) and the suite
# under another source of apt.llvm.org are refused by name, never installed in its place. On any failure after this
# script's source was written, it is removed again, and the earlier run's list put back: apt reads its sources as before
# (a host's entry that was reused is left as it was, this script having written nothing; an earlier run's list of the
# source beside it is dropped, said, once the reuse is proven -- LLVM_REUSED, set when the suite was fetched through the
# host's entry before the general update AND every package's candidate was found to be the suite's of the source
# after it --, whatever fails after that, the packages' install: a second entry of the source, refused beside it when
# the keyrings differ; a failure before that puts it back). The script's list is written 0644 whatever the caller's
# umask. The packages are llvm.sh's (clang, lldb, lld and clangd of LLVM_VERSION) and clang-format when asked; the
# suite is apt.llvm.org's for the release's codename and a released branch, llvm-toolchain-<codename>-<version> (the
# snapshot's, no version in its name, is not one this script adds). QB_CI_APT_ETC (/etc/apt by default) is
# scripts/test-ci-linux-dependencies.py's alone: it runs this script against a directory of its own, apt, sudo and the
# network stubbed; no lane sets it.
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
LLVM_REUSED=""          # the host's entry this step reused, the reuse proven: the earlier list is dropped

# The EXIT trap: the earlier run's list -- its bytes dropped when the step wrote the source anew -- dropped, said, when
# it is an entry of the source (the suite under a URI apt keys as the source's: llvm_list_of_source) and the step reused
# a host's entry of that source, the reuse proven (LLVM_REUSED: the suite fetched through it before the general update,
# every package's candidate the suite's of the source after it), whatever failed after that -- the packages' own
# install --: the host's entry IS the source, and the earlier list would be a second entry of
# it, which apt refuses beside the host's when the two name different keyrings (the host's next update would fail on
# it); put back on every other path -- any failure before the reuse is proven, a profile without clang, an earlier list
# of another suite (an earlier run for another LLVM_VERSION: no entry of the source) -- apt then reads its sources as
# before this script; then this step's scratch directories removed (never the earlier list's bytes while it is not
# back)
llvm_cleanup() {
  local earlier
  if [[ -n "${LLVM_EARLIER}" && "${LLVM_LIST_WRITTEN}" != true ]]; then
    if [[ -n "${LLVM_REUSED}" ]] && llvm_list_of_source "${LLVM_EARLIER}"; then
      earlier="$(grep -v '^#' "${LLVM_EARLIER}" | tr -s '\n' ' ' || true)"
      echo "::notice::${LLVM_APT_LIST}, this script's list of an earlier run, dropped -- not put back: this step reused" \
        "${LLVM_REUSED}, the host's entry of the source, and fetched the suite through it; the earlier list" \
        "(${earlier% }) would be a second entry of that source, which apt refuses beside the host's when the two name" \
        "different keyrings" >&2
    elif "${SUDO[@]}" mv -f "${LLVM_EARLIER}" "${LLVM_APT_LIST}"; then
      if [[ -n "${LLVM_REUSED}" ]]; then
        echo "::notice::${LLVM_APT_LIST}, this script's list of an earlier run, put back as it was: it is no entry of" \
          "the source this step reused (${LLVM_REUSED})" >&2
      else
        echo "::notice::${LLVM_APT_LIST}, this script's list of an earlier run, put back as it was: this step neither" \
          "wrote the source anew nor reused a host's entry of it" >&2
      fi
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

# Whether $1, a list of this script's, holds an entry of the source: its suite under a URI apt keys as the source's
# (LLVM_AWK_LINE's spelling `=` or `~`)
llvm_list_of_source() {
  [[ -n "${LLVM_URI}" && -n "${LLVM_SUITE}" ]] || return 1
  LC_ALL=C awk -v uri="${LLVM_URI}" -v suite="${LLVM_SUITE}" -v host="${LLVM_APT_HOST}" -v path="/${LLVM_URI#*://*/}" \
    "${LLVM_AWK_BOOL}${LLVM_AWK_LINE}" "$1" | awk '$5 == "=" || $5 ~ /^~/ { found = 1 } END { exit found ? 0 : 1 }'
}

# This script's own list of an earlier run (a host where the step ran before), SET ASIDE before the general update
# reads it -- moved into LLVM_WORK, its bytes kept -- whatever the profile asks (one that asks no LLVM included: that
# update would read it all the same, a refusal of the suite then ending in apt_retry's three generic attempts), said;
# its bytes dropped when the step writes the source anew; dropped by the EXIT trap, said, when it is an entry of the
# source and the step reused a host's entry of that source, the reuse proven (LLVM_REUSED), whatever fails after that;
# put back by the EXIT trap on every other path. The file is this script's: install_llvm_repo writes it whole
llvm_set_aside_earlier_list() {
  [[ -e "${LLVM_APT_LIST}" ]] || return 0
  [[ -n "${LLVM_WORK}" ]] || LLVM_WORK="$(mktemp -d)"
  echo "::notice::${LLVM_APT_LIST}, this script's list of an earlier run, set aside before apt-get update reads it:" \
    "$(grep -v '^#' "${LLVM_APT_LIST}" | tr -s '\n' ' ' || true)-- put back as it was unless this step writes the" \
    "source anew, or reuses a host's entry of the source this list is an entry of" >&2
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
  if LC_ALL=C awk -v key="${LLVM_SRCKEY}" -v suite="$1/main" "${LLVM_AWK_BOOL}"'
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
  function hex(h) {
    return (index("0123456789abcdef", tolower(substr(h, 1, 1))) - 1) * 16 + index("0123456789abcdef", tolower(substr(h, 2, 1))) - 1
  }
  # C atoi, as apt reads a port (URI::CopyFrom): its leading white space skipped, then a sign and the decimal digits
  # that begin the text, 0 for none -- an unsigned int then (URI::Port): `:%20443` of a one-line word is the port 443
  function port_of(t,   d) {
    sub(/^[[:space:]]+/, "", t)
    if (!match(t, /^[-+]?[0-9]+/)) return 0
    d = substr(t, RSTART, RLENGTH)
    if (substr(d, 1, 1) == "-") return (substr(d, 2) + 0 == 0 ? 0 : 4294967296 - substr(d, 2))
    sub(/^[+]/, "", d)
    return d + 0
  }
  # the key apt compares two entries of a source by (URItoFileName, in debmetaindex.cc): the URI with its access
  # method and any user (to its last `@`) dropped, the host as written, the port as atoi reads it -- `:`, `:0`, `:abc`
  # no port, `:0443` the port 443 --, the path as written, a slash added when it does not end with one: http:// and
  # https:// of one suite are ONE source, a host in capitals, an explicit port, `//<codename>/` or `/<codename>/./`
  # another (measured on apt 2.8.4 and apt 3.0.3)
  function apt_key(v,   i, rest, auth, p, port, c) {
    i = index(v, "://")
    if (!i) return ""
    rest = substr(v, i + 3)
    i = index(rest, "/")
    auth = (i ? substr(rest, 1, i - 1) : rest)
    p = (i ? substr(rest, i) : "/")
    sub(/^.*@/, "", auth)
    if (match(auth, /:[^:]*$/)) {
      c = RSTART # port_of matches too
      port = port_of(substr(auth, c + 1))
      auth = substr(auth, 1, c - 1) (port ? ":" sprintf("%.0f", port) : "")
    }
    if (p !~ /\/$/) p = p "/"
    return auth p
  }
  # the %XX escapes of a path decoded, as a server decodes the path of a request
  function unescaped(v,   out, i, c) {
    out = ""
    for (i = 1; i <= length(v); i++) {
      c = substr(v, i, 1)
      if (c == "%" && substr(v, i + 1, 2) ~ /^[0-9A-Fa-f][0-9A-Fa-f]$/) {
        out = out sprintf("%c", hex(substr(v, i + 1, 2)))
        i += 2
      } else
        out = out c
    }
    return out
  }
  # a path with its empty and `.` segments dropped and each `..` taking the one before it off, as a server that
  # normalises the path of a request reads it (remove_dot_segments of RFC 3986, the slashes merged)
  function normal_path(p,   n, s, i, k, seg, out) {
    n = split(p, s, "/")
    k = 0
    for (i = 1; i <= n; i++) {
      if (s[i] == "" || s[i] == ".") continue
      if (s[i] == "..") { if (k > 0) k--; continue }
      seg[++k] = s[i]
    }
    out = ""
    for (i = 1; i <= k; i++) out = out "/" seg[i]
    return out == "" ? "/" : out
  }
  # apt.llvm.org in any spelling apt requests it by, whatever apt keys it as: the host in any case, after any user, with
  # any port, with or without its trailing dot
  function names_host(v,   i, rest, auth) {
    i = index(v, "://")
    if (!i) return 0
    rest = substr(v, i + 3)
    i = index(rest, "/")
    auth = tolower(i ? substr(rest, 1, i - 1) : rest)
    sub(/^.*@/, "", auth)
    sub(/:.*$/, "", auth)
    sub(/[.]$/, "", auth)
    return auth == host
  }
  # the part of a URI before its path -- its scheme, its `//`, its user and its authority --: the URI up to the first
  # `/` after the scheme that is not between `[` and `]` (where apt goes on looking for the end of the authority)
  function before_path(v,   i, out, rest, c, depth) {
    i = index(v, ":")
    out = (i ? substr(v, 1, i) : "")
    rest = (i ? substr(v, i + 1) : v)
    if (substr(rest, 1, 2) == "//") {
      out = out "//"
      rest = substr(rest, 3)
    }
    depth = 0
    for (i = 1; i <= length(rest); i++) {
      c = substr(rest, i, 1)
      if (c == "[") depth++
      else if (c == "]" && depth > 0) depth--
      else if (c == "/" && depth == 0) break
      out = out c
    }
    return out
  }
  # whether the URI holds the name of the host before its path (before_path) -- as apt holds it, then its %XX decoded,
  # in any case: the host in a spelling names_host does not read (the host in brackets, a URI with no `//`, a `/` in
  # brackets in the user part) holds it there, a mirror whose path holds it does not; an entry whose URI holds it while
  # names_host reads another host is refused by name (llvm_host_forms): this script reads no host of it, and apt may
  # request apt.llvm.org through it (QB-1283 round 66, the rule that closes the class)
  function holds_host(v) {
    return index(tolower(unescaped(before_path(v))), host) > 0
  }
  # the path of the index an entry -- its URI v, its suite d -- has apt request, as a server that normalises the path
  # of a request reads it: apt joins the URI, `dists/` and the suite (the URI and the suite alone for a suite that ends
  # with `/`, the flat form) and requests the joined path as written, whichever of the two spells a `..`, a `.` or a
  # `//` (measured on apt 3.0.3: `deb https://apt.llvm.org/ ../<codename>/dists/<suite> main` asks for
  # /dists/../<codename>/dists/<suite>/InRelease, which such a server serves as the index of the suite); the path of the
  # URI as apt holds it -- a deb822 value as written, a one-line word decoded once by apt --, its %XX decoded by the
  # server; a `%` of the suite quoted by apt (a deb822 `llvm-toolchain-...-2%32` is asked as `...-2%2532`: measured), so
  # the server reads the suite as apt holds it. The dot segments and repeated slashes normalised over the joined path
  # (remove_dot_segments of RFC 3986, the slashes merged): a `..` of the suite takes off a segment of the path of the
  # URI, `dists/` included
  function requested(v, d,   i, rest, p) {
    i = index(v, "://")
    rest = substr(v, i + 3)
    i = index(rest, "/")
    p = (i ? substr(rest, i) : "/")
    return normal_path(unescaped(p) (d ~ /\/$/ ? "/" : "/dists/") d)
  }
  # the Release URL an entry has apt join -- its URI as apt holds it, a slash added when none ends it, then nothing for
  # the suite `/`, the suite for one that ends with `/` (the flat form), `dists/`, the suite and `/` for any other --
  # keyed as apt keys a URI (apt_key: the access method and any user off, the port as atoi reads it, the path as
  # written): a flat entry such as `https://apt.llvm.org/ <codename>/dists/<suite>/` joins to the very URL the source
  # does
  function joined(v, d) {
    if (v !~ /\/$/) v = v "/"
    return apt_key(v (d == "/" ? "" : d ~ /\/$/ ? d : "dists/" d "/"))
  }
  # a URI made one word that apt reads back as it holds it (a one-line word is decoded by apt): `%` as %25, `"` as %22,
  # the NUL a one-line word kept (LLVM_AWK_LINE: the byte 01 here) as %00, and every other octet below 0x21 as its %XX
  # -- white space, a decoded line feed among them, never ends a field or a line of this script (review 64-B i2) --:
  # the copy of the entries of the host (llvm_copy_host_entries) is a one-line file
  function word_of(v,   i) {
    gsub(/%/, "%25", v)
    gsub(/"/, "%22", v)
    gsub(sprintf("%c", 1), "%00", v)
    for (i = 2; i <= 32; i++) gsub(sprintf("%c", i), sprintf("%%%02X", i), v)
    return v
  }
  # a value made one field of the lines of this script: white space -- a decoded line feed included -- as `_`
  function token(v) {
    gsub(/[[:space:]]+/, "_", v)
    return v
  }
  # the spelling of an entry -- its URI and its suite as apt reads them: "=" for the URI of this script and the suite,
  # "~<uri>" for another spelling of the same source to apt (the suite, a URI apt keys as the URI of this script),
  # "!<uri>%20<the suite>" for another source to apt whose requests name the suite of the host -- the host as
  # names_host reads it, the joined path /<codename>/dists/<suite> (another key, the suite in another spelling, or a
  # path split across the URI and the suite) --, "^<uri>%20<the suite>" for such an entry whose joined Release URL is
  # the URL of the source itself (a flat entry: the source to apt, measured on apt 2.8.4 -- an entry of the source,
  # judged as it, never copied or reused), "?<uri>%20<the suite>" for an entry whose URI holds the name of the host
  # while names_host reads another host (a spelling of the host this script does not read: refused by name, whatever its
  # suite), "" for none of them
  function spelling(v, d,   s) {
    if (d == suite) {
      s = v
      sub(/\/$/, "", s)
      if (s == uri) return "="
      if (apt_key(v) == apt_key(uri)) return "~" word_of(v)
    }
    if (names_host(v) && requested(v, d) == path "/dists/" suite)
      return (joined(v, d) == joined(uri, suite) ? "^" : "!") word_of(v) "%20" word_of(d)
    if (!names_host(v) && holds_host(v)) return "?" word_of(v) "%20" word_of(d)
    return ""
  }'

# A one-line sources file read entry by entry as apt reads it (sourcelist.cc; measured on apt 3.0.3, QB-1283 rounds
# 64 and 65): the line cut at its first `#` outside an option's brackets, its type the first word as written; then its
# words read by apt's ParseQuoteWord (apt-pkg/contrib/strutl.cc: a `"` reaches the next `"`, a `[` the next `]`, %XX
# decoded and `"` dropped -- `https://apt.llvm.org/%6Eoble/`, `"https://..."`, `[tru%73ted=yes]` are the source and
# trusted=yes to apt --, a %00 kept as a NUL in the word, which goes on: `[tru%00sted=yes]` is an option apt does not
# know, the file read): `[` the options `]`, each refused as apt refuses it -- unparsable, too short (fewer than three
# characters), not assignment (no `=`), no key, no value --, the URI, the suite, the component (none after a suite
# that ends with `/`, the flat form; one after any other). apt reads a file up to the first line it refuses -- a type
# it does not know (anything but deb and deb-src), a type alone ("Malformed line ... (type)"), an option above, no URI,
# no suite, a URI with no `:` ("URI parse"),
# no component, or one after a flat suite ("absolute Suite Component") -- and then refuses the whole file, the whole
# list of sources with it
# (measured): none of the file's entries is one apt reads. One line per entry of the suite (awk's -v uri, suite, host,
# path): "<line> <type> <trusted> <options> <spelling> <keyring>" as llvm_other_sources says, written only when apt
# reads the whole file; else one line alone: the line apt refuses the file at, when it names the host -- "<line>
# <type> - malformed:<what apt says>:<the word apt names> <spelling, or !- when its URI and suite name no entry of the
# suite> -" --, or "<line> <type> - refused:<what apt says>:<the word apt names> - -" when it does not
LLVM_AWK_LINE='
  # ParseQuoteWord from pos: spaces skipped, one word to the next white space; W the word -- %XX decoded, `"` dropped;
  # a %00 kept as a NUL (NUL here: a byte the lines of this script carry as %00), and WNUL its place in W, the first,
  # 0 for none: apt reads the option names, the URI and the suite as the whole word, a value it reads as a C string to
  # its first NUL (StringToBool) --, the position after it and the white space that follows returned; 0 when there is
  # no word, or a `"` or a `[` is not closed
  function word(s, pos,   n, c, k, start, raw, i, h) {
    n = length(s)
    while (pos <= n && substr(s, pos, 1) == " ") pos++
    if (pos > n) return 0
    start = pos
    while (pos <= n && substr(s, pos, 1) !~ /[[:space:]]/) {
      c = substr(s, pos, 1)
      if (c == "\"" || c == "[") {
        k = index(substr(s, pos + 1), (c == "\"") ? "\"" : "]")
        if (!k) return 0
        pos += k
      }
      pos++
    }
    raw = substr(s, start, pos - start)
    W = ""
    WNUL = 0
    for (i = 1; i <= length(raw); i++) {
      c = substr(raw, i, 1)
      if (c == "%" && substr(raw, i + 1, 2) ~ /^[0-9A-Fa-f][0-9A-Fa-f]$/) {
        h = hex(substr(raw, i + 1, 2))
        if (h == 0 && !WNUL) WNUL = length(W) + 1
        W = W (h == 0 ? NUL : sprintf("%c", h))
        i += 2
      } else if (c != "\"")
        W = W c
    }
    while (pos <= n && substr(s, pos, 1) ~ /[[:space:]]/) pos++
    return pos
  }
  # StringToBool of a value that holds a NUL: strtol never converts it whole (it stops at the NUL), so apt reads only
  # the words before the NUL -- yes, true, with, on, enable; no, false, without, off, disable --, in any case
  function word_on(v) {
    v = tolower(v)
    return v == "yes" || v == "true" || v == "with" || v == "on" || v == "enable"
  }
  function word_off(v) {
    v = tolower(v)
    return v == "no" || v == "false" || v == "without" || v == "off" || v == "disable"
  }
  # the line apt refuses the file at (`why` apt words, `what` the word it names): kept as the one line of the file --
  # named when it names the host (its URI and suite read as written when they can be, else its words decoded as apt
  # decodes them) --, the lines of the file read before it dropped; the caller stops reading the file
  function refuse(why, what, u, d,   sp, l) {
    sp = (u == "" || d == "") ? "" : spelling(u, d)
    l = line
    gsub(/[[:space:]]+/, " ", l)
    what = word_of(what)
    gsub(/,/, "%2C", what)
    gsub(/ /, "_", why)
    if (sp == "" && tolower(unescaped(l)) !~ ("://([^/@ ]*@)?" hre))
      REFUSED = NR " " word_of(type) " - refused:" why ":" what " - -"
    else
      REFUSED = NR " " word_of(type) " - malformed:" why ":" what " " (sp == "" ? "!-" : sp) " -"
  }
  BEGIN { hre = host; gsub(/[.]/, "[.]", hre); NUL = sprintf("%c", 1) }
  {
    line = $0
    at = 1
    while ((p = index(substr(line, at), "#")) > 0) {
      p += at - 1
      pre = substr(line, 1, p - 1)
      if (gsub(/\[/, "[", pre) > gsub(/\]/, "]", pre)) { at = p + 1; continue } # "a # in an option": kept
      line = substr(line, 1, p - 1)
      break
    }
    sub(/^[ \t\r]+/, "", line)
    if (!match(line, /^[^[:space:]]+/)) next
    type = substr(line, 1, RLENGTH)
    if (substr(line, RLENGTH + 1) !~ /[^[:space:]]/) { refuse("line", type, "", ""); exit } # "Malformed line (type)"
    if (type != "deb" && type != "deb-src") { refuse("type", type, "", ""); exit } # "Type <t> is not known"
    pos = RLENGTH + 1
    while (pos <= length(line) && substr(line, pos, 1) ~ /[[:space:]]/) pos++
    key = "-"; keynul = 0; trusted = "-"; bad = ""; mal = ""; open = 0
    if (substr(line, pos, 1) == "[") {
      open = pos
      pos++
      while (pos <= length(line) && substr(line, pos, 1) ~ /[[:space:]]/) pos++
      while (substr(line, pos, 1) != "]") {
        np = word(line, pos)
        if (!np) { mal = "unparsable"; what = substr(line, pos); break }
        o = W
        if (length(o) < 3) { mal = "too short"; what = o; break }
        if (substr(o, length(o)) == "]") { # apt: the option that ends where the block does, at its `]`
          for (q = np; q > 0 && substr(line, q, 1) != "]"; q--) ;
          if (q < 1) { mal = "unparsable"; what = o; break }
          np = q
          o = substr(o, 1, length(o) - 1)
        }
        pos = np
        e = index(o, "=")
        if (!e) { mal = "not assignment"; what = o; break }
        if (e == 1) { mal = "no key"; what = o; break }
        if (e == length(o)) { mal = "no value"; what = o; break }
        # a NUL in the name: a name apt does not know -- no name below holds the byte that stands for it
        name = substr(o, 1, e - 1); value = substr(o, e + 1)
        if (WNUL > e) {
          # a NUL in the value: StringToBool reads the words before it alone; a keyring path that holds one is none
          # this script reads
          cut = substr(value, 1, WNUL - e - 1)
          if (name == "signed-by") { key = value; keynul = 1 }
          if (name == "trusted") trusted = (word_off(cut) ? "no" : (word_on(cut) ? "yes" : "?" token(word_of(value))))
          if (weakens(name) && !word_off(cut)) bad = bad (bad == "" ? "" : ",") name "=" token(word_of(value))
          continue
        }
        if (name == "signed-by") { key = value; keynul = 0 }
        if (name == "trusted") trusted = (bool_off(value) ? "no" : (bool_on(value) ? "yes" : "?" token(value)))
        if (weakens(name) && !bool_off(value)) bad = bad (bad == "" ? "" : ",") name "=" token(value)
      }
      if (mal == "") {
        pos++
        while (pos <= length(line) && substr(line, pos, 1) ~ /[[:space:]]/) pos++
      }
    }
    if (mal != "") {
      # the URI and the suite read past the block as written when they can be
      u = ""; d = ""
      q = index(substr(line, open), "]")
      if (q && (np = word(line, open + q))) {
        u = W
        if (word(line, np)) d = W
      }
      refuse(mal, what, u, d)
      exit
    }
    if (!(np = word(line, pos))) { refuse("URI", "", "", ""); exit }
    u = W
    if (!(np = word(line, np))) { refuse("Suite", "", u, ""); exit }
    d = W
    if (!index(u, ":")) { refuse("URI parse", u, u, d); exit } # FixupURI: no `:`, no URI to apt
    # a flat suite (ending with `/`) takes no component, any other one at least one
    if (d ~ /\/$/ && word(line, np)) { refuse("absolute Suite Component", W, u, d); exit }
    if (d !~ /\/$/ && !word(line, np)) { refuse("Component", "", u, d); exit }
    sp = spelling(u, d)
    if (sp == "") next
    if (key != "-" && (keynul || key !~ /^\/[^,[:space:]]+$/)) key = "?" token(keynul ? word_of(key) : key)
    ENTRIES[++N_ENTRIES] = NR " " type " " trusted " " (bad == "" ? "-" : bad) " " sp " " key
  }
  END {
    if (REFUSED != "") { print REFUSED; exit }
    for (i = 1; i <= N_ENTRIES; i++) print ENTRIES[i]
  }'

# $1: the URI (no trailing slash), $2: the suite, $3: a scratch directory. No network, no gpg. Every file naming
# apt.llvm.org as written in the sources apt reads but this script's list is named (a ::notice::); every file is read,
# and each enabled entry that names THIS suite of the host is one line, in apt's reading order: "<file>:<line>
# <deb|deb-src> <trusted> <options> <spelling> <keyring>". An entry is read as apt reads it: a one-line file by
# LLVM_AWK_LINE -- its words decoded by apt's ParseQuoteWord (%XX, `"`, a %00 kept), its options refused as apt refuses
# them; a file apt refuses whole (at the first line it refuses) gives no entry: that line, when it names no host, is an
# ::error:: here at once, exit 1 (apt-get update and apt-cache fail on that file; review 64-B i8), when it names the
# host one line for llvm_host_forms --, a deb822 file (*.sources) stanza by stanza, its values as written (apt decodes
# none: measured on apt 3.0.3). apt keys a source by its suite and its URI with the access method and any user dropped,
# the host as written, the port as atoi reads it, the path as written, a trailing slash added (URItoFileName; measured
# on apt 2.8.4 -- review 61 m3 -- and on apt 3.0.3 -- review 62 d7): another suite of the host is no conflict, http://
# and https:// (and HTTPS://, `:`, `:0`) of the suite are ONE source -- an entry of either goes to LLVM_HOST_ENTRIES,
# judged, copied and reused as the source (spelling `=` for the script's own URI, `~<the URI as apt reads it, one word>`
# for another) --, and a host in capitals, an explicit port (`:443`, `:0443`), a spelling of the path apt requests as
# written and a server that normalises the path serves as the suite's (`//<codename>/`, `/<codename>/./`, a deb822 %XX
# escape: lab 2 of round 64), the suite in such a spelling, or the path split across the URI and the suite (the URI,
# `dists/` and the suite joined: `https://apt.llvm.org/ ../<codename>/dists/<suite>`; round 65's lab) is ANOTHER source
# of the suite: LLVM_HOST_SPELLINGS (spelling `!<the URI>%20<the suite>`), judged for what takes verification away,
# never copied or reused; a flat entry whose joined Release URL is the source's own (`https://apt.llvm.org/
# <codename>/dists/<suite>/`) is THE source to apt (measured on apt 2.8.4: two keyrings of it refused together) --
# LLVM_HOST_ENTRIES, spelling `^<the URI>%20<the suite>`, judged as the source, never copied or reused --; and an entry,
# of any suite, whose URI holds the host's name before its path while names_host reads another host in it (the host in
# brackets, a URI with no `//`, a `/` in brackets in the user part: review 64-B m1) is a spelling of the host this
# script does not read -- spelling `?<the URI>%20<the suite>`, refused by name by llvm_host_forms. trusted: `yes` when
# the entry says trusted=yes (deb822 `Trusted: yes`, any value apt reads as true), `no` for a value apt reads as false
# (the empty one too), "?<the value>" for a value apt reads as neither (how apt takes it is not this script's to guess),
# `-` with none. options: `-`, or the options that take verification away and are not read as false -- allow-insecure,
# allow-weak, allow-downgrade-to-insecure (deb822 Allow-Insecure, Allow-Weak, Allow-Downgrade-To-Insecure) --, each
# "<name>=<value>", comma-separated; or, for the line naming the host that apt refuses a one-line file at -- the whole
# file with it --, "malformed:<apt's words>:<the word it names>" alone. keyring: its signed-by when it is ONE absolute
# path, `-` for none, "inline:<a file of $3>" for a deb822 Signed-By that holds the key itself, or "?<the value>" for
# any other form (fingerprints, a list: apt reads them, this script does not). A deb822 file's field names are read in
# any case, a stanza whose `Enabled:` apt reads as false skipped, its Types read (deb, deb-src or both: one line each),
# a Signed-By read over its continuation lines (an inline key when the value begins its armour, else a path, wherever it
# stands). A file the awk fails on refuses the step by name (exit 1), its entries never taken for none. Nothing of the
# host's is written or removed here; llvm_host_forms then llvm_host_keyrings say what each entry is
LLVM_HOST_ENTRIES=""
LLVM_HOST_SPELLINGS=""
llvm_other_sources() {
  local f hits entries where type trusted opts spell key path rc
  LLVM_HOST_ENTRIES=""
  LLVM_HOST_SPELLINGS=""
  path="${1#*://*/}"
  path="/${path}"
  while IFS= read -r f; do
    [[ -f "${f}" && "${f}" != "${LLVM_APT_LIST}" ]] || continue
    rc=0
    # the host as written, in any case, after any user (review 61 m3): said; every file is read all the same -- apt
    # decodes a one-line word (`apt%2Ellvm.org`), and a `#` in an option block is no comment to it (review 62 d7)
    hits="$(grep -n -i -E "^[^#]*://([^/@[:space:]]*@)?${LLVM_APT_HOST//./[.]}" "${f}" || true)"
    [[ -z "${hits}" ]] || echo "::notice::${f} names ${LLVM_APT_HOST} too: $(tr '\n' ' ' <<< "${hits}")" >&2
    # one line per entry of this source: "<line> <type> <trusted> <its signed-by, - for none>"; a key written in a
    # deb822 field is put in a file of $3 and given as "inline:<that file>"
    # the reading is checked, never left to `set -e` (a caller's `||` turns it off in here): a file this script cannot
    # read refuses the step by name -- an entry it holds is never taken for none
    if [[ "${f}" == *.sources ]]; then
      entries="$(LC_ALL=C awk -v uri="$1" -v suite="$2" -v dir="$3" -v name="${f##*/}" -v host="${LLVM_APT_HOST}" -v path="${path}" "${LLVM_AWK_BOOL}"'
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
        function done_(   k, j, sp) {
          if (at && on) {
            key = ""
            n = split(types, t, /[ \t]+/)
            for (k = 1; k <= nu; k++)
              for (j = 1; j <= ns; j++) {
                sp = spelling(us[k], ss[j])
                if (sp == "") continue
                if (key == "") key = key_of()
                for (i = 1; i <= n; i++) if (t[i] == "deb" || t[i] == "deb-src") print at, t[i], trusted, (opts == "" ? "-" : opts), sp, key
              }
          }
          at = 0; on = 1; nu = 0; ns = 0; sbv = ""; field = ""; inl = ""; types = ""; trusted = "-"; opts = ""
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
            if (w[i] == "") continue
            if (field == "uris") us[++nu] = w[i]
            if (field == "suites") ss[++ns] = w[i]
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
        END { done_() }' "${f}")" || rc=$?
    else
      entries="$(LC_ALL=C awk -v uri="$1" -v suite="$2" -v host="${LLVM_APT_HOST}" -v path="${path}" "${LLVM_AWK_BOOL}${LLVM_AWK_LINE}" "${f}")" || rc=$?
    fi
    if ((rc != 0)); then
      echo "::error::${f}: this script could not read it (awk exit ${rc}): its entries are not judged, and an entry of" \
        "${LLVM_APT_HOST} there would pass unread -- refused, nothing written" >&2
      return 1
    fi
    while read -r where type trusted opts spell key; do
      [[ -n "${where}" ]] || continue
      if [[ "${opts}" == refused:* ]]; then
        # a line apt refuses its whole file at, naming no host: none of the file's entries is one apt reads, and
        # neither apt-get nor apt-cache reads the host's sources until it is mended -- an error at once, the file, the
        # line and apt's words (review 64-B i8): never a warning then the general update's three generic attempts
        opts="${opts#refused:}"
        echo "::error::${f}:${where}: a $([[ "${opts%%:*}" =~ ^(type|line)$ ]] && echo line || echo "${type} entry")" \
          "$(llvm_refusal "${opts%%:*}" "${opts#*:}"), and the list of sources with it: none of its entries is one" \
          "apt reads -- neither apt-get nor apt-cache reads the host's sources until it is mended; refused, nothing" \
          "written" >&2
        return 1
      fi
      if [[ "${spell}" == \!* || "${spell}" == \?* ]]; then
        LLVM_HOST_SPELLINGS+="${f}:${where} ${type} ${trusted} ${opts} ${spell} ${key}"$'\n'
      else
        LLVM_HOST_ENTRIES+="${f}:${where} ${type} ${trusted} ${opts} ${spell} ${key}"$'\n'
      fi
    done <<< "${entries}"
  done < <(llvm_source_files)
}

# Each entry of LLVM_HOST_ENTRIES and LLVM_HOST_SPELLINGS -- this suite of apt.llvm.org in a spelling of its URI this
# script reads, and an entry of any suite in one it does not -- read for what this script judges with no network and no
# gpg, before anything else (exit 1, nothing written; this script's list of an earlier run, set aside before, is put
# back by the EXIT trap, said):
#  - the line naming the host that apt refuses a one-line file at -- an option "[option] unparsable" (a `"` not
#    closed), "too short" (fewer than three characters), "not assignment" (`[trusted]`: no `=`), "no key" (`[=yes]`),
#    "no value" (`[trusted=]`); no URI, no suite, a URI with no `:` ("URI parse"), no component, a component after a
#    flat suite ("absolute Suite Component"); a type apt does not know, a type alone --: apt refuses the whole file, the
#    general update
#    with it (each measured on apt 3.0.3): refused by name, apt's words given, whatever suite the entry names, never
#    read as an option or as none;
#  - a spelling of the host this script does not read (spelling `?`: the URI holds the host's name before its path,
#    names_host reads another host in it -- the host in brackets, a URI with no `//`, a `/` in brackets in the user
#    part; review 64-B m1): refused by name, whatever its suite, its options or its keyring -- the rule that closes the
#    class, no further spelling modelled; another repository whose URI does not hold the name before its path (a
#    mirror, its path holding the name or not; an address) is outside by construction;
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
#  - of the source (LLVM_HOST_ENTRIES, http:// or https://): a Signed-By that is not ONE absolute path or an inline key
#    (a fingerprint, a list, ...): refused by name -- this script reads one keyring path or an inline key --; an
#    explicit trusted value read as false beside an entry with none: apt refuses the two together (two values of Trusted
#    for one source): refused by name; an explicit false on every entry: this script's own entry, when it writes one,
#    carries trusted=no too (LLVM_TRUSTED_NO), apt reading one value;
#  - of another source of the suite (LLVM_HOST_SPELLINGS: a host in capitals, an explicit port, a spelling of the path
#    or of the suite, or a path split across the two, apt keys as another source -- verified by its own keyring or the
#    global keys, never the pin) refused for none of the above: said (a ::notice::) -- this script installs only a
#    candidate its own source holds (llvm_candidates_from); a flat entry whose joined Release URL is the source's own
#    (spelling `^`, LLVM_HOST_ENTRIES) is the source to apt (measured on apt 2.8.4): named so, and judged by the rules
#    of the source above and by llvm_host_keyrings.
LLVM_TRUSTED_NO=false
# $1: a URI (and a suite) as a line of this script's spells it, one word (word_of in LLVM_AWK_BOOL): as apt reads it
llvm_shown() {
  local s="$1"
  s="${s//%20/ }"
  s="${s//%09/$'\t'}"
  s="${s//%22/\"}"
  s="${s//%2C/,}"
  printf '%s' "${s//%25/%}"
}
# $1: what apt says of the line it refuses a one-line file at (LLVM_AWK_LINE's word, `_` for a space), $2: the word it
# names, as a line of this script's spells it. What the line holds, then apt's words: "<what>: apt refuses the whole
# file (<apt's words>)" -- the five option refusals, no URI, no suite, a URI with no `:`, no component, a component
# after a flat suite, a type it does not know, a type alone (each measured on apt 3.0.3)
llvm_refusal() {
  local why="${1//_/ }" item
  item="$(llvm_shown "$2")"
  case "${why}" in
    "no value") item="with the option ${item} and no value" ;;
    "no key") item="with the option ${item} and no key" ;;
    "not assignment") item="with the option ${item}, not an assignment" ;;
    "too short") item="with the option ${item}, too short" ;;
    unparsable) item="with options apt cannot parse (${item})" ;;
    URI) item="with no URI" ;;
    "URI parse") item="with a URI apt cannot parse (${item}: no \`:\`)" ;;
    Suite) item="with no suite" ;;
    Component) item="with no component" ;;
    "absolute Suite Component") item="with a component (${item}) after a suite that ends with /, the flat form" ;;
    type) item="whose type apt does not know (${item})" ;;
    line) item="holding a type alone (${item})" ;;
  esac
  case "${why}" in
    type) printf '%s' "${item}: apt refuses the whole file (\"Type '$(llvm_shown "$2")' is not known\")" ;;
    line) printf '%s' "${item}: apt refuses the whole file (\"Malformed line ... (type)\")" ;;
    URI | "URI parse" | Suite | Component | "absolute Suite Component")
      printf '%s' "${item}: apt refuses the whole file (\"Malformed entry ... (${why})\")" ;;
    *) printf '%s' "${item}: apt refuses the whole file (\"[option] ${why}\")" ;;
  esac
}
llvm_host_forms() {
  local where type trusted opts spell key item uri explicit=false absent=false items why
  LLVM_TRUSTED_NO=false
  while read -r where type trusted opts spell key; do
    [[ -n "${where}" ]] || continue
    # what the entry lists: the URI as apt reads it, then the suite (an entry of another source spells both its own way)
    case "${spell}" in
      =) uri="${LLVM_URI}/ ${LLVM_SUITE}" ;;
      \~*) uri="$(llvm_shown "${spell:1}") ${LLVM_SUITE}" ;;
      *) uri="$(llvm_shown "${spell:1}")" ;;
    esac
    if [[ "${opts}" == malformed:* ]]; then
      item="${opts#malformed:}"
      why="${item%%:*}"
      if [[ "${spell}" == "!-" ]]; then
        uri="${where}: a $([[ "${why}" =~ ^(type|line)$ ]] && echo line || echo "${type} entry") naming ${LLVM_APT_HOST}"
      else
        uri="${where} lists ${uri} (${type})"
      fi
      echo "::error::${uri} $(llvm_refusal "${why}" "${item#*:}") -- refused, nothing written" >&2
      return 1
    fi
    if [[ "${spell}" == \?* ]]; then
      echo "::error::${where} lists ${uri} (${type}): a spelling of ${LLVM_APT_HOST} this script does not read -- the" \
        "URI holds its name before its path and this script reads another host in it, where apt may request" \
        "${LLVM_APT_HOST} (the host in brackets, a URI with no //, a / in the user part): refused, nothing written" >&2
      return 1
    fi
    if [[ "${trusted}" == yes ]]; then
      echo "::error::${where} lists ${uri} (${type}) trusted=yes: the host trusts the source unverified -- refused," \
        "nothing written" >&2
      return 1
    fi
    if [[ "${trusted}" == \?* ]]; then
      echo "::error::${where} lists ${uri} (${type}) trusted=${trusted#\?}, a value apt's StringToBool reads as" \
        "neither: the host may trust the source unverified -- refused, nothing written" >&2
      return 1
    fi
    if [[ "${opts}" != - ]]; then
      IFS=, read -r -a items <<< "${opts}"
      for item in "${items[@]}"; do
        if [[ "${where%:*}" == *.sources ]]; then
          # the deb822 field: apt 2.8.4 reads none of the three (measured: an unsigned Release refused under each), but
          # the host's file asks to weaken the source's verification, and an apt that reads the field would take what
          # the pin refuses -- fail-closed, as for the one-line option apt does read
          echo "::error::${where} lists ${uri} (${type}) ${item}: the host weakens the source's verification -- a" \
            "deb822 field apt 2.8.4 does not read (an unsigned Release is refused under it), refused all the same: an" \
            "apt that reads it would take what the pin refuses; nothing written" >&2
        else
          echo "::error::${where} lists ${uri} (${type}) ${item}: the host weakens the source's verification --" \
            "refused, nothing written" >&2
        fi
        return 1
      done
    fi
    if [[ "${spell}" == !* ]]; then
      echo "::notice::${where} lists ${uri} (${type}): another source to apt (its host, its port, or the spelling of its" \
        "path or its suite is not ${LLVM_URI}/ ${LLVM_SUITE}'s), verified by $(if [[ "${key}" == - ]]; then echo "the global keys"; else echo "its own keyring"; fi)," \
        "never the pin -- this script installs only a candidate ${LLVM_URI}/ holds" >&2
      continue
    fi
    if [[ "${spell}" == ^* ]]; then
      # a flat entry whose joined Release URL is the source's own: ONE source with this script's to apt (measured on
      # apt 2.8.4, QB-1283 round 66's probe, qb run 48348612925: two keyrings refused together) -- judged as the
      # source below and by llvm_host_keyrings, never copied or reused
      echo "::notice::${where} lists ${uri} (${type}): the source's own Release URL once joined" \
        "(${LLVM_URI}/dists/${LLVM_SUITE}/) -- one source with this script's to apt (measured on apt 2.8.4: two" \
        "keyrings of it refused together), judged as the source" >&2
    fi
    if [[ "${key}" == \?* ]]; then
      echo "::error::${where} lists ${uri} (${type}) signed-by ${key#\?}: this script reads one keyring path or an" \
        "inline key -- refused, nothing written" >&2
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
#    after it, the source is verified by the pin;
#  - a flat entry of the source (spelling `^`: its joined Release URL the source's own, one source to apt, measured on
#    apt 2.8.4): the same rules, but never reused -- the proof of a reuse (llvm_candidates_from) asks for the candidate
#    under `<suite>/main`, which it does not list --: signed-by a keyring of the pin alone, its keyring is kept as a
#    deb-src entry's is (LLVM_SRC_KEYRING), this script's entry signed-by it; an inline key there is refused by name.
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
    # what the entry lists: the URI as apt reads it and the suite (a flat entry, `^`, spells both its own way)
    case "${spell}" in
      =) uri="${LLVM_URI}/ ${LLVM_SUITE}" ;;
      ^*) uri="$(llvm_shown "${spell:1}")" ;;
      *) uri="$(llvm_shown "${spell:1}") ${LLVM_SUITE}" ;;
    esac
    if [[ "${key}" == - ]]; then
      label="$([[ "${spell}" == ^* ]] || echo " (llvm.sh's own line)")"
      echo "::warning::${where} lists ${uri} (${type}) with no signed-by${label}: the" \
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
      echo "::error::${where} lists ${uri} (${type}) signed-by ${label}, in which gpg reads" \
        "$(if [[ -n "${found}" ]]; then tr '\n' ' ' <<< "${found}"; else echo "no key "; fi)-- the pin is" \
        "${LLVM_APT_KEY_FINGERPRINT}, alone and valid: another key for the source, refused, nothing written" >&2
      return 1
    fi
    if [[ "${spell}" == ^* ]]; then
      # one source with this script's to apt (measured), and no reuse: the proof of one (llvm_candidates_from) asks for
      # the candidate under the source's URI and `<suite>/main`, which a flat entry does not list -- this script's
      # entry carries its keyring, apt comparing a source's keyrings by path
      echo "::notice::${where} lists ${uri} (${type}) signed-by ${label}, which holds the pinned key alone: a flat" \
        "entry of the source, never reused -- this script's entry is signed-by that keyring, apt comparing a" \
        "source's keyrings by path" >&2
      [[ -n "${LLVM_SRC_KEYRING}" ]] || LLVM_SRC_KEYRING="${key}"
    elif [[ "${type}" == deb ]]; then
      echo "::notice::${where} lists ${uri} signed-by ${label}, which holds the pinned key alone" \
        "(${LLVM_APT_KEY_FINGERPRINT}): that entry is the source -- reused, no entry of this script's written" >&2
      if [[ -z "${LLVM_REUSE_KEYRING}" ]]; then
        LLVM_REUSE_KEYRING="${key}"
        LLVM_REUSE_WHERE="${where}"
      fi
    else
      echo "::notice::${where} lists ${uri} deb-src only, signed-by ${label}, which holds the" \
        "pinned key alone: apt installs nothing from it" >&2
      [[ -n "${LLVM_SRC_KEYRING}" ]] || LLVM_SRC_KEYRING="${key}"
    fi
  done <<< "${LLVM_HOST_ENTRIES}"
  if [[ -n "${LLVM_REUSE_KEYRING}" ]]; then
    LLVM_SRC_KEYRING=""
  elif [[ -n "${LLVM_SRC_KEYRING}" && "${LLVM_SRC_KEYRING}" == "${LLVM_WORK}"/* ]]; then
    # an inline key: apt compares it as the key's text, never as a path this script could name -- refused by name
    echo "::error::the host lists ${LLVM_URI}/ ${LLVM_SUITE} deb-src only or flat, its key written in its Signed-By" \
      "field: this script's deb entry cannot name that keyring, and apt refuses two keyrings for one source -- list" \
      "the suite with deb and its keyring's path, refused, nothing written" >&2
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
    # a flat entry: the source to apt, but no index of its suite's packages comes through it
    [[ "${spell}" != ^* ]] || continue
    # the entry's URI as apt reads it, one word apt reads back as it (word_of): another spelling of the source is
    # fetched as the host fetches it
    uri="${LLVM_URI}/"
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
  # called plainly, never under `||`: that would turn `set -e` off inside it -- a return 1 ends the step all the same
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
  # the host's entries of the source flat alone: none to fetch the suite through, this script's entry carries their
  # keyring (llvm_host_keyrings)
  [[ -s "${LLVM_WORK}/host.list" ]] || return 0
  wheres="$(awk 'NF == 0 || $5 ~ /^\^/ { next } {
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
    if ! LC_ALL=C awk -v key="${LLVM_SRCKEY}" -v suite="${suite}/main" "${LLVM_AWK_BOOL}"'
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
    LLVM_REUSED="${LLVM_REUSE_WHERE}" # proven: an earlier list of this script's of the source is dropped (llvm_cleanup)
    return 0
  fi
  keyring="${LLVM_APT_KEYRING}"
  if [[ -n "${LLVM_SRC_KEYRING}" ]]; then
    keyring="${LLVM_SRC_KEYRING}" # the keyring of the pin of the host's deb-src or flat entry: one keyring per source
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
    LLVM_FETCH_KEYS="${keyring}, the keyring of the host's deb-src or flat entry of the source"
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
