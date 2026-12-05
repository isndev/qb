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
# 2026-12-04 a job of qb's cmake run died that way on Ubuntu 26.04 -- the HEAD unanswered for 15 s, where the same check
# on the same release had answered in 38 ms on 2026-11-13: a host that did not answer, read as a release refused.
# Here the archive key is fetched and accepted only under the fingerprint below; the source is written with
# `signed-by` (the key trusted for this source alone -- llvm.sh put it in trusted.gpg.d, for every source); the index
# is fetched by apt, with its own retries, for that source alone. Each fetch is made three times at most, 10 s then
# 20 s apart, and the third failure names the host and the URL. The packages are llvm.sh's (clang, lldb, lld and clangd
# of LLVM_VERSION) and clang-format when asked. The suite is apt.llvm.org's for the release's codename and a released
# branch, llvm-toolchain-<codename>-<version>: the snapshot's (no version in its name) is not one this script adds.
LLVM_APT_HOST="apt.llvm.org"
LLVM_APT_KEY_FINGERPRINT="6084F3CF814B57C1CF12EFD515CF4D18AF4F7421" # Sylvestre Ledru - Debian LLVM packages
LLVM_APT_KEYRING="/etc/apt/keyrings/apt.llvm.org.gpg"
LLVM_APT_LIST="/etc/apt/sources.list.d/apt.llvm.org.list"

# <what> <url> <command...>: the command three times at most, 10 s then 20 s apart; past the third, an error that
# names the host and the URL it did not answer
fetch_retry() {
  local what="$1" url="$2" attempt
  shift 2
  for attempt in 1 2 3; do
    if "$@"; then
      return 0
    fi
    if ((attempt < 3)); then
      echo "::warning::${what}: ${url} did not answer (attempt ${attempt}/3); again in $((attempt * 10)) s" >&2
      sleep $((attempt * 10))
    fi
  done
  echo "::error::${what}: ${LLVM_APT_HOST} did not answer ${url} in 3 attempts (unreachable or failing)" >&2
  return 1
}

llvm_fetch_key() { # $1: where the armored key goes
  timeout 60 wget --quiet --tries=2 --timeout=20 --waitretry=2 --retry-connrefused -O "$1" \
    "https://${LLVM_APT_HOST}/llvm-snapshot.gpg.key"
}

llvm_fetch_index() { # $1: the suite -- apt.llvm.org's source alone updated, then asked whether clang came from it
  local policy
  "${SUDO[@]}" timeout 120 apt-get "${APT_LOCK_OPTS[@]}" -o Acquire::https::Timeout=30 update \
    -o Dir::Etc::sourcelist="${LLVM_APT_LIST}" -o Dir::Etc::sourceparts=- -o APT::Get::List-Cleanup=0 || return 1
  policy="$(apt-cache policy "clang-${LLVM_VERSION}")" || return 1
  [[ "${policy}" == *" $1/main "* ]]
}

install_llvm_repo() {
  local codename suite work fingerprint
  codename="$( (. /etc/os-release && echo "${UBUNTU_CODENAME:-${VERSION_CODENAME:-}}") 2>/dev/null || true)"
  [[ -n "${codename}" ]] || codename="$(lsb_release -cs 2>/dev/null || true)"
  if [[ -z "${codename}" ]]; then
    echo "::error::no release codename (/etc/os-release, lsb_release -cs): apt.llvm.org names its suites by it" >&2
    return 1
  fi
  suite="llvm-toolchain-${codename}-${LLVM_VERSION}"
  work="$(mktemp -d)"
  if ! fetch_retry "the ${LLVM_APT_HOST} key" "https://${LLVM_APT_HOST}/llvm-snapshot.gpg.key" \
    llvm_fetch_key "${work}/key.asc"; then
    rm -rf "${work}"
    return 1
  fi
  # the primary key's fingerprint: the first fpr record (awk reads to the end -- no early exit under pipefail)
  fingerprint="$(GNUPGHOME="${work}" gpg --batch --with-colons --show-keys "${work}/key.asc" 2>/dev/null |
    awk -F: '$1 == "fpr" && !seen { print $10; seen = 1 }' || true)"
  if [[ "${fingerprint}" != "${LLVM_APT_KEY_FINGERPRINT}" ]]; then
    echo "::error::https://${LLVM_APT_HOST}/llvm-snapshot.gpg.key is ${fingerprint:-no key gpg reads}," \
      "not ${LLVM_APT_KEY_FINGERPRINT}: refused" >&2
    rm -rf "${work}"
    return 1
  fi
  GNUPGHOME="${work}" gpg --batch --yes --dearmor -o "${work}/key.gpg" "${work}/key.asc"
  "${SUDO[@]}" install -d -m 0755 "$(dirname "${LLVM_APT_KEYRING}")"
  "${SUDO[@]}" install -m 0644 "${work}/key.gpg" "${LLVM_APT_KEYRING}"
  rm -rf "${work}"
  echo "deb [signed-by=${LLVM_APT_KEYRING}] https://${LLVM_APT_HOST}/${codename}/ ${suite} main" |
    "${SUDO[@]}" tee "${LLVM_APT_LIST}" > /dev/null
  fetch_retry "the ${LLVM_APT_HOST} index of ${suite}" "https://${LLVM_APT_HOST}/${codename}/dists/${suite}/" \
    llvm_fetch_index "${suite}"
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
  install_llvm_repo
  # what llvm.sh installed whatever was asked (the lanes ran with it), and clang-format when asked
  llvm_packages=("clang-${LLVM_VERSION}" "lldb-${LLVM_VERSION}" "lld-${LLVM_VERSION}" "clangd-${LLVM_VERSION}")
  [[ "${install_llvm_format}" == true ]] && llvm_packages+=("clang-format-${LLVM_VERSION}")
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
