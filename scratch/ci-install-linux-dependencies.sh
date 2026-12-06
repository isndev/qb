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

apt_retry() {
  local attempt limit=300
  [ "${1:-}" = install ] && limit=420
  for attempt in 1 2 3; do
    if "${SUDO[@]}" timeout "$limit" apt-get "${APT_LOCK_OPTS[@]}" "$@"; then
      return 0
    fi
    echo "::warning::apt-get $1 failed or timed out (attempt ${attempt}/3); retrying" >&2
    sleep $((attempt * 15))
  done
  echo "::error::apt-get $1 failed three times" >&2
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
# and it is dearmored into the keyring only when gpg reads exactly ONE primary key in it, of the fingerprint below --
# the one apt.llvm.org publishes; a second key in the file would be trusted beside it. The source is written with
# `signed-by` (the key trusted for this source alone; llvm.sh put it in trusted.gpg.d, for every source), once the
# other sources apt reads are searched for apt.llvm.org and each named (llvm_other_sources says how each entry of the
# same source is read). An entry of it signed-by a keyring of the pinned key alone is REUSED -- the organisation's io
# runners ship one, /etc/apt/sources.list.d/llvm-22.list, and apt refuses a second entry under another keyring
# ("Conflicting values set for option Signed-By"): every root lane that installed clang there failed on it with round
# 58's script --: no entry of this script's, the host's file never touched. One signed-by any other key is refused.
# One with no signed-by (llvm.sh's own line, add-apt-repository's archive_uri-https_apt_llvm_org_<codename>_-<codename>
# .list: the host's global keys verify it) is a warning: apt 3.0 reads it beside this script's entry, apt 2.x refuses
# the pair, and apt-cache's error then ends the script, its line carried, never taken for an outage. Another suite of
# apt.llvm.org is no conflict (apt's key for a source is its URI and suite). The index of the source alone is fetched
# by apt, with its own retries, and what apt-get update printed decides (apt is read in the C locale). A REFUSAL is
# told at once with apt's line, never asked again: the suite not published ("does not have a Release file"), a 4xx
# other than 408 and 429 on dists/<suite>/InRelease or Release. So is a KEY error -- gpgv's NO_PUBKEY or EXPKEYSIG, or
# "is not signed" for an InRelease the host answered with no fetch failed (apt 3.0's sqv: "Missing key ...") -- whose
# error names llvm-snapshot.gpg.key and the pin below, which move together. Every other `E:` or `W:` line naming the
# host is asked again, apt's line its status: an index whose size or hash is not the one the InRelease gives ("Mirror
# sync in progress?" -- a suite being published again), a Release "not valid yet", a 5xx -- `E: Failed to fetch ...
# 503` when the host sent no body, `W: Failed to fetch ...` and exit 0 when it sent one and apt retried it itself (the
# 408 and 429 the same) --, a fetch nothing answered (`Err:` and `W: Failed to fetch`, exit 0); and so is a failure
# that names no host -- apt's lists lock, which apt-get update does not wait for whatever DPkg::Lock::Timeout says (apt
# 3.0, measured), or `timeout`'s 124 --, its status apt's last `E:` line or "timed out after 120 s". Asked again means
# three fetches at most, 10 s then 20 s apart, the third failure naming the host, the URL and the last status. An index
# that arrived and names no clang of the version is told at once. Then each package's candidate must be the suite's --
# apt-cache policy lists the candidate version with the sources that hold it, and one must be the suite -- so a higher
# version of the same package elsewhere (the distribution's archive) is refused by name, never installed in its place.
# On any failure after the source was written, it is removed again: apt reads its sources as before (a host's entry
# that was reused is left as it was, this script having written nothing). The packages are
# llvm.sh's (clang, lldb, lld and clangd of LLVM_VERSION) and clang-format when asked; the suite is apt.llvm.org's for
# the release's codename and a released branch, llvm-toolchain-<codename>-<version> (the snapshot's, no version in its
# name, is not one this script adds). QB_CI_APT_ETC (/etc/apt by default) is scripts/test-ci-linux-dependencies.py's
# alone: it runs this script against a directory of its own, apt, sudo and the network stubbed; no lane sets it.
LLVM_APT_HOST="apt.llvm.org"
LLVM_APT_KEY_FILE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/llvm-snapshot.gpg.key"
LLVM_APT_KEY_FINGERPRINT="6084F3CF814B57C1CF12EFD515CF4D18AF4F7421" # Sylvestre Ledru - Debian LLVM packages
LLVM_APT_ETC="${QB_CI_APT_ETC:-/etc/apt}"
LLVM_APT_KEYRING="${LLVM_APT_ETC}/keyrings/apt.llvm.org.gpg"
LLVM_APT_LIST="${LLVM_APT_ETC}/sources.list.d/apt.llvm.org.list"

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

# $1: the suite, $2: the list that holds the source alone (this script's, or its copy of the host's entry). apt-get
# update of that list, its output shown. 0: the index arrived (apt-cache
# policy names the suite). 2, not asked again, the error said: a refusal (the suite not published -- "does not have a
# Release file" --, a 4xx but 408 and 429 on dists/<suite>/(In)Release), a key error (NO_PUBKEY, EXPKEYSIG, "is not
# signed" for an InRelease the host answered and no fetch failed), apt-cache unable to read the sources, an index that
# arrived and names no clang of the version. 1, asked again, LLVM_FETCH_STATUS apt's line: any other `E:` line naming
# the host, then a failure that names none (apt's lock: its last `E:` line; `timeout`: "timed out after 120 s"), then
# -- the index not there -- a `W:` line naming the host (a fetch nothing answered; a 5xx, 408 or 429 apt retried itself)
llvm_fetch_index() {
  local out rc=0 host_re suite_re line code policy
  host_re="${LLVM_APT_HOST//./[.]}" # a dot as itself: [.] -- under bash 5.2, "${x//./\\.}" gives the dot back bare
  suite_re="${1//./[.]}"
  LLVM_FETCH_STATUS=""
  out="$("${SUDO[@]}" env LC_ALL=C timeout 120 apt-get "${APT_LOCK_OPTS[@]}" -o Acquire::https::Timeout=30 update \
    -o Dir::Etc::sourcelist="$2" -o Dir::Etc::sourceparts=- -o APT::Get::List-Cleanup=0 2>&1)" || rc=$?
  printf '%s\n' "${out}"
  line="$(grep -m1 -E "^E: The repository '[^']*${host_re}[^']*' does not have a Release file" <<< "${out}" || true)"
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
  line="$(grep -m1 -E "^W: .*${host_re}.*(NO_PUBKEY|EXPKEYSIG)" <<< "${out}" || true)"
  if [[ -z "${line}" ]] && grep -qE "^(Get|Hit):[0-9]+ [^ ]*${host_re}[^ ]* ${suite_re} InRelease" <<< "${out}" &&
    ! grep -qE "^[EW]: Failed to fetch [^ ]*${host_re}" <<< "${out}"; then
    line="$(grep -m1 -E "^E: The repository '[^']*${host_re}[^']*' is not signed" <<< "${out}" || true)"
  fi
  if [[ -n "${line}" ]]; then
    echo "::error::the ${LLVM_APT_HOST} index of $1: its signature does not verify with ${LLVM_APT_KEY_FILE##*/}" \
      "(${LLVM_APT_KEY_FINGERPRINT}), not asked again -- ${line} -- a new archive key moves that file and" \
      "LLVM_APT_KEY_FINGERPRINT together, in one commit" >&2
    return 2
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
  if ! policy="$(LC_ALL=C apt-cache policy "clang-${LLVM_VERSION}" 2>&1)"; then
    echo "::error::apt-cache policy cannot read the sources -- $(grep -m1 -E '^E: ' <<< "${policy}" || true)" >&2
    return 2
  fi
  if [[ "${policy}" == *" $1/main "* ]]; then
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

# $1: the URI (no trailing slash), $2: the suite, $3: a scratch directory. Every entry naming apt.llvm.org in the
# sources apt reads but this script's list is named (a ::notice::), and each entry of THIS source -- the same URI and
# suite: apt's key for a source, so another suite of the host is no conflict -- is read for what it is:
#  - signed-by a keyring that holds the pinned key and no other primary key (gpg's reading, as for the vendored key):
#    that entry is the source, REUSED (LLVM_REUSE_KEYRING, LLVM_REUSE_WHERE): this script writes no entry and no
#    keyring of its own, it fetches the index through a copy of that entry, and it never touches the host's file --
#    the organisation's io runners list llvm-toolchain-noble-22 so, and apt (2.7 and 3.0 alike) refuses a second entry
#    of the source under another keyring ("Conflicting values set for option Signed-By");
#  - signed-by a keyring of any other key, or of none gpg reads: refused (exit 1), naming the file, the keyring and
#    the fingerprints found against the pin -- a second key for the source, nothing written;
#  - with no signed-by (llvm.sh's own line): a ::warning:: -- the host's global keys verify it, any of them; apt 3.0
#    reads it beside this script's entry (measured), apt 2.x refuses the pair (its source; not run here) and its error
#    then ends the script, carried.
# A one-line file is read entry by entry, a deb822 file (*.sources) stanza by stanza -- its field names in any case, a
# stanza `Enabled: no` skipped, a Signed-By that holds the key itself (a field of several lines) written to $3 and read
# like a keyring. Nothing of the host's is written or removed here
LLVM_REUSE_KEYRING=""
LLVM_REUSE_WHERE=""
llvm_other_sources() {
  local f hits entries where key label found
  LLVM_REUSE_KEYRING=""
  LLVM_REUSE_WHERE=""
  for f in "${LLVM_APT_ETC}/sources.list" "${LLVM_APT_ETC}"/sources.list.d/*.list \
    "${LLVM_APT_ETC}"/sources.list.d/*.sources; do
    [[ -f "${f}" && "${f}" != "${LLVM_APT_LIST}" ]] || continue
    hits="$(grep -n -E "^[^#]*://${LLVM_APT_HOST//./[.]}" "${f}" || true)"
    [[ -n "${hits}" ]] || continue
    echo "::notice::${f} names ${LLVM_APT_HOST} too: $(tr '\n' ' ' <<< "${hits}")" >&2
    # one line per entry of this source: "<line> <its signed-by, or - for none>"; a key written in a deb822 field is
    # put in a file of $3 and given as "inline:<that file>"
    if [[ "${f}" == *.sources ]]; then
      entries="$(awk -v uri="$1" -v suite="$2" -v dir="$3" -v name="${f##*/}" '
        function done_() {
          if (at && on && u && s) {
            if (inl != "") { kf = dir "/inline-" name "-" at ".asc"; printf "%s", inl > kf; close(kf); key = "inline:" kf }
            print at, (key == "" ? "-" : key)
          }
          at = 0; on = 1; u = 0; s = 0; key = ""; field = ""; inl = ""
        }
        BEGIN { on = 1 }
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
            if (field == "uris" && v == uri) u = 1
            if (field == "suites" && v == suite) s = 1
          }
          gsub(/^[ \t]+|[ \t]+$/, "", value)
          if (field == "enabled" && tolower(value) == "no") on = 0
          if (field == "signed-by") key = value
        }
        END { done_() }' "${f}")"
    else
      entries="$(awk -v uri="$1" -v suite="$2" '
        /^[ \t]*#/ { next }
        $1 == "deb" || $1 == "deb-src" {
          i = 2; key = "-"
          if ($2 ~ /^\[/) {
            opts = ""
            for (; i <= NF; i++) { opts = opts " " $i; if ($i ~ /\]$/) { i++; break } }
            if (match(opts, /signed-by=[^] ]*/)) key = substr(opts, RSTART + 10, RLENGTH - 10)
          }
          v = $i; sub(/\/$/, "", v)
          if (v == uri && $(i + 1) == suite) print NR, key
        }' "${f}")"
    fi
    while read -r where key; do
      [[ -n "${where}" ]] || continue
      if [[ "${key}" == - ]]; then
        echo "::warning::${f}:${where} lists ${1}/ ${2} with no signed-by (llvm.sh's own line): the host's global keys" \
          "verify it, any of them; apt 3.0 reads it beside this script's entry, apt 2.x refuses the pair -- remove it" >&2
        continue
      fi
      label="${key}"
      if [[ "${key}" == inline:* ]]; then
        key="${key#inline:}"
        label="a key written in its Signed-By field"
      fi
      found="$(llvm_primaries "${key}")"
      if [[ "${found}" != "${LLVM_APT_KEY_FINGERPRINT}" ]]; then
        echo "::error::${f}:${where} lists ${1}/ ${2} signed-by ${label}, in which gpg reads" \
          "$(if [[ -n "${found}" ]]; then tr '\n' ' ' <<< "${found}"; else echo "no key "; fi)-- the pin is" \
          "${LLVM_APT_KEY_FINGERPRINT}, alone: a second key for the source, refused, nothing written" >&2
        return 1
      fi
      echo "::notice::${f}:${where} lists ${1}/ ${2} signed-by ${label}, which holds the pinned key alone" \
        "(${LLVM_APT_KEY_FINGERPRINT}): that entry is the source -- reused, no entry of this script's written" >&2
      if [[ -z "${LLVM_REUSE_KEYRING}" ]]; then
        LLVM_REUSE_KEYRING="${key}"
        LLVM_REUSE_WHERE="${f}:${where}"
      fi
    done <<< "${entries}"
  done
}

# $1: the suite, then the packages. Each one's candidate must be the suite's: apt-cache policy lists the candidate
# version with the sources that hold it, and one of them must name the suite; the first that does not is named
llvm_candidates_from() {
  local suite="$1" pkg policy
  shift
  for pkg in "$@"; do
    policy="$(LC_ALL=C apt-cache policy "${pkg}" 2>&1)" || {
      echo "::error::apt-cache policy ${pkg}: $(tr '\n' ' ' <<< "${policy}")" >&2
      return 1
    }
    if ! awk -v suite=" ${suite}/main " '
        $1 == "Candidate:" { cand = $2 }
        /^ (\*\*\*|   ) [^ ]+ -?[0-9]+/ { ver = ($1 == "***") ? $2 : $1 }
        /^        +-?[0-9]+ / && cand != "" && ver == cand && index($0, suite) { found = 1 }
        END { exit found ? 0 : 1 }' <<< "${policy}"; then
      echo "::error::${pkg}: its candidate is not ${suite}'s -- $(tr -s ' \n' '  ' <<< "${policy}")" >&2
      return 1
    fi
  done
}

# $1: a key file, armored or binary (a keyring). The fingerprint of each primary key gpg reads in it, one a line, in
# order -- the fpr record that follows a pub record (a subkey's follows its sub record, and is not one); nothing for a
# file gpg cannot read. The one reading of the vendored key and of a keyring the host's sources name
llvm_primaries() {
  local home
  home="$(mktemp -d)"
  GNUPGHOME="${home}" gpg --batch --with-colons --show-keys "$1" 2>/dev/null |
    awk -F: '$1 == "pub" { p = 1 } $1 == "fpr" && p { print $10; p = 0 }' || true
  rm -rf "${home}"
}

# the packages, after the source of their suite is added -- or the host's own entry of it reused -- and its index
# fetched
install_llvm_repo() {
  local codename suite uri work primaries pubs fingerprint list
  codename="$( (. /etc/os-release && echo "${UBUNTU_CODENAME:-${VERSION_CODENAME:-}}") 2>/dev/null || true)"
  [[ -n "${codename}" ]] || codename="$(lsb_release -cs 2>/dev/null || true)"
  if [[ -z "${codename}" ]]; then
    echo "::error::no release codename (/etc/os-release, lsb_release -cs): apt.llvm.org names its suites by it" >&2
    return 1
  fi
  suite="llvm-toolchain-${codename}-${LLVM_VERSION}"
  uri="https://${LLVM_APT_HOST}/${codename}"
  work="$(mktemp -d)"
  primaries="$(llvm_primaries "${LLVM_APT_KEY_FILE}")"
  pubs="$(grep -c . <<< "${primaries}" || true)"
  fingerprint="$(head -n 1 <<< "${primaries}")"
  if [[ "${pubs}" != 1 || "${fingerprint}" != "${LLVM_APT_KEY_FINGERPRINT}" ]]; then
    echo "::error::${LLVM_APT_KEY_FILE}: ${pubs} primary key(s), the first ${fingerprint:-none gpg reads} -- one is" \
      "accepted, ${LLVM_APT_KEY_FINGERPRINT}: refused" >&2
    rm -rf "${work}"
    return 1
  fi
  if ! llvm_other_sources "${uri}" "${suite}" "${work}"; then
    rm -rf "${work}"
    return 1
  fi
  if [[ -n "${LLVM_REUSE_KEYRING}" ]]; then
    # the host's entry, through a list of this step's own outside the host's sources -- the same URI, suite and
    # keyring, so the same index -- and nothing written into them
    list="${work}/reused.list"
    echo "deb [signed-by=${LLVM_REUSE_KEYRING}] ${uri}/ ${suite} main" > "${list}"
  else
    GNUPGHOME="${work}" gpg --batch --yes --dearmor -o "${work}/key.gpg" "${LLVM_APT_KEY_FILE}"
    "${SUDO[@]}" install -d -m 0755 "$(dirname "${LLVM_APT_KEYRING}")"
    "${SUDO[@]}" install -m 0644 "${work}/key.gpg" "${LLVM_APT_KEYRING}"
    list="${LLVM_APT_LIST}"
    echo "deb [signed-by=${LLVM_APT_KEYRING}] ${uri}/ ${suite} main" | "${SUDO[@]}" tee "${list}" > /dev/null
  fi
  if ! fetch_retry "the ${LLVM_APT_HOST} index of ${suite}" "${uri}/dists/${suite}/" llvm_fetch_index "${suite}" "${list}" ||
    ! llvm_candidates_from "${suite}" "$@"; then
    if [[ -n "${LLVM_REUSE_KEYRING}" ]]; then
      echo "::error::${LLVM_REUSE_WHERE}, the host's entry that was used, left as it was: this script wrote nothing" >&2
    else
      "${SUDO[@]}" rm -f "${LLVM_APT_LIST}"
      echo "::error::${LLVM_APT_LIST} removed again: apt reads its sources as before this script" >&2
    fi
    rm -rf "${work}"
    return 1
  fi
  rm -rf "${work}"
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
