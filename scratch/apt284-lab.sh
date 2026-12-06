#!/usr/bin/env bash
# QB-1283 round 61, a scratch lab (not for merge) on the hosted ubuntu-24.04 (apt 2.8.4, the io runners' release):
# what apt 2.8.4 does for the questions review 60 and the round-61 plan leave open, measured BEFORE the installer is
# changed -- the installer here is tree60's (int7 before round 61's first edit of it). Every line is indented: the
# runner turns none of it into an annotation of this job.
#   E   d3, Enabled: a deb822 stanza of a signed repository on 127.0.0.1 with `Enabled: <v>`, read from a
#       sources.list.d of its own -- is it fetched? (apt's StringToBool: which values disable it, which keep it on)
#   N   d3, file names: one sources.list.d whose files each name another path of the same repository -- which names
#       apt reads (Get lines per path); a name with a space, a '+', a '~', a leading dot, an upper-case extension
#   S   d3, Signed-By forms apt reads: a fingerprint, a list of two paths, a path on a deb822 continuation line
#   T   d4, trusted=yes: on apt.llvm.org (root, the host's own update) -- the host's entry [trusted=yes] alone, beside
#       this script's zz-apt.llvm.org.list (Conflicting values ... Trusted?), [trusted=yes signed-by=<the pin>] alone and
#       beside it, deb822 `Trusted: yes`; on 127.0.0.1 -- an unsigned repository under trusted=yes, and the lists of a
#       verified fetch kept, then the InRelease re-signed by a key the keyring does not hold, under [trusted=yes
#       signed-by=A]; tree60's installer on the hosts T1 and T3
#   K   d5, the lists-kept forms on 127.0.0.1: InRelease and Release gone (404) after a fetch; an unsigned Release after
#       a signed fetch; the same two with the lists emptied first (the forms the classes hold); tree60's installer with
#       the lists of llvm-toolchain-noble-99 planted (a copy of -22's) and the suite asked (LLVM_VERSION=99)
#   D6  tree60's installer with zz-apt.llvm.org.list of llvm-toolchain-noble-99 left by an earlier run
#   A   arch: i386 added to dpkg, the restricted update of the source with no arch= -- apt's N: line
set -u
cd "$(dirname "$0")/.."
SL=/etc/apt/sources.list.d
URI=https://apt.llvm.org/noble/
S=llvm-toolchain-noble-22
X=$(mktemp -d)
echo "   $(apt-get --version | head -n 1) :: $(. /etc/os-release && echo "${PRETTY_NAME}") :: $(gpg --version | head -n 1)"
echo "   verifier: gpgv $(command -v gpgv || echo none), sqv $(command -v sqv || echo none) :: dpkg architectures: $(dpkg --print-architecture) $(dpkg --print-foreign-architectures | tr '\n' ' ')"
echo "   the installer: $(sha256sum scripts/ci-install-linux-dependencies.sh | cut -c1-16)"
gpg --batch --dearmor < scripts/llvm-snapshot.gpg.key > "$X/pin.gpg"
GNUPGHOME="$X/gnupg"; export GNUPGHOME; mkdir -p "$GNUPGHOME"; chmod 700 "$GNUPGHOME"
G="gpg --batch --pinentry-mode loopback --passphrase="
fpr() { gpg --with-colons --list-keys "$1" | awk -F: '$1 == "fpr" { print $10; exit }'; }
sudo cp /etc/apt/sources.list "$X/sources.list.orig"
sudo install -d -m 0755 /etc/apt/keyrings

clean() {
  sudo rm -f "$SL"/llvm-*.list "$SL"/zz-apt.llvm.org.list "$SL"/apt.llvm.org.list "$SL"/llvm*.sources \
    /usr/share/keyrings/llvm.gpg /etc/apt/keyrings/apt.llvm.org.gpg
  sudo cp "$X/sources.list.orig" /etc/apt/sources.list
  sudo rm -rf /var/lib/apt/lists/apt.llvm.org_*
}
show() {
  local f
  for f in "$SL"/*.list "$SL"/*.sources; do
    [ -f "$f" ] && grep -q 'apt\.llvm\.org' "$f" && echo "     $f: $(grep -v '^ ' "$f" | grep -E 'apt\.llvm\.org|^Types|^Signed|^Trusted' | tr '\n' ' ' | cut -c1-220)"
  done
  return 0
}
raw() {
  echo "   -- raw: $1"
  show
  sudo env LC_ALL=C apt-get update > "$X/u.log" 2>&1
  echo "     update rc=$?"
  grep -E '^(E|W|N|Err):|apt\.llvm\.org|NO_PUBKEY|Conflicting' "$X/u.log" | grep -v 'configured multiple times' | sed 's/^/       | /' | head -n 12
  env LC_ALL=C apt-cache policy clang-22 > "$X/p.log" 2>&1
  echo "     policy rc=$?: $(grep -E '^E:|Candidate|apt\.llvm\.org' "$X/p.log" | tr -s ' ' | tr '\n' ' ' | cut -c1-300)"
}
installer() { # $1 label, [$2 LLVM_VERSION]
  echo "   -- tree60's installer, LLVM_VERSION=${2:-22} --llvm-clang: $1"
  show
  local s; s=$(date +%s)
  LLVM_VERSION=${2:-22} ./scripts/ci-install-linux-dependencies.sh --llvm-clang > "$X/i.log" 2>&1
  echo "     installer rc=$? ($(( $(date +%s) - s )) s); apt_retry lines: $(grep -c '::warning::apt-get update failed\|::error::apt-get update failed' "$X/i.log"); fetch_retry attempts: $(grep -c 'attempt [12]/3' "$X/i.log")"
  grep -E '::(error|warning|notice)::|^(E|W|N):|Conflicting|NO_PUBKEY|not signed|no longer' "$X/i.log" | grep -v 'names apt.llvm.org too' | cut -c1-600 | sed 's/^/       | /' | head -n 16
}

# ------------------------------------------------------------------------------------------------ the local repositories
W=$X/www; PORT=18766; T=llvm-toolchain-noble-22
mkdir -p "$X/lists/partial" "$X/cache/archives/partial" "$X/tparts"
$G --quick-gen-key "lab A <a@invalid>" ed25519 sign never 2>/dev/null
$G --quick-gen-key "lab B <b@invalid>" ed25519 sign never 2>/dev/null
A=$(fpr "lab A"); B=$(fpr "lab B")
gpg --export "$A" > "$X/keyA.gpg"; gpg --export "$B" > "$X/keyB.gpg"; cp "$X/keyA.gpg" "$X/tparts/keyA.gpg"
echo "   key A $A, key B $B"
packages() { printf 'Package: clang-22\nVersion: %s\nArchitecture: amd64\nMaintainer: lab <lab@invalid>\nFilename: pool/main/c/clang-22.deb\nSize: 100\nSHA256: %s\nDescription: lab\n' \
  "$1" "$(printf '0%.0s' $(seq 1 64))"; }
# $1 dir under www, $2 the key that signs (none: unsigned, a Release alone)
repo() {
  local d="$W/$1/dists/$T" p
  mkdir -p "$d/main/binary-amd64"
  rm -f "$d/InRelease" "$d/Release.gpg"
  p="$d/main/binary-amd64/Packages"; packages '1:22.1.8~++lab' > "$p"
  { echo "Origin: apt.llvm.org"; echo "Label: apt.llvm.org"; echo "Suite: $T"; echo "Codename: $T"; echo "Date: $(date -Ru)"
    echo "Architectures: amd64"; echo "Components: main"; echo "SHA256:"
    echo " $(sha256sum < "$p" | cut -d' ' -f1) $(stat -c %s "$p") main/binary-amd64/Packages"; } > "$d/Release"
  if [ "$2" != none ]; then
    gpg --batch --yes --local-user "$2" --clearsign -o "$d/InRelease" "$d/Release" 2>/dev/null
    gpg --batch --yes --local-user "$2" --armor --detach-sign -o "$d/Release.gpg" "$d/Release" 2>/dev/null
  fi
  return 0; }
repo signed "$A"
repo unsigned none
python3 scratch/apt_lab_server.py "$W" $PORT > "$X/server.log" 2>&1 &
SRV=$!
sleep 1
L="http://127.0.0.1:$PORT"
AO="-o Dir::State::Lists=$X/lists -o Dir::Cache=$X/cache -o APT::Get::List-Cleanup=0 -o Debug::NoLocking=1"
AO="$AO -o Dir::Etc::trusted=$X/no-trusted.gpg -o Dir::Etc::trustedparts=$X/tparts -o Acquire::Retries=0"
# $1 label, $2 the sources.list.d directory to read (sourcelist empty), [$3 keep: the lists are not emptied first]
parts() {
  [ -n "${3:-}" ] || { rm -rf "$X/lists"; mkdir -p "$X/lists/partial"; }
  : > "$X/empty.list"
  local out rc; out=$(timeout 120 env LC_ALL=C apt-get $AO -o Dir::Etc::sourcelist="$X/empty.list" -o Dir::Etc::sourceparts="$2" update 2>&1); rc=$?
  echo "   -- $1: apt-get update rc=$rc"
  for f in "$2"/* "$2"/.[!.]*; do [ -f "$f" ] && echo "     $(printf '%q' "${f##*/}"): $(tr '\n' '|' < "$f" | cut -c1-200)"; done
  echo "$out" | grep -vE '^(Reading package lists|Building dependency tree|Reading state information)' | sed 's/^/       | /' | head -n 16; }
# $1 label, $2 the source line or stanza file content, [$3 keep]
one() {
  [ -n "${3:-}" ] || { rm -rf "$X/lists"; mkdir -p "$X/lists/partial"; }
  echo "$2" > "$X/one.list"
  local out rc; out=$(timeout 120 env LC_ALL=C apt-get $AO -o Dir::Etc::sourcelist="$X/one.list" -o Dir::Etc::sourceparts=- update 2>&1); rc=$?
  echo "   -- $1: apt-get update rc=$rc :: $2"
  echo "$out" | grep -vE '^(Reading package lists|Building dependency tree|Reading state information)' | sed 's/^/       | /' | head -n 14; }

echo
echo "=== E: Enabled: <v> in a deb822 stanza (d3)"
i=0
for v in no No NO false False FALSE off Off 0 disable Disable without Without 00 +0 -0 0x0 yes true on 1 enable with junk no-thanks 2 ''; do
  i=$((i + 1)); d="$X/e$i"; mkdir -p "$d"
  printf 'Types: deb\nURIs: %s/signed/\nSuites: %s\nComponents: main\nSigned-By: %s\nEnabled: %s\n' "$L" "$T" "$X/keyA.gpg" "$v" > "$d/e.sources"
  out=$(timeout 60 env LC_ALL=C apt-get $AO -o Dir::Etc::sourcelist="$X/empty.list" -o Dir::Etc::sourceparts="$d" update 2>&1); rc=$?
  : > "$X/empty.list"
  echo "   Enabled: '$v' -> rc=$rc, fetched: $(echo "$out" | grep -cE '^(Get|Hit):[0-9]+ .*signed'), $(echo "$out" | grep -E '^(E|W):' | head -n 2 | tr '\n' ' ' | cut -c1-200)"
  rm -rf "$X/lists"; mkdir -p "$X/lists/partial"
done

echo
echo "=== N: which file names of a sources.list.d apt reads (d3)"
d="$X/names"; mkdir -p "$d"; n=0
for name in ok_name-1:2.list llvm+22.list 'llvm 22.list' 'llvm~22.list' 'llvm@22.list' 'llvm,22.list' 'llvm=22.list' .hidden.list UPPER.LIST 'cafe-é.list' ok.sources 'sp ace.sources'; do
  n=$((n + 1)); ln -sfn "$W/signed" "$W/n$n"
  case "$name" in
    *.sources) printf 'Types: deb\nURIs: %s/n%s/\nSuites: %s\nComponents: main\nSigned-By: %s\n' "$L" "$n" "$T" "$X/keyA.gpg" > "$d/$name" ;;
    *) echo "deb [signed-by=$X/keyA.gpg] $L/n$n/ $T main" > "$d/$name" ;;
  esac
  echo "   n$n <- $(printf '%q' "$name")"
done
parts "the names" "$d"

echo
echo "=== S: Signed-By forms (d3)"
one "signed-by=<key A's fingerprint> (A in trustedparts)" "deb [signed-by=$A] $L/signed/ $T main"
one "signed-by=<key B's path>,<key A's path>" "deb [signed-by=$X/keyB.gpg,$X/keyA.gpg] $L/signed/ $T main"
d="$X/s822"; mkdir -p "$d"
printf 'Types: deb\nURIs: %s/signed/\nSuites: %s\nComponents: main\nSigned-By:\n %s\n' "$L" "$T" "$X/keyA.gpg" > "$d/c.sources"
parts "deb822, the path on a continuation line" "$d"
printf 'Types: deb\nURIs: %s/signed/\nSuites: %s\nComponents: main\nSigned-By: %s\n' "$L" "$T" "$A" > "$d/c.sources"
parts "deb822, a fingerprint" "$d"

echo
echo "=== T: trusted=yes (d4), 127.0.0.1"
one "an unsigned repository, no option" "deb $L/unsigned/ $T main"
one "an unsigned repository, [trusted=yes]" "deb [trusted=yes] $L/unsigned/ $T main"
repo resigned "$A"
one "first: signed by A, [trusted=yes signed-by=A] (the lists arrive)" "deb [trusted=yes signed-by=$X/keyA.gpg] $L/resigned/ $T main"
sleep 1; repo resigned "$B"
one "then re-signed by B, [trusted=yes signed-by=A], the lists kept" "deb [trusted=yes signed-by=$X/keyA.gpg] $L/resigned/ $T main" keep
echo "     lists of it now: $(ls "$X/lists" | grep -c resigned); its Packages: $(cat "$X/lists/"*resigned*Packages 2>/dev/null | grep -c Version)"
repo resigned "$A"; one "again signed by A (lists emptied)" "deb [signed-by=$X/keyA.gpg] $L/resigned/ $T main"
sleep 1; repo resigned none
one "then the same repository unsigned (Release alone), [trusted=yes signed-by=A], the lists kept" "deb [trusted=yes signed-by=$X/keyA.gpg] $L/resigned/ $T main" keep

echo
echo "=== K: the lists-kept forms (d5), 127.0.0.1"
repo kept "$A"
one "K0: the fetch (the lists arrive)" "deb [signed-by=$X/keyA.gpg] $L/kept/ $T main"
mv "$W/kept" "$W/kept.gone"
one "K1: InRelease and Release gone (404), the lists kept" "deb [signed-by=$X/keyA.gpg] $L/kept/ $T main" keep
one "K1': the same, the lists emptied" "deb [signed-by=$X/keyA.gpg] $L/kept/ $T main"
mv "$W/kept.gone" "$W/kept"; repo kept "$A"
one "K2a: the fetch again" "deb [signed-by=$X/keyA.gpg] $L/kept/ $T main"
sleep 1; repo kept none
one "K2: an unsigned Release (no InRelease, no Release.gpg), the lists kept" "deb [signed-by=$X/keyA.gpg] $L/kept/ $T main" keep
one "K2': the same, the lists emptied" "deb [signed-by=$X/keyA.gpg] $L/kept/ $T main"
kill $SRV 2>/dev/null; wait $SRV 2>/dev/null

echo
echo "=== T: trusted=yes (d4), apt.llvm.org, the host's own update"
clean
raw "T0: nothing of the source (the base)"
echo "deb [trusted=yes] ${URI} ${S} main" | sudo tee "$SL/llvm-22.list" > /dev/null
raw "T1: llvm-22.list [trusted=yes], no key anywhere"
installer "T1"
clean
echo "deb [trusted=yes] ${URI} ${S} main" | sudo tee "$SL/llvm-22.list" > /dev/null
sudo install -m 0644 "$X/pin.gpg" /etc/apt/keyrings/apt.llvm.org.gpg
echo "deb [signed-by=/etc/apt/keyrings/apt.llvm.org.gpg] ${URI} ${S} main" | sudo tee "$SL/zz-apt.llvm.org.list" > /dev/null
raw "T2: T1 beside zz-apt.llvm.org.list (signed-by the pin)"
sudo mv "$SL/zz-apt.llvm.org.list" "$SL/apt.llvm.org.list"
raw "T2': the same, the script's entry read first (apt.llvm.org.list)"
clean
sudo install -m 0644 "$X/pin.gpg" /usr/share/keyrings/llvm.gpg
echo "deb [trusted=yes signed-by=/usr/share/keyrings/llvm.gpg] ${URI} ${S} main" | sudo tee "$SL/llvm-22.list" > /dev/null
raw "T3: llvm-22.list [trusted=yes signed-by=<a keyring of the pin>]"
installer "T3"
clean
sudo install -m 0644 "$X/pin.gpg" /usr/share/keyrings/llvm.gpg
printf 'Types: deb\nURIs: %s\nSuites: %s\nComponents: main\nSigned-By: /usr/share/keyrings/llvm.gpg\nTrusted: yes\n' "$URI" "$S" | sudo tee "$SL/llvm.sources" > /dev/null
raw "T4: llvm.sources Trusted: yes, Signed-By a keyring of the pin"
installer "T4"
clean

echo
echo "=== K5: tree60's installer, the lists of llvm-toolchain-noble-99 there (a copy of -22's), the suite asked"
sudo install -m 0644 "$X/pin.gpg" /etc/apt/keyrings/apt.llvm.org.gpg
echo "deb [signed-by=/etc/apt/keyrings/apt.llvm.org.gpg] ${URI} ${S} main" > "$X/k5.list"
sudo env LC_ALL=C apt-get update -o Dir::Etc::sourcelist="$X/k5.list" -o Dir::Etc::sourceparts=- -o APT::Get::List-Cleanup=0 > /dev/null 2>&1
for f in /var/lib/apt/lists/apt.llvm.org_noble_dists_llvm-toolchain-noble-22_*; do
  sudo cp "$f" "${f/noble-22_/noble-99_}"
done
echo "   planted: $(ls /var/lib/apt/lists/ | grep -c 'noble-99_') files of -99"
echo "deb [signed-by=/etc/apt/keyrings/apt.llvm.org.gpg] ${URI} llvm-toolchain-noble-99 main" > "$X/k5b.list"
out=$(sudo env LC_ALL=C apt-get update -o Dir::Etc::sourcelist="$X/k5b.list" -o Dir::Etc::sourceparts=- -o APT::Get::List-Cleanup=0 2>&1); echo "   -- apt alone, -99 with its lists there: rc=$?"; echo "$out" | grep -E '^(E|W|Err|Ign|Get|Hit)' | sed 's/^/       | /' | head -n 8
for f in /var/lib/apt/lists/apt.llvm.org_noble_dists_llvm-toolchain-noble-22_*; do sudo cp "$f" "${f/noble-22_/noble-99_}"; done
sudo rm -f /etc/apt/keyrings/apt.llvm.org.gpg
# a host's entry of -99: fetched before the general update, whose List-Cleanup would remove the planted lists of a
# suite no source names
sudo install -m 0644 "$X/pin.gpg" /usr/share/keyrings/llvm.gpg
echo "deb [signed-by=/usr/share/keyrings/llvm.gpg] ${URI} llvm-toolchain-noble-99 main" | sudo tee "$SL/llvm-99.list" > /dev/null
echo "   planted again: $(ls /var/lib/apt/lists/ | grep -c 'noble-99_') files of -99"
installer "the host's entry of -99 (signed-by a keyring of the pin), its lists planted" 99
clean

echo
echo "=== D6: tree60's installer, zz-apt.llvm.org.list of llvm-toolchain-noble-99 left by an earlier run"
sudo install -m 0644 "$X/pin.gpg" /etc/apt/keyrings/apt.llvm.org.gpg
echo "deb [signed-by=/etc/apt/keyrings/apt.llvm.org.gpg] ${URI} llvm-toolchain-noble-99 main" | sudo tee "$SL/zz-apt.llvm.org.list" > /dev/null
installer "zz-apt.llvm.org.list of -99 there, LLVM_VERSION=99" 99
clean

echo
echo "=== A: arch -- i386 added, the restricted update of the source with no arch="
sudo dpkg --add-architecture i386
sudo install -m 0644 "$X/pin.gpg" /etc/apt/keyrings/apt.llvm.org.gpg
echo "deb [signed-by=/etc/apt/keyrings/apt.llvm.org.gpg] ${URI} ${S} main" > "$X/a.list"
out=$(sudo env LC_ALL=C apt-get update -o Dir::Etc::sourcelist="$X/a.list" -o Dir::Etc::sourceparts=- -o APT::Get::List-Cleanup=0 2>&1); echo "   -- no arch=: rc=$?"; echo "$out" | grep -vE '^(Reading|Building)' | sed 's/^/       | /' | head -n 10
echo "deb [arch=amd64 signed-by=/etc/apt/keyrings/apt.llvm.org.gpg] ${URI} ${S} main" > "$X/a.list"
out=$(sudo env LC_ALL=C apt-get update -o Dir::Etc::sourcelist="$X/a.list" -o Dir::Etc::sourceparts=- -o APT::Get::List-Cleanup=0 2>&1); echo "   -- arch=amd64: rc=$?"; echo "$out" | grep -vE '^(Reading|Building)' | sed 's/^/       | /' | head -n 10
sudo dpkg --remove-architecture i386
clean
gpgconf --kill gpg-agent 2>/dev/null
sudo rm -rf "$X"
echo
echo "=== done"
