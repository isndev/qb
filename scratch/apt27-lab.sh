#!/usr/bin/env bash
# QB-1283 round 59, a scratch lab (not for merge): what apt 2.7 -- the hosted ubuntu-24.04, the io runners' release --
# does beside the installer's own entry. Round 59 measured apt 3.0 only (exc-r59io-1.log); its decision (2) rests on
# apt 2.x's behaviour as reviews 57/58 read its source. Every case prints the sources, apt's own rc and lines, and the
# installer's rc and annotations (indented, so the runner does not turn them into annotations of this job).
set -u
cd "$(dirname "$0")/.."
SL=/etc/apt/sources.list.d
URI=https://apt.llvm.org/noble/
apt-get --version | head -n 1
. /etc/os-release
echo "os: ${PRETTY_NAME}"
gpg --batch --dearmor < scripts/llvm-snapshot.gpg.key > /tmp/pin.gpg
echo "pin: $(gpg --batch --show-keys --with-colons /tmp/pin.gpg | awk -F: '/^fpr/ {print $10; exit}')"
GNUPGHOME="$(mktemp -d)"
export GNUPGHOME
gpg --batch --passphrase '' --quick-gen-key 'scratch <scratch@example.invalid>' ed25519 sign never > /dev/null 2>&1
gpg --batch --export > /tmp/other.gpg
echo "other: $(gpg --batch --show-keys --with-colons /tmp/other.gpg | awk -F: '/^fpr/ {print $10; exit}')"
sudo install -d -m 0755 /etc/apt/keyrings

clean() {
  sudo rm -f "$SL"/llvm-*.list "$SL"/apt.llvm.org.list /etc/apt/trusted.gpg.d/llvm-snapshot.gpg \
    /usr/share/keyrings/llvm.gpg /etc/apt/keyrings/apt.llvm.org.gpg /etc/apt/keyrings/pin-copy.gpg \
    /etc/apt/keyrings/other.gpg
  sudo rm -rf /var/lib/apt/lists/apt.llvm.org_*
}
show() {
  local f
  for f in "$SL"/llvm-*.list "$SL"/apt.llvm.org.list; do
    [ -f "$f" ] && echo "  $f: $(cat "$f")"
  done
  return 0
}
raw() {
  echo "-- raw: apt-get update"
  sudo env LC_ALL=C apt-get update > /tmp/u.log 2>&1
  echo "   update rc=$?"
  grep -E '^(E|W|Err):|apt\.llvm\.org|NO_PUBKEY|EXPKEYSIG|Conflicting' /tmp/u.log | sed 's/^/   /'
  echo "-- raw: apt-cache policy clang-22"
  env LC_ALL=C apt-cache policy clang-22 > /tmp/p.log 2>&1
  echo "   policy rc=$?"
  sed 's/^/   /' /tmp/p.log | head -n 20
}
installer() {
  echo "-- the installer: LLVM_VERSION=22 --llvm-clang"
  LLVM_VERSION=22 ./scripts/ci-install-linux-dependencies.sh --llvm-clang > /tmp/i.log 2>&1
  echo "   installer rc=$?"
  grep -E '::(error|warning|notice)::|^(E|W):|Conflicting|NO_PUBKEY' /tmp/i.log | sed 's/^/   /'
  echo "   sources after:"
  show
}

echo
echo "=== CASE A: the host lists the suite WITHOUT signed-by, the pin among the global keys (decision 2)"
clean
sudo install -m 0644 /tmp/pin.gpg /etc/apt/trusted.gpg.d/llvm-snapshot.gpg
echo "deb ${URI} llvm-toolchain-noble-22 main" | sudo tee "$SL/llvm-22.list" > /dev/null
show
raw
echo "-- beside it, a second entry of the suite signed-by a file of the pin"
sudo install -m 0644 /tmp/pin.gpg /etc/apt/keyrings/pin-copy.gpg
echo "deb [signed-by=/etc/apt/keyrings/pin-copy.gpg] ${URI} llvm-toolchain-noble-22 main" | sudo tee "$SL/llvm-zz.list" > /dev/null
show
raw
sudo rm -f "$SL/llvm-zz.list"
installer

echo
echo "=== CASE B: the io runners' image -- signed-by /usr/share/keyrings/llvm.gpg holding the pin alone (reuse)"
clean
sudo install -m 0644 /tmp/pin.gpg /usr/share/keyrings/llvm.gpg
echo "deb [signed-by=/usr/share/keyrings/llvm.gpg] ${URI} llvm-toolchain-noble-22 main" | sudo tee "$SL/llvm-22.list" > /dev/null
echo "   host file before: $(sha256sum "$SL/llvm-22.list")"
installer
echo "   host file after:  $(sha256sum "$SL/llvm-22.list")"
echo "-- then a second entry of the suite under ANOTHER file of the same key (apt keys Signed-By by path?)"
sudo install -m 0644 /tmp/pin.gpg /etc/apt/keyrings/pin-copy.gpg
echo "deb [signed-by=/etc/apt/keyrings/pin-copy.gpg] ${URI} llvm-toolchain-noble-22 main" | sudo tee "$SL/llvm-zz.list" > /dev/null
raw
sudo rm -f "$SL/llvm-zz.list"

echo
echo "=== CASE C: another suite (-21) signed-by another file of the pin, beside the installer's -22"
clean
sudo install -m 0644 /tmp/pin.gpg /etc/apt/keyrings/pin-copy.gpg
echo "deb [signed-by=/etc/apt/keyrings/pin-copy.gpg] ${URI} llvm-toolchain-noble-21 main" | sudo tee "$SL/llvm-21.list" > /dev/null
installer
raw

echo
echo "=== CASE D: the suite signed-by a keyring of ANOTHER key -- gpgv's text, and the installer's refusal"
clean
sudo install -m 0644 /tmp/other.gpg /etc/apt/keyrings/other.gpg
echo "deb [signed-by=/etc/apt/keyrings/other.gpg] ${URI} llvm-toolchain-noble-22 main" | sudo tee "$SL/llvm-22.list" > /dev/null
raw
installer

clean
echo
echo "=== done"
