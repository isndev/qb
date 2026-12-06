#!/usr/bin/env bash
# QB-1283 round 61, a scratch lab (not for merge) on the hosted ubuntu-24.04 (apt 2.8.4): round 61's FINAL installer
# (scripts/ as int7 holds it, frozen) on the hosts round 60's lab read (cases A-G of r60/apt284-final.sh) and the ones
# round 61 changes, then the shipped test there. Every line is indented: the runner turns none of it into an annotation.
#   A-G round 60's cases (A the suite with no signed-by, the pin among the global keys; A' llvm.sh's layout; B the io
#       runners' image, reused; C another suite; D a keyring of another key, refused before any network; E a suite not
#       published through the host's entry; F an inline key, reused; G deb-src only)
#   TY  d4: the host's entry [trusted=yes signed-by=<a keyring of the pin>], [trusted=yes] with no signed-by, a deb822
#       stanza Trusted: yes -- each refused by name before any network, nothing written
#   K5  d5: the host's entry of llvm-toolchain-noble-99, the suite's lists of an earlier fetch planted (a copy of -22's):
#       "no longer has a Release file", told at once by the fetch before the general update
#   D6  d6: zz-apt.llvm.org.list of -99 left by an earlier run: removed first, the refusal told by its class, never
#       apt_retry's three attempts
#   N   d3: an entry of the source signed-by a keyring of another key in llvm+22.list (a name apt does not read): not
#       read, said, the source added; a stanza of it with Enabled: false: not read, the source added; an entry
#       signed-by=<the pin's fingerprint>: refused by name
#   T   python3 scripts/test-ci-linux-dependencies.py (and under umask 077)
#   R   the same test against TREE60's installer (scratch/): round 61's cases red
#   M   the catalogue's installer mutants of rounds 57-61 (scratch/mutants.py), each CAUGHT
set -u
cd "$(dirname "$0")/.."
SL=/etc/apt/sources.list.d
URI=https://apt.llvm.org/noble/
X=$(mktemp -d)
echo "   $(apt-get --version | head -n 1) :: $(. /etc/os-release && echo "${PRETTY_NAME}") :: $(gpg --version | head -n 1) :: awk $(readlink -f "$(command -v awk)")"
echo "   the installer: $(sha256sum scripts/ci-install-linux-dependencies.sh | cut -c1-16), the test: $(sha256sum scripts/test-ci-linux-dependencies.py | cut -c1-16)"
gpg --batch --dearmor < scripts/llvm-snapshot.gpg.key > "$X/pin.gpg"
GNUPGHOME="$X/gnupg"; export GNUPGHOME; mkdir -p "$GNUPGHOME"; chmod 700 "$GNUPGHOME"
gpg --batch --pinentry-mode loopback --passphrase '' --quick-gen-key 'scratch <scratch@example.invalid>' ed25519 sign never > /dev/null 2>&1
gpg --batch --export > "$X/other.gpg"
echo "   other: $(gpg --batch --show-keys --with-colons "$X/other.gpg" | awk -F: '/^fpr/ {print $10; exit}')"
sudo cp /etc/apt/sources.list "$X/sources.list.orig"
sudo install -d -m 0755 /etc/apt/keyrings

clean() {
  sudo rm -f "$SL"/llvm-*.list "$SL"/llvm+*.list "$SL"/zz-apt.llvm.org.list "$SL"/apt.llvm.org.list "$SL"/archive_uri-https_apt_llvm_org_* \
    "$SL"/llvm*.sources /etc/apt/trusted.gpg.d/llvm-snapshot.gpg /etc/apt/trusted.gpg.d/apt.llvm.org.asc \
    /usr/share/keyrings/llvm.gpg /etc/apt/keyrings/apt.llvm.org.gpg /etc/apt/keyrings/pin-copy.gpg /etc/apt/keyrings/other.gpg
  sudo cp "$X/sources.list.orig" /etc/apt/sources.list
  sudo rm -rf /var/lib/apt/lists/apt.llvm.org_*
}
show() {
  local f
  for f in "$SL"/*.list "$SL"/*.sources; do
    [ -f "$f" ] && grep -q 'apt\.llvm\.org' "$f" && echo "     $f: $(grep -v '^ ' "$f" | grep -E 'apt\.llvm\.org|^Types|^Signed|^Trusted|^Enabled' | tr '\n' ' ' | cut -c1-200)"
  done
  return 0
}
raw() {
  echo "   -- raw: $1"
  sudo env LC_ALL=C apt-get update > "$X/u.log" 2>&1
  echo "     update rc=$?"
  grep -E '^(E|W|Err):|apt\.llvm\.org|NO_PUBKEY|Conflicting' "$X/u.log" | grep -v 'configured multiple times' | sed 's/^/       | /' | head -n 8
}
installer() { # $1 label, [$2 LLVM_VERSION]
  echo "   -- the installer, LLVM_VERSION=${2:-22} --llvm-clang: $1"
  show
  local s; s=$(date +%s)
  LLVM_VERSION=${2:-22} ./scripts/ci-install-linux-dependencies.sh --llvm-clang > "$X/i.log" 2>&1
  echo "     installer rc=$? ($(( $(date +%s) - s )) s); apt_retry lines: $(grep -c '::warning::apt-get update failed\|::error::apt-get update failed' "$X/i.log"); fetch_retry attempts: $(grep -c 'attempt [12]/3' "$X/i.log"); lines naming the fetch through the host's entries: $(grep -c "through the host" "$X/i.log")"
  grep -E '::(error|warning|notice)::|^(E|W):|Conflicting|NO_PUBKEY|not signed|no longer' "$X/i.log" | grep -v 'names apt.llvm.org too' | cut -c1-600 | sed 's/^/       | /' | head -n 14
  echo "     sources after:"; show
}

echo
echo "=== A: the suite WITHOUT signed-by, the pin among the global keys"
clean
sudo install -m 0644 "$X/pin.gpg" /etc/apt/trusted.gpg.d/llvm-snapshot.gpg
echo "deb ${URI} llvm-toolchain-noble-22 main" | sudo tee "$SL/llvm-22.list" > /dev/null
installer "llvm-22.list with no signed-by"
sudo rm -f /etc/apt/trusted.gpg.d/llvm-snapshot.gpg; sudo rm -rf /var/lib/apt/lists/apt.llvm.org_*
raw "the global copy of the key removed, the host's entry and the script's zz- entry left: the pin governs?"
echo
echo "=== A': llvm.sh's layout, its key in trusted.gpg.d as llvm.sh writes it"
clean
sudo install -m 0644 scripts/llvm-snapshot.gpg.key /etc/apt/trusted.gpg.d/apt.llvm.org.asc
printf 'deb %s llvm-toolchain-noble-22 main\n# deb-src %s llvm-toolchain-noble-22 main\n' "$URI" "$URI" | sudo tee "$SL/archive_uri-https_apt_llvm_org_noble_-noble.list" > /dev/null
installer "archive_uri-https_apt_llvm_org_noble_-noble.list"
echo
echo "=== B: the io runners' image"
clean
sudo install -m 0644 "$X/pin.gpg" /usr/share/keyrings/llvm.gpg
echo "deb [signed-by=/usr/share/keyrings/llvm.gpg] ${URI} llvm-toolchain-noble-22 main" | sudo tee "$SL/llvm-22.list" > /dev/null
echo "   host file before: $(sha256sum "$SL/llvm-22.list" | cut -c1-64)"
installer "signed-by /usr/share/keyrings/llvm.gpg, the pin alone"
echo "   host file after:  $(sha256sum "$SL/llvm-22.list" | cut -c1-64)"
echo
echo "=== C: another suite (-21) signed-by another file of the pin"
clean
sudo install -m 0644 "$X/pin.gpg" /etc/apt/keyrings/pin-copy.gpg
echo "deb [signed-by=/etc/apt/keyrings/pin-copy.gpg] ${URI} llvm-toolchain-noble-21 main" | sudo tee "$SL/llvm-21.list" > /dev/null
installer "llvm-21.list beside"
echo
echo "=== D: the suite signed-by a keyring of ANOTHER key"
clean
sudo install -m 0644 "$X/other.gpg" /etc/apt/keyrings/other.gpg
echo "deb [signed-by=/etc/apt/keyrings/other.gpg] ${URI} llvm-toolchain-noble-22 main" | sudo tee "$SL/llvm-22.list" > /dev/null
installer "signed-by /etc/apt/keyrings/other.gpg"
echo
echo "=== E: the host's entry of the pin for a suite apt.llvm.org does not publish"
clean
sudo install -m 0644 "$X/pin.gpg" /usr/share/keyrings/llvm.gpg
echo "deb [signed-by=/usr/share/keyrings/llvm.gpg] ${URI} llvm-toolchain-noble-99 main" | sudo tee "$SL/llvm-99.list" > /dev/null
installer "llvm-toolchain-noble-99 listed, LLVM_VERSION=99" 99
echo
echo "=== F: a .sources stanza whose Signed-By holds the pinned key itself"
clean
{ printf 'Types: deb\nURIs: %s\nSuites: llvm-toolchain-noble-22\nComponents: main\nSigned-By:\n' "$URI"
  sed 's/^$/./; s/^/ /' scripts/llvm-snapshot.gpg.key; } | sudo tee "$SL/llvm-inline.sources" > /dev/null
installer "llvm-inline.sources"
echo "   the key directories left in /tmp: $(sudo find /tmp -maxdepth 2 -name 'inline-*.asc' 2>/dev/null | wc -l)"
echo
echo "=== G: the suite listed deb-src only, signed-by a keyring of the pin"
clean
sudo install -m 0644 "$X/pin.gpg" /usr/share/keyrings/llvm.gpg
echo "deb-src [signed-by=/usr/share/keyrings/llvm.gpg] ${URI} llvm-toolchain-noble-22 main" | sudo tee "$SL/llvm-22.list" > /dev/null
installer "deb-src only"

echo
echo "=== TY: trusted=yes on the host's entry (d4)"
clean
sudo install -m 0644 "$X/pin.gpg" /usr/share/keyrings/llvm.gpg
echo "deb [trusted=yes signed-by=/usr/share/keyrings/llvm.gpg] ${URI} llvm-toolchain-noble-22 main" | sudo tee "$SL/llvm-22.list" > /dev/null
installer "[trusted=yes signed-by=<a keyring of the pin>]"
clean
echo "deb [trusted=yes] ${URI} llvm-toolchain-noble-22 main" | sudo tee "$SL/llvm-22.list" > /dev/null
installer "[trusted=yes], no signed-by"
clean
sudo install -m 0644 "$X/pin.gpg" /usr/share/keyrings/llvm.gpg
printf 'Types: deb\nURIs: %s\nSuites: llvm-toolchain-noble-22\nComponents: main\nSigned-By: /usr/share/keyrings/llvm.gpg\nTrusted: yes\n' "$URI" | sudo tee "$SL/llvm.sources" > /dev/null
installer "deb822 Trusted: yes"

echo
echo "=== K5: the host's entry of -99, the suite's lists of an earlier fetch planted (d5)"
clean
sudo install -m 0644 "$X/pin.gpg" /etc/apt/keyrings/apt.llvm.org.gpg
echo "deb [signed-by=/etc/apt/keyrings/apt.llvm.org.gpg] ${URI} llvm-toolchain-noble-22 main" > "$X/k5.list"
sudo env LC_ALL=C apt-get update -o Dir::Etc::sourcelist="$X/k5.list" -o Dir::Etc::sourceparts=- -o APT::Get::List-Cleanup=0 > /dev/null 2>&1
sudo rm -f /etc/apt/keyrings/apt.llvm.org.gpg
for f in /var/lib/apt/lists/apt.llvm.org_noble_dists_llvm-toolchain-noble-22_*; do sudo cp "$f" "${f/noble-22_/noble-99_}"; done
sudo install -m 0644 "$X/pin.gpg" /usr/share/keyrings/llvm.gpg
echo "deb [signed-by=/usr/share/keyrings/llvm.gpg] ${URI} llvm-toolchain-noble-99 main" | sudo tee "$SL/llvm-99.list" > /dev/null
echo "   planted: $(ls /var/lib/apt/lists/ | grep -c 'noble-99_') files of -99"
installer "the host's entry of -99, its lists planted" 99

echo
echo "=== D6: zz-apt.llvm.org.list of -99 left by an earlier run (d6)"
clean
sudo install -m 0644 "$X/pin.gpg" /etc/apt/keyrings/apt.llvm.org.gpg
echo "deb [signed-by=/etc/apt/keyrings/apt.llvm.org.gpg] ${URI} llvm-toolchain-noble-99 main" | sudo tee "$SL/zz-apt.llvm.org.list" > /dev/null
installer "zz-apt.llvm.org.list of -99 there" 99

echo
echo "=== N: the host's sources as apt reads them (d3)"
clean
sudo install -m 0644 "$X/other.gpg" /etc/apt/keyrings/other.gpg
echo "deb [signed-by=/etc/apt/keyrings/other.gpg] ${URI} llvm-toolchain-noble-22 main" | sudo tee "$SL/llvm+22.list" > /dev/null
installer "llvm+22.list (a name apt does not read), signed-by another key"
clean
sudo install -m 0644 "$X/other.gpg" /etc/apt/keyrings/other.gpg
printf 'Types: deb\nURIs: %s\nSuites: llvm-toolchain-noble-22\nComponents: main\nSigned-By: /etc/apt/keyrings/other.gpg\nEnabled: false\n' "$URI" | sudo tee "$SL/llvm.sources" > /dev/null
installer "a stanza Enabled: false, signed-by another key"
clean
echo "deb [signed-by=6084F3CF814B57C1CF12EFD515CF4D18AF4F7421] ${URI} llvm-toolchain-noble-22 main" | sudo tee "$SL/llvm-22.list" > /dev/null
installer "signed-by=<the pin's fingerprint>"
clean

echo
echo "=== T: the shipped test"
s=$(date +%s)
python3 scripts/test-ci-linux-dependencies.py > "$X/t.log" 2>&1
echo "   rc=$? ($(( $(date +%s) - s )) s) PASS $(grep -c '^PASS ' "$X/t.log") FAIL $(grep -c '^FAIL ' "$X/t.log") :: $(tail -n 1 "$X/t.log")"
grep -E '^FAIL ' "$X/t.log" | cut -c1-200 | sed 's/^/     /'
grep -A12 '^FAIL ' "$X/t.log" | head -n 40 | sed 's/^/     /'
s=$(date +%s)
(umask 077; python3 scripts/test-ci-linux-dependencies.py > "$X/t077.log" 2>&1)
echo "   under umask 077: rc=$? ($(( $(date +%s) - s )) s) PASS $(grep -c '^PASS ' "$X/t077.log") FAIL $(grep -c '^FAIL ' "$X/t077.log") :: $(tail -n 1 "$X/t077.log")"
if [ -f scratch/ci-install-linux-dependencies.sh ]; then
  echo
  echo "=== R: the same test against TREE60's installer (scratch/, its key beside it)"
  s=$(date +%s)
  python3 scripts/test-ci-linux-dependencies.py --script scratch/ci-install-linux-dependencies.sh > "$X/r.log" 2>&1
  echo "   rc=$? ($(( $(date +%s) - s )) s) PASS $(grep -c '^PASS ' "$X/r.log") FAIL $(grep -c '^FAIL ' "$X/r.log")"
  grep -E '^FAIL ' "$X/r.log" | cut -c1-200 | sed 's/^/     /'
fi
if [ -f scratch/mutants.py ]; then
  echo
  echo "=== M: the installer's mutants of the catalogue (scratch/mutants.py), each in a copy of scripts/"
  for m in $(python3 scratch/mutants.py list | grep -E '^E(574|578|579|58[1-4]|59[1-9]|60[0-9]|63[1-9]|64[01])-'); do
    M=$(mktemp -d); mkdir -p "$M/qb/scripts"
    cp scripts/ci-install-linux-dependencies.sh scripts/llvm-snapshot.gpg.key scripts/test-ci-linux-dependencies.py "$M/qb/scripts/"
    if python3 scratch/mutants.py plant "$m" "$M" > /dev/null; then
      python3 "$M/qb/scripts/test-ci-linux-dependencies.py" > "$X/m.log" 2>&1
      f=$(grep -c '^FAIL ' "$X/m.log")
      if grep -q '^every case passed' "$X/m.log"; then echo "   ${m%%-*} MISSED"; else echo "   ${m%%-*} CAUGHT ($f cases failing): $(grep '^FAIL ' "$X/m.log" | head -n 3 | cut -c6-90 | tr '\n' '|')"; fi
    else echo "   $m PLANT-FAILED"; fi
    rm -rf "$M"
  done
fi
gpgconf --kill gpg-agent 2>/dev/null
sudo rm -rf "$X"
echo
echo "=== done"
