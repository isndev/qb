#!/usr/bin/env bash
# QB-1283 round 62, a scratch lab (not for merge) on the hosted ubuntu-24.04 (apt 2.8.4): round 62's FINAL installer
# (scripts/ as int7 holds it, frozen) on the hosts the round changes, round 61's TY / K5 / D6 / N, then the shipped
# test there. Every line is indented: the runner turns none of it into an annotation. clean() removes every file a
# case writes (lab 1's left aaa.list behind it: its T and R cases read it too).
#   P   d3, measured again with nothing else listed: the host's [trusted=no] (the pin among the global keys) beside the
#       script's entry carrying trusted=no; a deb822 `Trusted: no` the same
#   F   the final installer -- m3: [trusted=yes] http://apt.llvm.org/noble/ (refused by name), http:// signed-by a
#       keyring of the pin (the same source: reused), https://APT.LLVM.ORG/noble/ signed-by a keyring of the pin
#       (another source: said, the source added); d3: [trusted=no] (the script's entry carries it); d4: [trusted= ...]
#       (refused by name), a deb822 `Trusted:` empty (reused); d5: [allow-insecure=yes] and deb822
#       Allow-Downgrade-To-Insecure (refused by name); d6: the earlier list of -99 (set aside, the refusal told, put
#       back byte for byte), the earlier list beside a host's entry reused (put back), a profile without clang (set
#       aside for the general update, put back)
#   TY, K5, N  round 61's cases on the final installer
#   T   python3 scripts/test-ci-linux-dependencies.py (and under umask 077)
#   R   the same test against TREE61's installer (scratch/): round 62's cases red
#   M   the catalogue's installer mutants of rounds 57-62 (scratch/mutants.py), each CAUGHT
set -u
cd "$(dirname "$0")/.."
SL=/etc/apt/sources.list.d
URI=https://apt.llvm.org/noble/
S=llvm-toolchain-noble-22
X=$(mktemp -d)
echo "   $(apt-get --version | head -n 1) :: $(. /etc/os-release && echo "${PRETTY_NAME}") :: $(gpg --version | head -n 1) :: awk $(readlink -f "$(command -v awk)")"
echo "   the installer: $(sha256sum scripts/ci-install-linux-dependencies.sh | cut -c1-16), the test: $(sha256sum scripts/test-ci-linux-dependencies.py | cut -c1-16), tree61's installer: $(sha256sum scratch/ci-install-linux-dependencies.sh 2>/dev/null | cut -c1-16)"
gpg --batch --dearmor < scripts/llvm-snapshot.gpg.key > "$X/pin.gpg"
GNUPGHOME="$X/gnupg"; export GNUPGHOME; mkdir -p "$GNUPGHOME"; chmod 700 "$GNUPGHOME"
gpg --batch --pinentry-mode loopback --passphrase '' --quick-gen-key 'scratch <scratch@example.invalid>' ed25519 sign never > /dev/null 2>&1
gpg --batch --export > "$X/other.gpg"
echo "   other: $(gpg --batch --show-keys --with-colons "$X/other.gpg" | awk -F: '/^fpr/ {print $10; exit}')"
sudo cp /etc/apt/sources.list "$X/sources.list.orig"
sudo install -d -m 0755 /etc/apt/keyrings
NEWFILES="$X/newfiles"; ls "$SL" > "$X/sl.orig"

clean() {
  local f
  for f in "$SL"/*; do grep -qxF "${f##*/}" "$X/sl.orig" || sudo rm -f "$f"; done
  sudo rm -f /etc/apt/trusted.gpg.d/llvm-snapshot.gpg /etc/apt/trusted.gpg.d/apt.llvm.org.asc /usr/share/keyrings/llvm.gpg \
    /usr/share/keyrings/llvm-copy.gpg /etc/apt/keyrings/apt.llvm.org.gpg /etc/apt/keyrings/other.gpg
  sudo cp "$X/sources.list.orig" /etc/apt/sources.list
  sudo rm -rf /var/lib/apt/lists/apt.llvm.org_* /var/lib/apt/lists/APT.LLVM.ORG_*
}
show() {
  local f
  for f in "$SL"/*.list "$SL"/*.sources; do
    [ -f "$f" ] && grep -qi 'apt\.llvm\.org' "$f" && echo "     $f: $(grep -v '^ ' "$f" | grep -iE 'apt\.llvm\.org|^Types|^Signed|^Trusted|^Enabled|^Allow|^#' | tr '\n' ' ' | cut -c1-220)"
  done
  return 0
}
raw() {
  echo "   -- raw: $1"
  show
  sudo env LC_ALL=C apt-get update > "$X/u.log" 2>&1
  echo "     update rc=$?"
  grep -iE '^(E|W|Err):|apt\.llvm\.org|NO_PUBKEY|Conflicting' "$X/u.log" | grep -v 'configured multiple times' | sed 's/^/       | /' | head -n 10
  env LC_ALL=C apt-cache policy clang-22 > "$X/p.log" 2>&1
  echo "     policy rc=$?: $(grep -iE '^E:|Candidate|apt\.llvm\.org' "$X/p.log" | tr -s ' ' | tr '\n' ' ' | cut -c1-300)"
}
installer() { # $1 label, [$2 LLVM_VERSION], [$3 the option instead of --llvm-clang]
  echo "   -- the installer, LLVM_VERSION=${2:-22} ${3:---llvm-clang}: $1"
  show
  local s; s=$(date +%s)
  LLVM_VERSION=${2:-22} ./scripts/ci-install-linux-dependencies.sh ${3:---llvm-clang} > "$X/i.log" 2>&1
  echo "     installer rc=$? ($(( $(date +%s) - s )) s); apt_retry lines: $(grep -c '::warning::apt-get update failed\|::error::apt-get update failed' "$X/i.log"); fetch_retry attempts: $(grep -c 'attempt [12]/3' "$X/i.log"); clang-${2:-22} installed: $(dpkg-query -W -f='${Status}' clang-${2:-22} 2>/dev/null | grep -c 'install ok installed')"
  grep -E '::(error|warning|notice)::|^(E|W):|Conflicting|NO_PUBKEY|not signed|no longer' "$X/i.log" | grep -v 'names apt.llvm.org too' | cut -c1-600 | sed 's/^/       | /' | head -n 14
  echo "     sources after:"; show
}
earlier() { # $1 the suite: the script's list of an earlier run, a comment line first
  sudo install -m 0644 "$X/pin.gpg" /etc/apt/keyrings/apt.llvm.org.gpg
  printf '# an earlier run\ndeb [signed-by=/etc/apt/keyrings/apt.llvm.org.gpg] %s %s main\n' "${URI}" "$1" | sudo tee "$SL/zz-apt.llvm.org.list" > /dev/null
  sudo cp "$SL/zz-apt.llvm.org.list" "$X/earlier.list"
}
back() { if sudo cmp -s "$SL/zz-apt.llvm.org.list" "$X/earlier.list"; then echo "     the earlier list: back, byte for byte"; else echo "     the earlier list: NOT back as it was ($(sudo cat "$SL/zz-apt.llvm.org.list" 2>&1 | tr '\n' '|'))"; fi; }

echo
echo "=== P: d3's pair, nothing else listed (the pin among the global keys)"
clean
sudo install -m 0644 scripts/llvm-snapshot.gpg.key /etc/apt/trusted.gpg.d/apt.llvm.org.asc
sudo install -m 0644 "$X/pin.gpg" /etc/apt/keyrings/apt.llvm.org.gpg
echo "deb [trusted=no] ${URI} ${S} main" | sudo tee "$SL/llvm-22.list" > /dev/null
echo "deb [trusted=no signed-by=/etc/apt/keyrings/apt.llvm.org.gpg] ${URI} ${S} main" | sudo tee "$SL/zz-apt.llvm.org.list" > /dev/null
raw "P1: llvm-22.list [trusted=no] beside zz-apt.llvm.org.list [trusted=no signed-by=<the pin>]"
echo "deb [signed-by=/etc/apt/keyrings/apt.llvm.org.gpg] ${URI} ${S} main" | sudo tee "$SL/zz-apt.llvm.org.list" > /dev/null
raw "P2: the same, zz-apt.llvm.org.list with no trusted= (the control: a conflict expected)"
sudo rm -f "$SL/llvm-22.list"
printf 'Types: deb\nURIs: %s\nSuites: %s\nComponents: main\nTrusted: no\n' "$URI" "$S" | sudo tee "$SL/llvm.sources" > /dev/null
echo "deb [trusted=no signed-by=/etc/apt/keyrings/apt.llvm.org.gpg] ${URI} ${S} main" | sudo tee "$SL/zz-apt.llvm.org.list" > /dev/null
raw "P3: llvm.sources Trusted: no beside zz-apt.llvm.org.list [trusted=no signed-by=<the pin>]"

echo
echo "=== R1: m3's red, nothing else listed -- TREE61's installer (scratch/), other.list [trusted=yes] http://apt.llvm.org/noble/"
clean
echo "deb [trusted=yes] http://apt.llvm.org/noble/ ${S} main" | sudo tee "$SL/other.list" > /dev/null
show
s=$(date +%s)
LLVM_VERSION=22 ./scratch/ci-install-linux-dependencies.sh --llvm-clang > "$X/i.log" 2>&1
echo "     tree61's installer rc=$? ($(( $(date +%s) - s )) s); apt_retry lines: $(grep -c '::warning::apt-get update failed\|::error::apt-get update failed' "$X/i.log"); clang-22 installed: $(dpkg-query -W -f='${Status}' clang-22 2>/dev/null | grep -c 'install ok installed')"
grep -E '::(error|warning|notice)::|^(E|W):|Conflicting|NO_PUBKEY|not signed' "$X/i.log" | grep -v 'names apt.llvm.org too' | cut -c1-400 | sed 's/^/       | /' | head -n 10
if dpkg-query -W -f='${Status}' clang-22 2>/dev/null | grep -q 'install ok installed'; then
  sudo env DEBIAN_FRONTEND=noninteractive apt-get purge -y -qq clang-22 lldb-22 lld-22 clangd-22 > /dev/null 2>&1; echo "     purged clang-22 and its siblings again: $(dpkg-query -W -f='${Status}' clang-22 2>/dev/null | grep -c 'install ok installed') left"
fi

echo
echo "=== F: the final installer"
clean
echo "deb [trusted=yes] http://apt.llvm.org/noble/ ${S} main" | sudo tee "$SL/other.list" > /dev/null
installer "F1 (m3): other.list [trusted=yes] http://apt.llvm.org/noble/"
clean
sudo install -m 0644 "$X/pin.gpg" /usr/share/keyrings/llvm.gpg
echo "deb [signed-by=/usr/share/keyrings/llvm.gpg] http://apt.llvm.org/noble/ ${S} main" | sudo tee "$SL/other.list" > /dev/null
installer "F2 (m3): other.list http://apt.llvm.org/noble/ signed-by a keyring of the pin (the same source to apt)"
env LC_ALL=C apt-cache policy clang-22 2>&1 | grep -E 'Candidate|apt\.llvm\.org' | sed 's/^/       | policy: /'
clean
sudo install -m 0644 "$X/pin.gpg" /usr/share/keyrings/llvm-copy.gpg
echo "deb [signed-by=/usr/share/keyrings/llvm-copy.gpg] https://APT.LLVM.ORG/noble/ ${S} main" | sudo tee "$SL/other.list" > /dev/null
installer "F3 (m3): other.list https://APT.LLVM.ORG/noble/ signed-by a keyring of the pin (another source to apt)"
env LC_ALL=C apt-cache policy clang-22 2>&1 | grep -iE 'Candidate|apt\.llvm\.org' | sed 's/^/       | policy: /'
clean
sudo install -m 0644 scripts/llvm-snapshot.gpg.key /etc/apt/trusted.gpg.d/apt.llvm.org.asc
echo "deb [trusted=no] ${URI} ${S} main" | sudo tee "$SL/llvm-22.list" > /dev/null
installer "F4 (d3): llvm-22.list [trusted=no], the pin among the global keys"
echo "     the script's list: $(sudo cat "$SL/zz-apt.llvm.org.list" 2>&1 | tr '\n' '|')"
clean
echo "deb [trusted= arch=amd64] ${URI} ${S} main" | sudo tee "$SL/llvm-22.list" > /dev/null
installer "F5 (d4): llvm-22.list [trusted= arch=amd64]"
clean
sudo install -m 0644 "$X/pin.gpg" /usr/share/keyrings/llvm.gpg
printf 'Types: deb\nURIs: %s\nSuites: %s\nComponents: main\nSigned-By: /usr/share/keyrings/llvm.gpg\nTrusted:\n' "$URI" "$S" | sudo tee "$SL/llvm.sources" > /dev/null
installer "F6 (d4): llvm.sources Trusted: (empty), Signed-By a keyring of the pin"
clean
sudo install -m 0644 "$X/pin.gpg" /usr/share/keyrings/llvm.gpg
echo "deb [allow-insecure=yes signed-by=/usr/share/keyrings/llvm.gpg] ${URI} ${S} main" | sudo tee "$SL/llvm-22.list" > /dev/null
installer "F7 (d5): llvm-22.list [allow-insecure=yes signed-by=<a keyring of the pin>]"
clean
sudo install -m 0644 "$X/pin.gpg" /usr/share/keyrings/llvm.gpg
printf 'Types: deb\nURIs: %s\nSuites: %s\nComponents: main\nSigned-By: /usr/share/keyrings/llvm.gpg\nAllow-Downgrade-To-Insecure: yes\n' "$URI" "$S" | sudo tee "$SL/llvm.sources" > /dev/null
installer "F8 (d5): llvm.sources Allow-Downgrade-To-Insecure: yes"
clean
earlier llvm-toolchain-noble-99
installer "F9 (d6): the script's list of an earlier run, of -99" 99
back
clean
earlier "${S}"
sudo install -m 0644 "$X/pin.gpg" /usr/share/keyrings/llvm.gpg
echo "deb [signed-by=/usr/share/keyrings/llvm.gpg] ${URI} ${S} main" | sudo tee "$SL/llvm-22.list" > /dev/null
installer "F10 (d6): the script's list of an earlier run beside the host's entry signed-by a keyring of the pin"
back
clean
earlier "${S}"
installer "F11 (d6): the script's list of an earlier run, a profile that asks no LLVM (--gcc-14)" 22 --gcc-14
back
clean

echo
echo "=== TY: trusted=yes on the host's entry (round 61's)"
sudo install -m 0644 "$X/pin.gpg" /usr/share/keyrings/llvm.gpg
echo "deb [trusted=yes signed-by=/usr/share/keyrings/llvm.gpg] ${URI} ${S} main" | sudo tee "$SL/llvm-22.list" > /dev/null
installer "[trusted=yes signed-by=<a keyring of the pin>]"
clean
echo "deb [trusted=yes] ${URI} ${S} main" | sudo tee "$SL/llvm-22.list" > /dev/null
installer "[trusted=yes], no signed-by"
clean
sudo install -m 0644 "$X/pin.gpg" /usr/share/keyrings/llvm.gpg
printf 'Types: deb\nURIs: %s\nSuites: %s\nComponents: main\nSigned-By: /usr/share/keyrings/llvm.gpg\nTrusted: yes\n' "$URI" "$S" | sudo tee "$SL/llvm.sources" > /dev/null
installer "deb822 Trusted: yes"
clean

echo
echo "=== K5: the host's entry of -99, the suite's lists of an earlier fetch planted (round 61's)"
sudo install -m 0644 "$X/pin.gpg" /etc/apt/keyrings/apt.llvm.org.gpg
echo "deb [signed-by=/etc/apt/keyrings/apt.llvm.org.gpg] ${URI} ${S} main" > "$X/k5.list"
sudo env LC_ALL=C apt-get update -o Dir::Etc::sourcelist="$X/k5.list" -o Dir::Etc::sourceparts=- -o APT::Get::List-Cleanup=0 > /dev/null 2>&1
sudo rm -f /etc/apt/keyrings/apt.llvm.org.gpg
for f in /var/lib/apt/lists/apt.llvm.org_noble_dists_llvm-toolchain-noble-22_*; do sudo cp "$f" "${f/noble-22_/noble-99_}"; done
sudo install -m 0644 "$X/pin.gpg" /usr/share/keyrings/llvm.gpg
echo "deb [signed-by=/usr/share/keyrings/llvm.gpg] ${URI} llvm-toolchain-noble-99 main" | sudo tee "$SL/llvm-99.list" > /dev/null
echo "   planted: $(ls /var/lib/apt/lists/ | grep -c 'noble-99_') files of -99"
installer "the host's entry of -99, its lists planted" 99
clean

echo
echo "=== N: the host's sources as apt reads them (round 61's)"
sudo install -m 0644 "$X/other.gpg" /etc/apt/keyrings/other.gpg
echo "deb [signed-by=/etc/apt/keyrings/other.gpg] ${URI} ${S} main" | sudo tee "$SL/llvm+22.list" > /dev/null
installer "llvm+22.list (a name apt does not read), signed-by another key"
clean
sudo install -m 0644 "$X/other.gpg" /etc/apt/keyrings/other.gpg
printf 'Types: deb\nURIs: %s\nSuites: %s\nComponents: main\nSigned-By: /etc/apt/keyrings/other.gpg\nEnabled: 0b0\n' "$URI" "$S" | sudo tee "$SL/llvm.sources" > /dev/null
installer "a stanza Enabled: 0b0, signed-by another key"
clean
echo "deb [signed-by=6084F3CF814B57C1CF12EFD515CF4D18AF4F7421] ${URI} ${S} main" | sudo tee "$SL/llvm-22.list" > /dev/null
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
  echo "=== R: the same test against TREE61's installer (scratch/, its key beside it)"
  s=$(date +%s)
  python3 scripts/test-ci-linux-dependencies.py --script scratch/ci-install-linux-dependencies.sh > "$X/r.log" 2>&1
  echo "   rc=$? ($(( $(date +%s) - s )) s) PASS $(grep -c '^PASS ' "$X/r.log") FAIL $(grep -c '^FAIL ' "$X/r.log")"
  grep -E '^FAIL ' "$X/r.log" | cut -c1-200 | sed 's/^/     /'
fi
if [ -f scratch/mutants.py ]; then
  echo
  echo "=== M: the installer's mutants of the catalogue (scratch/mutants.py), each in a copy of scripts/"
  for m in $(python3 scratch/mutants.py list | grep -E '^E(574|578|579|58[1-4]|59[1-9]|60[0-9]|63[1-9]|64[012]|65[89]|66[0-9]|67[0-3]|681)-'); do
    M=$(mktemp -d); mkdir -p "$M/qb/scripts"
    cp scripts/ci-install-linux-dependencies.sh scripts/llvm-snapshot.gpg.key scripts/test-ci-linux-dependencies.py "$M/qb/scripts/"
    if python3 scratch/mutants.py plant "$m" "$M" > /dev/null; then
      if [ "${m%%-*}" = E642 ]; then (umask 077; python3 "$M/qb/scripts/test-ci-linux-dependencies.py" > "$X/m.log" 2>&1); else python3 "$M/qb/scripts/test-ci-linux-dependencies.py" > "$X/m.log" 2>&1; fi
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
