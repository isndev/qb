#!/usr/bin/env bash
# QB-1283 round 60, a scratch lab (not for merge) on the hosted ubuntu-24.04 (apt 2.8.4): round 60's FINAL installer
# (scripts/ as int7 holds it) on the hosts round 59's lab read (cases A-D of r59/apt27-lab.sh) and the ones round 60
# changed, then the shipped test there. Every line is indented: the runner turns none of it into an annotation.
#   A   the suite listed WITHOUT signed-by (llvm.sh's line), the pin among the global keys: the installer (its entry
#       zz-apt.llvm.org.list read after the host's); then the global copy of the key removed, the pair still updates
#       (the pin governs the source)
#   A'  llvm.sh's own layout (archive_uri-https_apt_llvm_org_noble_-noble.list) with its key in trusted.gpg.d
#   B   the io runners' image: signed-by /usr/share/keyrings/llvm.gpg of the pin alone -- reused, the host file's sha256
#   C   another suite (-21) signed-by another file of the pin -- no conflict
#   D   the suite signed-by a keyring of ANOTHER key -- refused before any network, the fingerprints named, never the
#       general update's three attempts (round 59's lab: "apt-get update failed three times")
#   E   the host's entry of the pin for a suite apt.llvm.org does not publish (LLVM_VERSION=99): told by the fetch before
#       the general update, a refusal, never apt_retry's attempts
#   F   a .sources stanza whose Signed-By holds the pinned key itself: reused through a key apt's verifier reads
#   G   the suite listed deb-src only, signed-by a keyring of the pin: the script's deb entry under that keyring
#   L   apt 2.8.4's lists lock held by another process, the lists kept (round 60's first lab removed its own lock file)
#   T   python3 scripts/test-ci-linux-dependencies.py
set -u
cd "$(dirname "$0")/.."
SL=/etc/apt/sources.list.d
URI=https://apt.llvm.org/noble/
X=$(mktemp -d)
echo "   $(apt-get --version | head -n 1) :: $(. /etc/os-release && echo "${PRETTY_NAME}") :: $(gpg --version | head -n 1)"
echo "   the installer: $(sha256sum scripts/ci-install-linux-dependencies.sh | cut -c1-16), the test: $(sha256sum scripts/test-ci-linux-dependencies.py | cut -c1-16)"
gpg --batch --dearmor < scripts/llvm-snapshot.gpg.key > "$X/pin.gpg"
GNUPGHOME="$X/gnupg"; export GNUPGHOME; mkdir -p "$GNUPGHOME"; chmod 700 "$GNUPGHOME"
gpg --batch --pinentry-mode loopback --passphrase '' --quick-gen-key 'scratch <scratch@example.invalid>' ed25519 sign never > /dev/null 2>&1
gpg --batch --export > "$X/other.gpg"
echo "   other: $(gpg --batch --show-keys --with-colons "$X/other.gpg" | awk -F: '/^fpr/ {print $10; exit}')"
sudo cp /etc/apt/sources.list "$X/sources.list.orig"
sudo install -d -m 0755 /etc/apt/keyrings

clean() {
  sudo rm -f "$SL"/llvm-*.list "$SL"/zz-apt.llvm.org.list "$SL"/apt.llvm.org.list "$SL"/archive_uri-https_apt_llvm_org_* \
    "$SL"/llvm*.sources /etc/apt/trusted.gpg.d/llvm-snapshot.gpg /etc/apt/trusted.gpg.d/apt.llvm.org.asc \
    /usr/share/keyrings/llvm.gpg /etc/apt/keyrings/apt.llvm.org.gpg /etc/apt/keyrings/pin-copy.gpg /etc/apt/keyrings/other.gpg
  sudo cp "$X/sources.list.orig" /etc/apt/sources.list
  sudo rm -rf /var/lib/apt/lists/apt.llvm.org_*
}
show() {
  local f
  for f in "$SL"/*.list "$SL"/*.sources; do
    [ -f "$f" ] && grep -q 'apt\.llvm\.org' "$f" && echo "     $f: $(grep -v '^ ' "$f" | grep -E 'apt\.llvm\.org|^Types|^Signed' | tr '\n' ' ' | cut -c1-200)"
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
  echo "     installer rc=$? ($(( $(date +%s) - s )) s); apt_retry lines: $(grep -c '::warning::apt-get update failed\|::error::apt-get update failed' "$X/i.log"); lines naming the fetch through the host's entries: $(grep -c "through the host" "$X/i.log")"
  grep -E '::(error|warning|notice)::|^(E|W):|Conflicting|NO_PUBKEY|not signed' "$X/i.log" | grep -v 'names apt.llvm.org too' | cut -c1-600 | sed 's/^/       | /' | head -n 14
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
clean

echo
echo "=== L: apt 2.8.4's lists lock held by another process, the lists kept"
mkdir -p "$X/lists/partial" "$X/cache/archives/partial"
gpg --batch --export > "$X/key.gpg"
echo "deb [signed-by=$X/key.gpg] ${URI} llvm-toolchain-noble-22 main" > "$X/one.list"
: > "$X/lists/lock"
python3 scratch/hold_lock.py "$X/lists/lock" 60 > "$X/hold.out" 2>&1 &
HOLD=$!
sleep 1
echo "   the lists lock: $(cat "$X/hold.out") by pid $HOLD"
out=$(timeout 120 env LC_ALL=C apt-get -o Dir::State::Lists="$X/lists" -o Dir::Cache="$X/cache" -o Dir::Etc::sourcelist="$X/one.list" \
  -o Dir::Etc::sourceparts=- -o APT::Get::List-Cleanup=0 -o DPkg::Lock::Timeout=3 update 2>&1); rc=$?
echo "   -- apt-get update rc=$rc"; echo "$out" | sed 's/^/       | /' | head -n 8
kill $HOLD 2>/dev/null; wait $HOLD 2>/dev/null

echo
echo "=== T: the shipped test"
s=$(date +%s)
python3 scripts/test-ci-linux-dependencies.py > "$X/t.log" 2>&1
echo "   rc=$? ($(( $(date +%s) - s )) s) PASS $(grep -c '^PASS ' "$X/t.log") FAIL $(grep -c '^FAIL ' "$X/t.log") :: $(tail -n 1 "$X/t.log")"
grep -E '^(PASS|FAIL) ' "$X/t.log" | cut -c1-200 | sed 's/^/     /'
grep -A12 '^FAIL ' "$X/t.log" | head -n 40 | sed 's/^/     /'
if [ -f scratch/ci-install-linux-dependencies.sh ]; then
  echo
  echo "=== R: the same test against TREE59's installer (scratch/, its key beside it): review 59's m1 cases red?"
  s=$(date +%s)
  python3 scripts/test-ci-linux-dependencies.py --script scratch/ci-install-linux-dependencies.sh > "$X/r.log" 2>&1
  echo "   rc=$? ($(( $(date +%s) - s )) s) PASS $(grep -c '^PASS ' "$X/r.log") FAIL $(grep -c '^FAIL ' "$X/r.log")"
  grep -E '^(PASS|FAIL) ' "$X/r.log" | cut -c1-200 | sed 's/^/     /'
  for c in "the same, the suite then refused (404)" "the source listed signed-by a keyring of another key" \
           "the source listed signed-by a keyring that is not there" "a deb822 stanza whose Signed-By holds no key gpg reads" \
           "a deb822 stanza whose Signed-By holds the pinned key itself"; do
    awk -v c="$c" 'index($0, "FAIL " c) == 1 { p = 1; print "     " substr($0, 1, 400); next } p && /^     / { print "     " $0; next } { p = 0 }' "$X/r.log" | head -n 14
  done
fi
if [ -f scratch/mutants.py ]; then
  echo
  echo "=== M: the installer's mutants of the catalogue (scratch/mutants.py), each in a copy of scripts/"
  for m in $(python3 scratch/mutants.py list | grep -E '^E(574|578|579|58[1-4]|59[1-9]|60[0-9])-'); do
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
