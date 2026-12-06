#!/usr/bin/env bash
# QB-1283 round 62, a scratch lab (not for merge) on the hosted ubuntu-24.04 (apt 2.8.4, the io runners' release):
# what apt 2.8.4 does for the questions review 61 and the round-62 plan leave open, measured BEFORE the installer is
# changed -- the installer here is tree61's (int7 before round 62's first edit of it). Every line is indented: the
# runner turns none of it into an annotation of this job.
#   M   m3, the URI's spelling on apt.llvm.org (the host's own update, the script's entry zz-apt.llvm.org.list signed-by
#       the pin beside the host's): http:// [trusted=yes], http:// signed-by the pin, https://APT.LLVM.ORG/,
#       https://apt.llvm.org:443/ and no trailing slash, each signed-by another key -- one source to apt (a conflict) or
#       two (each fetched, the policy listing which), and the URL apt-get would download clang-22 from
#   T   d3, trusted=no: the host's [trusted=no] beside the script's entry with no trusted= (a Trusted conflict?) and
#       beside one that carries trusted=no too; a deb822 `Trusted: no` the same; tree61's installer on the first (red)
#   B   d4, on 127.0.0.1: an empty value -- one-line [trusted=], [signed-by=], [arch=] (the whole file refused?), deb822
#       `Trusted:` empty beside a one-line entry of the same source (TRI_NO, or the field dropped?), `Trusted: no` the
#       control; `0b0` / `0b1` for Enabled: and trusted=
#   I   d5, on 127.0.0.1: allow-insecure=, allow-downgrade-to-insecure=, allow-weak= in both forms -- read by apt 2.8.4?
#       (an unsigned repository; a signed fetch then an unsigned Release, the lists kept; a SHA1 signature)
#   U   d7, on 127.0.0.1: InRelease 404, Release 200, Release.gpg answered 503 (no body), 503 with a body, 404 -- the
#       lists emptied and kept
#   R   m3's red: tree61's installer with `deb [trusted=yes] http://apt.llvm.org/noble/ <suite> main` in other.list
set -u
cd "$(dirname "$0")/.."
SL=/etc/apt/sources.list.d
URI=https://apt.llvm.org/noble/
S=llvm-toolchain-noble-22
X=$(mktemp -d)
echo "   $(apt-get --version | head -n 1) :: $(. /etc/os-release && echo "${PRETTY_NAME}") :: $(gpg --version | head -n 1)"
echo "   verifier: gpgv $(command -v gpgv || echo none), sqv $(command -v sqv || echo none) :: glibc $(ldd --version | head -n 1 | awk '{ print $NF }')"
echo "   the installer: $(sha256sum scripts/ci-install-linux-dependencies.sh | cut -c1-16)"
gpg --batch --dearmor < scripts/llvm-snapshot.gpg.key > "$X/pin.gpg"
GNUPGHOME="$X/gnupg"; export GNUPGHOME; mkdir -p "$GNUPGHOME"; chmod 700 "$GNUPGHOME"
G="gpg --batch --pinentry-mode loopback --passphrase="
fpr() { gpg --with-colons --list-keys "$1" | awk -F: '$1 == "fpr" { print $10; exit }'; }
sudo cp /etc/apt/sources.list "$X/sources.list.orig"
sudo install -d -m 0755 /etc/apt/keyrings

clean() {
  sudo rm -f "$SL"/llvm-*.list "$SL"/zz-apt.llvm.org.list "$SL"/apt.llvm.org.list "$SL"/llvm*.sources "$SL"/other.list \
    /usr/share/keyrings/llvm.gpg /usr/share/keyrings/other.gpg /etc/apt/keyrings/apt.llvm.org.gpg \
    /etc/apt/trusted.gpg.d/apt.llvm.org.asc
  sudo cp "$X/sources.list.orig" /etc/apt/sources.list
  sudo rm -rf /var/lib/apt/lists/apt.llvm.org_* /var/lib/apt/lists/APT.LLVM.ORG_*
}
show() {
  local f
  for f in "$SL"/*.list "$SL"/*.sources; do
    [ -f "$f" ] && grep -qi 'apt\.llvm\.org' "$f" && echo "     $f: $(grep -v '^ ' "$f" | grep -iE 'apt\.llvm\.org|^Types|^Signed|^Trusted' | tr '\n' ' ' | cut -c1-220)"
  done
  return 0
}
raw() {
  echo "   -- raw: $1"
  show
  sudo env LC_ALL=C apt-get update > "$X/u.log" 2>&1
  echo "     update rc=$?"
  grep -iE '^(E|W|N|Err):|apt\.llvm\.org|NO_PUBKEY|Conflicting' "$X/u.log" | grep -v 'configured multiple times' | sed 's/^/       | /' | head -n 14
  env LC_ALL=C apt-cache policy clang-22 > "$X/p.log" 2>&1
  echo "     policy rc=$?: $(grep -iE '^E:|Candidate|apt\.llvm\.org' "$X/p.log" | tr -s ' ' | tr '\n' ' ' | cut -c1-400)"
  echo "     download URL: $(sudo env LC_ALL=C apt-get install --print-uris -qq -y clang-22 2>&1 | grep -E "clang-22_|^E:" | head -n 1 | cut -c1-200)"
}
installer() { # $1 label, [$2 LLVM_VERSION]
  echo "   -- tree61's installer, LLVM_VERSION=${2:-22} --llvm-clang: $1"
  show
  local s; s=$(date +%s)
  LLVM_VERSION=${2:-22} ./scripts/ci-install-linux-dependencies.sh --llvm-clang > "$X/i.log" 2>&1
  echo "     installer rc=$? ($(( $(date +%s) - s )) s); apt_retry lines: $(grep -c '::warning::apt-get update failed\|::error::apt-get update failed' "$X/i.log"); fetch_retry attempts: $(grep -c 'attempt [12]/3' "$X/i.log"); clang-22 installed: $(dpkg-query -W -f='${Status}' clang-22 2>/dev/null | grep -c 'install ok installed')"
  grep -E '::(error|warning|notice)::|^(E|W|N):|Conflicting|NO_PUBKEY|not signed|no longer' "$X/i.log" | grep -v 'names apt.llvm.org too' | cut -c1-600 | sed 's/^/       | /' | head -n 16
}

# ------------------------------------------------------------------------------------------------ the local repositories
W=$X/www; PORT=18766; T=llvm-toolchain-noble-22
mkdir -p "$X/lists/partial" "$X/cache/archives/partial" "$X/tparts"
$G --quick-gen-key "lab A <a@invalid>" ed25519 sign never 2>/dev/null
$G --quick-gen-key "lab B <b@invalid>" ed25519 sign never 2>/dev/null
$G --quick-gen-key "lab W <w@invalid>" rsa2048 sign never 2>/dev/null
A=$(fpr "lab A"); B=$(fpr "lab B"); WK=$(fpr "lab W")
gpg --export "$A" > "$X/keyA.gpg"; gpg --export "$B" > "$X/keyB.gpg"; gpg --export "$WK" > "$X/keyW.gpg"
echo "   key A $A, key B $B, key W (rsa2048) $WK"
packages() { printf 'Package: clang-22\nVersion: %s\nArchitecture: amd64\nMaintainer: lab <lab@invalid>\nFilename: pool/main/c/clang-22.deb\nSize: 100\nSHA256: %s\nDescription: lab\n' \
  "$1" "$(printf '0%.0s' $(seq 1 64))"; }
# $1 dir under www, $2 the key that signs (none: unsigned, a Release alone), [$3 a digest algorithm for the signature]
repo() {
  local d="$W/$1/dists/$T" p
  mkdir -p "$d/main/binary-amd64"
  rm -f "$d/InRelease" "$d/Release.gpg"
  p="$d/main/binary-amd64/Packages"; packages '1:22.1.8~++lab' > "$p"
  { echo "Origin: apt.llvm.org"; echo "Label: apt.llvm.org"; echo "Suite: $T"; echo "Codename: $T"; echo "Date: $(date -Ru)"
    echo "Architectures: amd64"; echo "Components: main"; echo "SHA256:"
    echo " $(sha256sum < "$p" | cut -d' ' -f1) $(stat -c %s "$p") main/binary-amd64/Packages"; } > "$d/Release"
  if [ "$2" != none ]; then
    gpg --batch --yes --local-user "$2" ${3:+--digest-algo "$3"} --clearsign -o "$d/InRelease" "$d/Release" 2>"$X/sign.err" || echo "     (clearsign by $2 ${3:-}: $(head -n 2 "$X/sign.err" | tr '\n' ' '))"
    gpg --batch --yes --local-user "$2" ${3:+--digest-algo "$3"} --armor --detach-sign -o "$d/Release.gpg" "$d/Release" 2>/dev/null
  fi
  return 0; }
repo signed "$A"
repo unsigned none
repo weak "$WK" SHA1
echo "   the weak repository's InRelease: $(grep -m1 '^Hash:' "$W/weak/dists/$T/InRelease" 2>/dev/null || echo 'no Hash: line')"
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
# $1 label, $2 the source line, [$3 keep]
one() {
  [ -n "${3:-}" ] || { rm -rf "$X/lists"; mkdir -p "$X/lists/partial"; }
  echo "$2" > "$X/one.list"
  local out rc; out=$(timeout 120 env LC_ALL=C apt-get $AO -o Dir::Etc::sourcelist="$X/one.list" -o Dir::Etc::sourceparts=- update 2>&1); rc=$?
  echo "   -- $1: apt-get update rc=$rc :: $2"
  echo "$out" | grep -vE '^(Reading package lists|Building dependency tree|Reading state information)' | sed 's/^/       | /' | head -n 14; }
# $1 label, $2 a deb822 stanza's text, [$3 keep]
st() {
  local d="$X/st"; rm -rf "$d"; mkdir -p "$d"; printf '%s' "$2" > "$d/s.sources"
  parts "$1" "$d" "${3:-}"; }

echo
echo "=== B: empty values and 0b (d4), 127.0.0.1"
one "one-line [trusted=], an unsigned repository" "deb [trusted=] $L/unsigned/ $T main"
one "one-line [signed-by=], a signed repository, key A in trustedparts" "deb [signed-by=] $L/signed/ $T main"
cp "$X/keyA.gpg" "$X/tparts/keyA.gpg"
one "the same, key A in trustedparts" "deb [signed-by=] $L/signed/ $T main"
one "one-line [arch=], signed-by A" "deb [arch= signed-by=$X/keyA.gpg] $L/signed/ $T main"
rm -f "$X/tparts/keyA.gpg"
d="$X/b1"; mkdir -p "$d"
echo "deb [signed-by=$X/keyA.gpg] $L/signed/ $T main" > "$d/a.list"
printf 'Types: deb\nURIs: %s/signed/\nSuites: %s\nComponents: main\nSigned-By: %s\nTrusted:\n' "$L" "$T" "$X/keyA.gpg" > "$d/b.sources"
parts "a one-line entry (no trusted) and a deb822 stanza of the same source, Trusted: EMPTY" "$d"
printf 'Types: deb\nURIs: %s/signed/\nSuites: %s\nComponents: main\nSigned-By: %s\nTrusted: no\n' "$L" "$T" "$X/keyA.gpg" > "$d/b.sources"
parts "the control: the same, Trusted: no" "$d"
printf 'Types: deb\nURIs: %s/signed/\nSuites: %s\nComponents: main\nSigned-By: %s\nTrusted: yes\n' "$L" "$T" "$X/keyA.gpg" > "$d/b.sources"
parts "the control: the same, Trusted: yes" "$d"
rm -f "$d/a.list"
printf 'Types: deb\nURIs: %s/unsigned/\nSuites: %s\nComponents: main\nTrusted:\n' "$L" "$T" > "$d/b.sources"
parts "a deb822 stanza alone, Trusted: EMPTY, an unsigned repository" "$d"
printf 'Types: deb\nURIs: %s/signed/\nSuites: %s\nComponents: main\nSigned-By:\n' "$L" "$T" > "$d/b.sources"
parts "a deb822 stanza alone, Signed-By: EMPTY, a signed repository, key A nowhere" "$d"
for v in 0b0 0b1 0B0 0b10; do
  printf 'Types: deb\nURIs: %s/signed/\nSuites: %s\nComponents: main\nSigned-By: %s\nEnabled: %s\n' "$L" "$T" "$X/keyA.gpg" "$v" > "$d/b.sources"
  out=$(timeout 60 env LC_ALL=C apt-get $AO -o Dir::Etc::sourcelist="$X/empty.list" -o Dir::Etc::sourceparts="$d" update 2>&1); rc=$?
  echo "   Enabled: '$v' -> rc=$rc, fetched: $(echo "$out" | grep -cE '^(Get|Hit):[0-9]+ .*signed'), $(echo "$out" | grep -E '^(E|W):' | head -n 2 | tr '\n' ' ' | cut -c1-200)"
  rm -rf "$X/lists"; mkdir -p "$X/lists/partial"
done
rm -f "$d/b.sources"
one "[trusted=0b1], an unsigned repository" "deb [trusted=0b1] $L/unsigned/ $T main"
one "[trusted=0b0], an unsigned repository" "deb [trusted=0b0] $L/unsigned/ $T main"
one "[trusted=1], an unsigned repository (the control)" "deb [trusted=1] $L/unsigned/ $T main"

echo
echo "=== I: the options that take verification away (d5), 127.0.0.1"
one "an unsigned repository, no option (the control)" "deb $L/unsigned/ $T main"
one "an unsigned repository, [allow-insecure=yes]" "deb [allow-insecure=yes] $L/unsigned/ $T main"
st "an unsigned repository, deb822 Allow-Insecure: yes" "$(printf 'Types: deb\nURIs: %s/unsigned/\nSuites: %s\nComponents: main\nAllow-Insecure: yes\n' "$L" "$T")"
one "an unsigned repository, [allow-downgrade-to-insecure=yes] alone" "deb [allow-downgrade-to-insecure=yes] $L/unsigned/ $T main"
repo down "$A"
one "D0: the fetch, signed by A (the lists arrive)" "deb [signed-by=$X/keyA.gpg] $L/down/ $T main"
sleep 1; repo down none
one "D1: then unsigned, the lists kept, no option (the control)" "deb [signed-by=$X/keyA.gpg] $L/down/ $T main" keep
repo down "$A"; one "D0 again" "deb [signed-by=$X/keyA.gpg] $L/down/ $T main"; sleep 1; repo down none
one "D2: then unsigned, the lists kept, [allow-downgrade-to-insecure=yes]" "deb [signed-by=$X/keyA.gpg allow-downgrade-to-insecure=yes] $L/down/ $T main" keep
repo down "$A"; one "D0 again" "deb [signed-by=$X/keyA.gpg] $L/down/ $T main"; sleep 1; repo down none
one "D3: then unsigned, the lists kept, [allow-insecure=yes allow-downgrade-to-insecure=yes]" "deb [signed-by=$X/keyA.gpg allow-insecure=yes allow-downgrade-to-insecure=yes] $L/down/ $T main" keep
repo down "$A"; one "D0 again" "deb [signed-by=$X/keyA.gpg] $L/down/ $T main"; sleep 1; repo down none
st "D4: then unsigned, the lists kept, deb822 Allow-Insecure: yes + Allow-Downgrade-To-Insecure: yes" "$(printf 'Types: deb\nURIs: %s/down/\nSuites: %s\nComponents: main\nSigned-By: %s\nAllow-Insecure: yes\nAllow-Downgrade-To-Insecure: yes\n' "$L" "$T" "$X/keyA.gpg")" keep
one "a SHA1 signature, signed-by W, no option" "deb [signed-by=$X/keyW.gpg] $L/weak/ $T main"
one "a SHA1 signature, signed-by W, [allow-weak=yes]" "deb [signed-by=$X/keyW.gpg allow-weak=yes] $L/weak/ $T main"
st "a SHA1 signature, deb822 Signed-By W, Allow-Weak: yes" "$(printf 'Types: deb\nURIs: %s/weak/\nSuites: %s\nComponents: main\nSigned-By: %s\nAllow-Weak: yes\n' "$L" "$T" "$X/keyW.gpg")"

echo
echo "=== U: the detached signature failing while the Release answers (d7), 127.0.0.1 (InRelease 404 in each)"
one "U1: Release.gpg 503, no body" "deb [signed-by=$X/keyA.gpg] $L/gpg-503/signed/ $T main"
one "U2: Release.gpg 503, a body" "deb [signed-by=$X/keyA.gpg] $L/gpgbody-503/signed/ $T main"
one "U3: Release.gpg 404 (the control)" "deb [signed-by=$X/keyA.gpg] $L/gpg-404/signed/ $T main"
one "U4: Release.gpg 500, no body" "deb [signed-by=$X/keyA.gpg] $L/gpg-500/signed/ $T main"
one "U5: Release.gpg 200 (the fetch: InRelease 404, Release + Release.gpg)" "deb [signed-by=$X/keyA.gpg] $L/gpg-200/signed/ $T main"
one "U6: then Release.gpg 503, the lists kept" "deb [signed-by=$X/keyA.gpg] $L/gpg-503/signed/ $T main" keep
one "U7: then Release.gpg 404, the lists kept" "deb [signed-by=$X/keyA.gpg] $L/gpg-404/signed/ $T main" keep
echo "     the requests of U: $(grep -cE 'gpg(body)?-[0-9]+' "$W/requests.log") lines, Release.gpg $(grep -cE 'Release\.gpg' "$W/requests.log")"
kill $SRV 2>/dev/null; wait $SRV 2>/dev/null

echo
echo "=== M: the URI's spelling (m3), apt.llvm.org, the host's own update; zz-apt.llvm.org.list signed-by the pin"
clean
own() { sudo install -m 0644 "$X/pin.gpg" /etc/apt/keyrings/apt.llvm.org.gpg
  echo "deb [signed-by=/etc/apt/keyrings/apt.llvm.org.gpg] ${URI} ${S} main" | sudo tee "$SL/zz-apt.llvm.org.list" > /dev/null; }
sudo install -m 0644 "$X/keyB.gpg" /usr/share/keyrings/other.gpg
sudo install -m 0644 "$X/pin.gpg" /usr/share/keyrings/llvm.gpg
own; raw "M0: the script's entry alone"
clean; own; echo "deb [trusted=yes] http://apt.llvm.org/noble/ ${S} main" | sudo tee "$SL/other.list" > /dev/null
raw "M1: other.list [trusted=yes] http://apt.llvm.org/noble/"
clean; own; sudo install -m 0644 "$X/pin.gpg" /usr/share/keyrings/llvm.gpg
echo "deb [signed-by=/usr/share/keyrings/llvm.gpg] http://apt.llvm.org/noble/ ${S} main" | sudo tee "$SL/other.list" > /dev/null
raw "M2: other.list http://apt.llvm.org/noble/ signed-by a keyring of the pin (another path)"
for u in "https://APT.LLVM.ORG/noble/" "https://apt.llvm.org:443/noble/" "https://apt.llvm.org/noble" "HTTPS://apt.llvm.org/noble/"; do
  clean; own; sudo install -m 0644 "$X/keyB.gpg" /usr/share/keyrings/other.gpg
  echo "deb [signed-by=/usr/share/keyrings/other.gpg] ${u} ${S} main" | sudo tee "$SL/other.list" > /dev/null
  raw "M3: other.list ${u} signed-by another key (B)"
done
clean; own; sudo install -m 0644 "$X/pin.gpg" /usr/share/keyrings/llvm.gpg
echo "deb [signed-by=/usr/share/keyrings/llvm.gpg] http://apt.llvm.org/noble/ ${S} main" | sudo tee "$SL/aaa.list" > /dev/null
raw "M4: aaa.list (read FIRST) http://apt.llvm.org/noble/ signed-by a keyring of the pin: which URL apt-get downloads from"

echo
echo "=== T: trusted=no (d3), apt.llvm.org, the pin among the global keys"
clean
sudo install -m 0644 scripts/llvm-snapshot.gpg.key /etc/apt/trusted.gpg.d/apt.llvm.org.asc
echo "deb [trusted=no] ${URI} ${S} main" | sudo tee "$SL/llvm-22.list" > /dev/null
own; raw "T5: llvm-22.list [trusted=no] (no signed-by) beside zz-apt.llvm.org.list with no trusted="
echo "deb [trusted=no signed-by=/etc/apt/keyrings/apt.llvm.org.gpg] ${URI} ${S} main" | sudo tee "$SL/zz-apt.llvm.org.list" > /dev/null
raw "T6: the same, zz-apt.llvm.org.list carrying trusted=no too"
sudo rm -f "$SL/llvm-22.list"
printf 'Types: deb\nURIs: %s\nSuites: %s\nComponents: main\nTrusted: no\n' "$URI" "$S" | sudo tee "$SL/llvm.sources" > /dev/null
raw "T7: llvm.sources Trusted: no (no Signed-By) beside zz-apt.llvm.org.list carrying trusted=no"
echo "deb [signed-by=/etc/apt/keyrings/apt.llvm.org.gpg] ${URI} ${S} main" | sudo tee "$SL/zz-apt.llvm.org.list" > /dev/null
raw "T7': the same, zz-apt.llvm.org.list with no trusted="
clean
sudo install -m 0644 scripts/llvm-snapshot.gpg.key /etc/apt/trusted.gpg.d/apt.llvm.org.asc
echo "deb [trusted=no] ${URI} ${S} main" | sudo tee "$SL/llvm-22.list" > /dev/null
installer "T8: llvm-22.list [trusted=no], the pin among the global keys (review 61 d3's prediction: exit 1)"
clean

echo
echo "=== R: m3's red -- tree61's installer, other.list [trusted=yes] http://apt.llvm.org/noble/"
echo "deb [trusted=yes] http://apt.llvm.org/noble/ ${S} main" | sudo tee "$SL/other.list" > /dev/null
installer "R1: other.list [trusted=yes] http://apt.llvm.org/noble/"
env LC_ALL=C apt-cache policy clang-22 2>&1 | grep -E 'Installed|Candidate|apt\.llvm\.org' | sed 's/^/       | /'
clean
gpgconf --kill gpg-agent 2>/dev/null
sudo rm -rf "$X"
echo
echo "=== done"
