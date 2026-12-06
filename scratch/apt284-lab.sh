#!/usr/bin/env bash
# QB-1283 round 60, a scratch lab (not for merge) on the hosted ubuntu-24.04 (apt 2.8.4, the io runners' release):
# what apt 2.8.4 does for the questions review 59 and the round-60 plan leave open, measured BEFORE the installer is
# changed -- the installer here is tree59's (the probe-59 qb commit's). Every line is indented: the runner turns none
# of it into an annotation of this job.
#   M3  a keyring apt's verifier must read: in a 0700 mktemp directory of the runner user (where tree59 writes an inline
#       key), the same directory 0755, a root-owned 0755 directory with the key 0644 -- whether _apt reads each -- and
#       tree59's installer on a host whose .sources stanza holds the pinned key inline (the reuse end to end).
#   M4  the host's entry with no signed-by, the pin NOT among the global keys: alone, then beside the script's entry
#       named to sort AFTER it (zz-apt.llvm.org.list: is the pair read, and does the pin verify the source?), sorting
#       BEFORE it (the conflict), the host's entry in sources.list (read first) beside the script's sorting first,
#       llvm.sh's archive_uri-... layout, a deb822 file of the host's, and one whose name sorts after the script's
#       (whether .list and .sources are read in one name order).
#   D7  deb-src: the host's deb-src entry of the suite signed-by K beside the script's deb entry signed-by K' (the same
#       key, another file) -- does apt's Signed-By conflict span deb and deb-src? --, beside deb signed-by K itself,
#       deb-src with no signed-by beside deb signed-by in both orders; tree59's installer on a deb-src-only host.
#   D4  apt 2.8.4's lines for the classes the shipped stubs give in apt 3.0's words: signed repositories served on
#       127.0.0.1 by scratch/apt_lab_server.py, apt-get update of ONE source the installer's way, as the runner user
#       with a scratch state (round 59's apt 3.0 lab, case for case), plus 500 / 503 without a body and the InRelease
#       404 with the Release fallback answered 403 / 500 / 503.
#   D6  the lists of a source already there, then an InRelease signed by a key the keyring does not hold (a W: only?
#       the exit?); gpg's colon fields of an expired and of a revoked key (--show-keys).
set -u
cd "$(dirname "$0")/.."
SL=/etc/apt/sources.list.d
URI=https://apt.llvm.org/noble/
S=llvm-toolchain-noble-22
X=$(mktemp -d)
echo "   $(apt-get --version | head -n 1) :: $(. /etc/os-release && echo "${PRETTY_NAME}") :: $(gpg --version | head -n 1)"
echo "   verifier: gpgv $(command -v gpgv || echo none), sqv $(command -v sqv || echo none) :: $(id _apt 2>&1)"
gpg --batch --dearmor < scripts/llvm-snapshot.gpg.key > "$X/pin.gpg"
GNUPGHOME="$X/gnupg"; export GNUPGHOME; mkdir -p "$GNUPGHOME"; chmod 700 "$GNUPGHOME"
G="gpg --batch --pinentry-mode loopback --passphrase="
fpr() { gpg --with-colons --list-keys "$1" | awk -F: '$1 == "fpr" { print $10; exit }'; }
echo "   pin: $(gpg --show-keys --with-colons "$X/pin.gpg" | awk -F: '$1 == "fpr" { print $10; exit }')"
sudo cp /etc/apt/sources.list "$X/sources.list.orig"
sudo install -d -m 0755 /etc/apt/keyrings

clean() {
  sudo rm -f "$SL"/llvm-*.list "$SL"/apt.llvm.org.list "$SL"/zz-apt.llvm.org.list "$SL"/archive_uri-https_apt_llvm_org_* \
    "$SL"/llvm*.sources "$SL"/aa-host.sources "$SL"/zzz-host.sources /etc/apt/trusted.gpg.d/llvm-snapshot.gpg \
    /usr/share/keyrings/llvm.gpg /etc/apt/keyrings/apt.llvm.org.gpg /etc/apt/keyrings/pin-copy.gpg
  sudo cp "$X/sources.list.orig" /etc/apt/sources.list
  sudo rm -rf /var/lib/apt/lists/apt.llvm.org_*
}
show() {
  local f
  for f in /etc/apt/sources.list "$SL"/*.list "$SL"/*.sources; do
    [ -f "$f" ] && grep -q 'apt\.llvm\.org' "$f" && echo "     $f: $(grep -v '^#' "$f" | grep -E 'apt\.llvm\.org|^Types|^Signed' | tr '\n' ' ' | cut -c1-200)"
  done
  return 0
}
# the host's own update of every source, then apt-cache policy: their exits and every line about the suite
raw() {
  echo "   -- $1"
  show
  sudo env LC_ALL=C apt-get update > "$X/u.log" 2>&1
  echo "     update rc=$?"
  grep -E '^(E|W|Err):|apt\.llvm\.org|NO_PUBKEY|EXPKEYSIG|Conflicting' "$X/u.log" | grep -v 'configured multiple times' | sed 's/^/       | /' | head -n 12
  echo "       ($(grep -c 'configured multiple times' "$X/u.log") 'configured multiple times' lines)"
  env LC_ALL=C apt-cache policy clang-22 > "$X/p.log" 2>&1
  echo "     policy rc=$?: $(grep -E '^E:|Candidate|apt\.llvm\.org' "$X/p.log" | tr -s ' ' | tr '\n' ' ' | cut -c1-300)"
}
# apt-get update of one list as root (the installer's way), its exit and lines
one() {
  echo "   -- $1"
  echo "     list: $(cat "$2")"
  sudo env LC_ALL=C apt-get update -o Dir::Etc::sourcelist="$2" -o Dir::Etc::sourceparts=- -o APT::Get::List-Cleanup=0 > "$X/o.log" 2>&1
  echo "     update rc=$?"
  grep -vE '^(Reading package lists|Building dependency tree|Reading state information)' "$X/o.log" | sed 's/^/       | /' | head -n 14
}
installer() {
  echo "   -- tree59's installer: LLVM_VERSION=22 --llvm-clang ($1)"
  show
  LLVM_VERSION=22 ./scripts/ci-install-linux-dependencies.sh --llvm-clang > "$X/i.log" 2>&1
  echo "     installer rc=$?"
  grep -E '::(error|warning|notice)::|^(E|W):|Conflicting|NO_PUBKEY|not signed|keyring|_apt' "$X/i.log" | sed 's/^/       | /' | head -n 16
}

echo
echo "=== M3: the keyring's directory and apt's verifier"
clean
d=$(mktemp -d); cp scripts/llvm-snapshot.gpg.key "$d/k.asc"
echo "deb [signed-by=$d/k.asc] ${URI} ${S} main" > "$d/l.list"
echo "   $(stat -c '%a %U:%G %n' "$d" "$d/k.asc" | tr '\n' ' ') :: _apt reads the key: $(sudo -u _apt test -r "$d/k.asc" && echo yes || echo no)"
one "a 0700 mktemp directory of the runner user, the key .asc in it (tree59's inline key)" "$d/l.list"
chmod 755 "$d"; sudo rm -rf /var/lib/apt/lists/apt.llvm.org_*
echo "   $(stat -c '%a %U:%G %n' "$d") :: _apt reads the key: $(sudo -u _apt test -r "$d/k.asc" && echo yes || echo no)"
one "the same directory 0755" "$d/l.list"
kd=$(sudo mktemp -d); sudo chmod 0755 "$kd"; sudo install -m 0644 scripts/llvm-snapshot.gpg.key "$kd/k.asc"
sudo rm -rf /var/lib/apt/lists/apt.llvm.org_*
echo "deb [signed-by=$kd/k.asc] ${URI} ${S} main" > "$d/l2.list"
echo "   $(stat -c '%a %U:%G %n' "$kd" "$kd/k.asc" | tr '\n' ' ') :: _apt reads the key: $(sudo -u _apt test -r "$kd/k.asc" && echo yes || echo no)"
one "a root-owned 0755 directory (sudo mktemp -d, chmod 0755), the key 0644" "$d/l2.list"
sudo rm -rf "$kd"
clean
{ printf 'Types: deb\nURIs: %s\nSuites: %s\nComponents: main\nSigned-By:\n' "$URI" "$S"
  sed 's/^$/./; s/^/ /' scripts/llvm-snapshot.gpg.key; } | sudo tee "$SL/llvm-inline.sources" > /dev/null
raw "a .sources stanza of the suite whose Signed-By holds the pinned key itself: apt alone"
installer "the same host: tree59 reuses it through a copy whose keyring is in its 0700 scratch directory"

echo
echo "=== M4: the host's entry with no signed-by, the pin NOT among the global keys"
clean
sudo install -m 0644 "$X/pin.gpg" /etc/apt/keyrings/apt.llvm.org.gpg
echo "deb ${URI} ${S} main" | sudo tee "$SL/llvm-22.list" > /dev/null
raw "the host's entry alone (llvm-22.list): verified by the global keys, which do not hold the pin"
echo "deb [signed-by=/etc/apt/keyrings/apt.llvm.org.gpg] ${URI} ${S} main" | sudo tee "$SL/zz-apt.llvm.org.list" > /dev/null
raw "beside it the script's entry named to sort AFTER it (zz-apt.llvm.org.list)"
sudo mv "$SL/zz-apt.llvm.org.list" "$SL/apt.llvm.org.list"
raw "the script's entry sorting BEFORE it (apt.llvm.org.list, tree59's name)"
sudo rm -f "$SL/llvm-22.list"
echo "deb ${URI} ${S} main" | sudo tee -a /etc/apt/sources.list > /dev/null
raw "the host's entry in sources.list (read first), the script's apt.llvm.org.list"
sudo cp "$X/sources.list.orig" /etc/apt/sources.list
sudo mv "$SL/apt.llvm.org.list" "$SL/zz-apt.llvm.org.list"
echo "deb ${URI} ${S} main" | sudo tee "$SL/archive_uri-https_apt_llvm_org_noble_-noble.list" > /dev/null
raw "llvm.sh's layout (archive_uri-https_apt_llvm_org_noble_-noble.list) beside zz-apt.llvm.org.list"
sudo rm -f "$SL/archive_uri-https_apt_llvm_org_noble_-noble.list"
printf 'Types: deb\nURIs: %s\nSuites: %s\nComponents: main\n' "$URI" "$S" | sudo tee "$SL/llvm.sources" > /dev/null
raw "a deb822 llvm.sources without Signed-By beside zz-apt.llvm.org.list"
sudo mv "$SL/llvm.sources" "$SL/zzz-host.sources"
raw "the same as zzz-host.sources (its name after zz-apt.llvm.org.list: one name order over .list and .sources?)"
sudo mv "$SL/zzz-host.sources" "$SL/aa-host.sources"
sudo mv "$SL/zz-apt.llvm.org.list" "$SL/apt.llvm.org.list"
raw "aa-host.sources beside apt.llvm.org.list (both names before; .sources first if the order is by kind)"

echo
echo "=== D7: deb-src"
clean
sudo install -m 0644 "$X/pin.gpg" /usr/share/keyrings/llvm.gpg
sudo install -m 0644 "$X/pin.gpg" /etc/apt/keyrings/apt.llvm.org.gpg
echo "deb-src [signed-by=/usr/share/keyrings/llvm.gpg] ${URI} ${S} main" | sudo tee "$SL/llvm-22.list" > /dev/null
echo "deb [signed-by=/etc/apt/keyrings/apt.llvm.org.gpg] ${URI} ${S} main" | sudo tee "$SL/zz-apt.llvm.org.list" > /dev/null
raw "deb-src signed-by K (llvm-22.list) beside deb signed-by K', the same key in another file (zz-)"
echo "deb-src [signed-by=/etc/apt/keyrings/apt.llvm.org.gpg] ${URI} ${S} main" | sudo tee "$SL/llvm-22.list" > /dev/null
raw "deb-src signed-by K beside deb signed-by K itself"
echo "deb-src ${URI} ${S} main" | sudo tee "$SL/llvm-22.list" > /dev/null
raw "deb-src with no signed-by (llvm-22.list) beside deb signed-by (zz-, after it)"
sudo mv "$SL/zz-apt.llvm.org.list" "$SL/apt.llvm.org.list"
raw "deb-src with no signed-by beside deb signed-by sorting BEFORE it (apt.llvm.org.list)"
clean
sudo install -m 0644 "$X/pin.gpg" /usr/share/keyrings/llvm.gpg
echo "deb-src [signed-by=/usr/share/keyrings/llvm.gpg] ${URI} ${S} main" | sudo tee "$SL/llvm-22.list" > /dev/null
installer "a host that lists the suite deb-src only, signed-by a keyring of the pin"

echo
echo "=== D6: gpg's colon fields (--show-keys) of an expired and a revoked key"
$G --faked-system-time 20200101T000000 --quick-gen-key "lab E <e@invalid>" ed25519 sign 1d 2>/dev/null
$G --quick-gen-key "lab R <r@invalid>" ed25519 sign never 2>/dev/null
EX=$(fpr "lab E"); RV=$(fpr "lab R")
sed 's/^:-----BEGIN/-----BEGIN/' "$GNUPGHOME/openpgp-revocs.d/$RV.rev" > "$X/rev.asc"
gpg --batch --export "$EX" > "$X/expired.gpg"
gpg --batch --import "$X/rev.asc" 2> /dev/null; gpg --batch --export "$RV" > "$X/revoked.gpg"
H=$(mktemp -d)
for k in expired revoked; do
  echo "   $k: $(GNUPGHOME="$H" gpg --batch --with-colons --show-keys "$X/$k.gpg" 2>/dev/null | grep -E '^(pub|fpr)' | tr '\n' ' ')"
done
echo "   the vendored key: $(GNUPGHOME="$H" gpg --batch --with-colons --show-keys scripts/llvm-snapshot.gpg.key 2>/dev/null | grep -E '^(pub|fpr|sub)' | tr '\n' ' ')"
rm -rf "$H"
clean

echo
echo "=== D4 + D6: signed repositories on 127.0.0.1, apt-get update of one source as the runner user"
W=$X/www; PORT=18766; T=llvm-toolchain-noble-22
mkdir -p "$X/lists/partial" "$X/cache/archives/partial"
$G --quick-gen-key "lab A <a@invalid>" ed25519 sign never 2>/dev/null
$G --quick-gen-key "lab B <b@invalid>" ed25519 sign never 2>/dev/null
A=$(fpr "lab A"); B=$(fpr "lab B")
gpg --export "$A" > "$X/keyA.gpg"; gpg --export "$B" > "$X/keyB.gpg"
packages() { printf 'Package: clang-22\nVersion: %s\nArchitecture: amd64\nMaintainer: lab <lab@invalid>\nFilename: pool/main/c/clang-22.deb\nSize: 100\nSHA256: %s\nDescription: lab\n' \
  "$1" "$(printf '0%.0s' $(seq 1 64))"; }
# $1 dir under www, $2 the key that signs, $3 the Release's Date, [$4 faked time for gpg]
repo() {
  local d="$W/$1/dists/$T" p
  mkdir -p "$d/main/binary-amd64"
  p="$d/main/binary-amd64/Packages"; packages '1:22.1.8~++lab' > "$p"
  { echo "Origin: apt.llvm.org"; echo "Label: apt.llvm.org"; echo "Suite: $T"; echo "Codename: $T"; echo "Date: $3"
    echo "Architectures: amd64"; echo "Components: main"; echo "SHA256:"
    echo " $(sha256sum < "$p" | cut -d' ' -f1) $(stat -c %s "$p") main/binary-amd64/Packages"; } > "$d/Release"
  gpg --batch ${4:+--faked-system-time $4} --yes --local-user "$2" --clearsign -o "$d/InRelease" "$d/Release" 2>/dev/null
  gpg --batch ${4:+--faked-system-time $4} --yes --local-user "$2" --armor --detach-sign -o "$d/Release.gpg" "$d/Release" 2>/dev/null
  return 0; }
NOW=$(date -Ru)
repo signed "$A" "$NOW"
repo otherkey "$B" "$NOW"
repo expired "$EX" "$NOW" 20200101T120000
repo future "$A" "$(date -Ru -d '+3 hours')"
repo sizemismatch "$A" "$NOW"; packages '1:22.1.8~++lab-longer' > "$W/sizemismatch/dists/$T/main/binary-amd64/Packages"
repo hashmismatch "$A" "$NOW"; sed -i 's/Description: lab/Description: lbb/' "$W/hashmismatch/dists/$T/main/binary-amd64/Packages"
repo nopackages "$A" "$NOW"; rm "$W/nopackages/dists/$T/main/binary-amd64/Packages"
repo resigned "$A" "$NOW"
python3 scratch/apt_lab_server.py "$W" $PORT > "$X/server.log" 2>&1 &
SRV=$!
sleep 1
AO="-o Dir::State::Lists=$X/lists -o Dir::Cache=$X/cache -o Dir::Etc::sourceparts=- -o APT::Get::List-Cleanup=0"
# $1 label, $2 the source line, [$3 extra options], [$4 keep: the lists are not emptied first]
update() {
  [ -n "${4:-}" ] || { rm -rf "$X/lists"; mkdir -p "$X/lists/partial"; }
  echo "$2" > "$X/one.list"
  local s out rc; s=$(date +%s.%N)
  out=$(timeout 180 env LC_ALL=C apt-get $AO ${3:--o Debug::NoLocking=1} -o Dir::Etc::sourcelist="$X/one.list" -o Acquire::Retries=3 -o Acquire::http::Timeout=10 update 2>&1); rc=$?
  echo "   -- $1: apt-get update rc=$rc ($(awk -v a="$s" -v b="$(date +%s.%N)" 'BEGIN { printf "%.1f", b - a }') s) :: $2"
  echo "$out" | grep -vE '^(Reading package lists|Building dependency tree|Reading state information)' | sed 's/^/       | /'; }
L="http://127.0.0.1:$PORT"
update "signed by the keyring's key (answered)" "deb [signed-by=$X/keyA.gpg] $L/signed/ $T main"
update "signed by another key (the keyring does not hold it)" "deb [signed-by=$X/keyA.gpg] $L/otherkey/ $T main"
update "signed by an expired key the keyring holds" "deb [signed-by=$X/expired.gpg] $L/expired/ $T main"
update "a Release dated three hours ahead" "deb [signed-by=$X/keyA.gpg] $L/future/ $T main"
update "the index's size not the Release's (a publish under way)" "deb [signed-by=$X/keyA.gpg] $L/sizemismatch/ $T main"
update "the index's hash not the Release's (same size)" "deb [signed-by=$X/keyA.gpg] $L/hashmismatch/ $T main"
update "the index missing (404 on Packages, the Release naming it)" "deb [signed-by=$X/keyA.gpg] $L/nopackages/ $T main"
for c in 500 502 503 504 408 429 403 401 404; do
  update "status $c WITH a body" "deb [signed-by=$X/keyA.gpg] $L/body-$c/signed/ $T main"; done
for c in 500 503 408 429 401 403; do
  update "status $c without a body" "deb [signed-by=$X/keyA.gpg] $L/status-$c/signed/ $T main"; done
for c in 403 500 503; do
  update "the InRelease 404, the Release fallback answered $c" "deb [signed-by=$X/keyA.gpg] $L/split-$c/signed/ $T main"; done
update "the InRelease 404, the Release and Release.gpg there (the fallback answered)" "deb [signed-by=$X/keyA.gpg] $L/split-200/signed/ $T main"
rm -rf "$X/lists"; mkdir -p "$X/lists/partial"; : > "$X/lists/lock"
python3 scratch/hold_lock.py "$X/lists/lock" 60 > "$X/hold.out" 2>&1 &
HOLD=$!
sleep 1
echo "   the lists lock: $(cat "$X/hold.out") by pid $HOLD"
update "the lists lock held by another process (DPkg::Lock::Timeout=3)" "deb [signed-by=$X/keyA.gpg] $L/signed/ $T main" "-o DPkg::Lock::Timeout=3"
kill $HOLD 2>/dev/null; wait $HOLD 2>/dev/null
echo "   == D6: the lists there, then the InRelease signed by a key the keyring does not hold"
update "first: signed by A, keyring A (the lists arrive)" "deb [signed-by=$X/keyA.gpg] $L/resigned/ $T main"
echo "     lists: $(ls "$X/lists" | grep -c resigned) files of the source"
sleep 2
repo resigned "$B" "$(date -Ru)"
update "then: the same source re-signed by B (a later Date), keyring A, the lists kept" "deb [signed-by=$X/keyA.gpg] $L/resigned/ $T main" "" keep
echo "     lists: $(ls "$X/lists" | grep -c resigned) files of the source"
update "then again, the lists kept (an unchanged InRelease)" "deb [signed-by=$X/keyA.gpg] $L/resigned/ $T main" "" keep
kill $SRV 2>/dev/null; wait $SRV 2>/dev/null
echo "   == the server's requests of the fallback cases"
grep -E 'split-' "$W/requests.log" | sed 's/^/       | /' | head -n 24
gpgconf --kill gpg-agent 2>/dev/null
clean
sudo rm -rf "$X"
echo
echo "=== done"
