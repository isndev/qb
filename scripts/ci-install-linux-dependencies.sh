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
# other sources apt reads are searched for apt.llvm.org and each named: the same source there without this keyring
# (llvm.sh's own line, add-apt-repository's archive_uri-https_apt_llvm_org_<codename>_-<codename>.list) is a warning --
# it trusts its key for every source; apt 3.0 reads it beside this script's entry, apt 2.x refuses the two ("Conflicting
# values set for option Signed-By"), every source list unread, and apt-cache's error then ends the script, its line
# carried, never taken for an outage. The index of the source alone is fetched by apt, with its own retries. A fetch
# nothing answered (apt's `Err:` and `W: Failed to fetch` for it, exit 0) is made three times at most, 10 s then 20 s
# apart, the third failure naming the host and the URL, and so is one the host failed with a 5xx (`E: Failed to fetch
# ... 503`), named by its status; a fetch the host refused -- any other `E:` line of apt-get update naming it: a suite
# it does not publish, 404, reads "does not have a Release file" -- is not made again, and the error carries apt's
# line; nor is an index that arrived and names no clang of the version (apt is read in the C locale: its words are
# matched, as apt 3.0 printed them against a local host). Then each package's candidate must be the suite's --
# apt-cache policy lists the candidate version with the sources that hold it, and one must be the suite -- so a higher
# version of the same package elsewhere (the distribution's archive) is refused by name, never installed in its place.
# On any failure after the source was written, it is removed again: apt reads its sources as before. The packages are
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

# <what> <url> <command...>: the command three times at most, 10 s then 20 s apart, while it ends unanswered or failed
# (exit 1; LLVM_FETCH_STATUS empty for a fetch nothing answered, else the status the host failed it with); a refusal
# (exit 2, the command said it) is not made again. Past the third, an error naming the host and the URL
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
      echo "::warning::${what}: ${url} ${LLVM_FETCH_STATUS:+answered }${LLVM_FETCH_STATUS:-did not answer}" \
        "(attempt ${attempt}/3); again in $((attempt * 10)) s" >&2
      sleep $((attempt * 10))
    fi
  done
  if [[ -n "${LLVM_FETCH_STATUS}" ]]; then
    echo "::error::${what}: ${LLVM_APT_HOST} answered ${url} with ${LLVM_FETCH_STATUS} 3 times (failing)" >&2
  else
    echo "::error::${what}: ${LLVM_APT_HOST} did not answer ${url} in 3 attempts (unreachable)" >&2
  fi
  return 1
}

# $1: the suite. apt-get update of apt.llvm.org's source alone, its output shown. 0: the index arrived (apt-cache
# policy names the suite). 1, asked again: a fetch the host failed with a 5xx (LLVM_FETCH_STATUS holds it), one nothing
# answered, one not done in time (a timeout, apt's lock). 2, not asked again, the error said: any other `E:` line of
# apt-get update naming the host (a refusal: the error carries it); apt-cache cannot read the sources (the same); or
# the fetch was answered -- no `Err:` or `Failed to fetch` naming the host -- and the index names no clang of the version
llvm_fetch_index() {
  local out rc=0 host_re failed refused policy
  host_re="${LLVM_APT_HOST//./[.]}" # a dot as itself: [.] -- under bash 5.2, "${x//./\\.}" gives the dot back bare
  LLVM_FETCH_STATUS=""
  out="$("${SUDO[@]}" env LC_ALL=C timeout 120 apt-get "${APT_LOCK_OPTS[@]}" -o Acquire::https::Timeout=30 update \
    -o Dir::Etc::sourcelist="${LLVM_APT_LIST}" -o Dir::Etc::sourceparts=- -o APT::Get::List-Cleanup=0 2>&1)" || rc=$?
  printf '%s\n' "${out}"
  failed="$(grep -m1 -E "^[EW]: Failed to fetch [^ ]*${host_re}[^ ]*  5[0-9][0-9]  " <<< "${out}" || true)"
  if [[ -n "${failed}" ]]; then
    LLVM_FETCH_STATUS="$(sed -E 's/^.*  (5[0-9][0-9])  ([^[]*[^[ ]).*$/\1 \2/' <<< "${failed}")"
    return 1
  fi
  refused="$(grep -m1 -E "^E: .*${host_re}" <<< "${out}" || true)"
  if [[ -n "${refused}" ]]; then
    echo "::error::the ${LLVM_APT_HOST} index of $1: the host refused it, not asked again -- ${refused}" >&2
    return 2
  fi
  ((rc == 0)) || return 1
  if ! policy="$(LC_ALL=C apt-cache policy "clang-${LLVM_VERSION}" 2>&1)"; then
    echo "::error::apt-cache policy cannot read the sources -- $(grep -m1 -E '^E: ' <<< "${policy}" || true)" >&2
    return 2
  fi
  if [[ "${policy}" == *" $1/main "* ]]; then
    return 0
  fi
  if grep -qE "^(Err:.*|W: Failed to fetch .*)${host_re}" <<< "${out}"; then
    return 1
  fi
  echo "::error::the ${LLVM_APT_HOST} index of $1 arrived and names no clang-${LLVM_VERSION}: not asked again" >&2
  return 2
}

# $1: the URI (no trailing slash), $2: the suite. Every entry naming apt.llvm.org in the sources apt reads but this
# script's list is named (a ::notice::), and one of this source -- the same URI and suite -- without this keyring as its
# signed-by is a ::warning:: that says what it does: it trusts its key for every source, and apt 2.x refuses it beside
# this script's entry (apt 3.0 reads both). Nothing is written or removed here
llvm_other_sources() {
  local f hits lines uri_re suite_re keyring_re same
  uri_re="${1//./[.]}" # as llvm_fetch_index's host_re
  suite_re="${2//./[.]}"
  keyring_re="${LLVM_APT_KEYRING//./[.]}"
  for f in "${LLVM_APT_ETC}/sources.list" "${LLVM_APT_ETC}"/sources.list.d/*.list \
    "${LLVM_APT_ETC}"/sources.list.d/*.sources; do
    [[ -f "${f}" && "${f}" != "${LLVM_APT_LIST}" ]] || continue
    hits="$(grep -n -E "^[^#]*://${LLVM_APT_HOST//./[.]}" "${f}" || true)"
    [[ -n "${hits}" ]] || continue
    echo "::notice::${f} names ${LLVM_APT_HOST} too: $(tr '\n' ' ' <<< "${hits}")" >&2
    same=0
    if [[ "${f}" == *.sources ]]; then
      if grep -qE "^URIs:.*${uri_re}/?([[:space:]]|$)" "${f}" &&
        grep -qE "^Suites:(.*[[:space:]])?${suite_re}([[:space:]]|$)" "${f}" &&
        ! grep -qE "^Signed-By:[[:space:]]*${keyring_re}[[:space:]]*$" "${f}"; then
        same=1
      fi
    else
      lines="$(grep -E "^[[:space:]]*deb(-src)?[[:space:]]+(\[[^]]*\][[:space:]]+)?${uri_re}/?[[:space:]]+${suite_re}([[:space:]]|$)" \
        "${f}" || true)"
      if [[ -n "${lines}" ]] && grep -vE "signed-by=${keyring_re}([] ]|$)" <<< "${lines}" > /dev/null; then
        same=1
      fi
    fi
    if ((same)); then
      echo "::warning::${f} already lists ${1}/ ${2} without signed-by=${LLVM_APT_KEYRING} (llvm.sh's own line): it" \
        "trusts its key for every source, and apt 2.x refuses it beside this script's entry -- remove it" >&2
    fi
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

# the packages, after the source of their suite is added and its index fetched
install_llvm_repo() {
  local codename suite uri work records pubs fingerprint
  codename="$( (. /etc/os-release && echo "${UBUNTU_CODENAME:-${VERSION_CODENAME:-}}") 2>/dev/null || true)"
  [[ -n "${codename}" ]] || codename="$(lsb_release -cs 2>/dev/null || true)"
  if [[ -z "${codename}" ]]; then
    echo "::error::no release codename (/etc/os-release, lsb_release -cs): apt.llvm.org names its suites by it" >&2
    return 1
  fi
  suite="llvm-toolchain-${codename}-${LLVM_VERSION}"
  uri="https://${LLVM_APT_HOST}/${codename}"
  work="$(mktemp -d)"
  records="$(GNUPGHOME="${work}" gpg --batch --with-colons --show-keys "${LLVM_APT_KEY_FILE}" 2>/dev/null || true)"
  pubs="$(grep -c '^pub:' <<< "${records}" || true)"
  fingerprint="$(awk -F: '$1 == "fpr" { print $10; exit }' <<< "${records}")"
  if [[ "${pubs}" != 1 || "${fingerprint}" != "${LLVM_APT_KEY_FINGERPRINT}" ]]; then
    echo "::error::${LLVM_APT_KEY_FILE}: ${pubs} primary key(s), the first ${fingerprint:-none gpg reads} -- one is" \
      "accepted, ${LLVM_APT_KEY_FINGERPRINT}: refused" >&2
    rm -rf "${work}"
    return 1
  fi
  llvm_other_sources "${uri}" "${suite}"
  GNUPGHOME="${work}" gpg --batch --yes --dearmor -o "${work}/key.gpg" "${LLVM_APT_KEY_FILE}"
  "${SUDO[@]}" install -d -m 0755 "$(dirname "${LLVM_APT_KEYRING}")"
  "${SUDO[@]}" install -m 0644 "${work}/key.gpg" "${LLVM_APT_KEYRING}"
  rm -rf "${work}"
  echo "deb [signed-by=${LLVM_APT_KEYRING}] ${uri}/ ${suite} main" | "${SUDO[@]}" tee "${LLVM_APT_LIST}" > /dev/null
  if ! fetch_retry "the ${LLVM_APT_HOST} index of ${suite}" "${uri}/dists/${suite}/" llvm_fetch_index "${suite}" ||
    ! llvm_candidates_from "${suite}" "$@"; then
    "${SUDO[@]}" rm -f "${LLVM_APT_LIST}"
    echo "::error::${LLVM_APT_LIST} removed again: apt reads its sources as before this script" >&2
    return 1
  fi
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
