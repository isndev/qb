#!/usr/bin/env python3
"""Run the Linux dependency installer's apt.llvm.org step against a stubbed apt, sudo and network (Huly QB-1283).

ci-install-linux-dependencies.sh adds apt.llvm.org's repository itself. The archive key is read beside it
(llvm-snapshot.gpg.key, never fetched) and dearmored only when gpg reads exactly one primary key in it, of the
fingerprint apt.llvm.org publishes. The source is written with signed-by -- unless the host lists it already
signed-by a keyring of the pinned key alone (the organisation's io runners do): that entry is reused, nothing of the
script's written, the host's files untouched; signed-by any other key it is refused, the fingerprints named; with no
signed-by (llvm.sh's line) it is named in a warning; another suite of the host is no conflict. The source's index
is fetched by apt; a refusal of the host (the suite not published, a 4xx but 408 and 429 on its
InRelease) and a key error (NO_PUBKEY, EXPKEYSIG, apt 3.0's "Missing key") are told at once with apt's line, the key's
naming the vendored file and the pin; every other failure is asked again, three fetches at most, apt's line its status
(a 5xx with or without a body, a publish under way, "not valid yet", a 429, nothing answering, apt's lock, a time-out).
Each package is installed only when its candidate is the suite's. This runs the real script with the real gpg; apt-get,
apt-cache, wget, sudo, lsb_release and sleep are stubbed first on PATH, and the apt directory is a temporary one
(QB_CI_APT_ETC): nothing is fetched, installed or written outside it. Each case asserts the exit, the messages, the
requests, the pauses asked and the files written, that the host's own files kept their bytes, and a failing one that
no LLVM package was installed. The stubs
print what apt 3.0 printed against a local host for each case (QB-1283 rounds 58 and 59: answering, refusing with 404
or 403, failing with 503 with and without a body, a size mismatch, "not valid yet", not answering, a key it does not
hold, a package no source holds, two keyrings for one source, its lists lock held); the gpgv forms (NO_PUBKEY,
EXPKEYSIG) and apt 2.x's refusal of an entry with no signed-by beside one with it are apt 2.x's as its source prints
them, not run here. apt's words follow the locale: the stubs answer in French unless LC_ALL is C, as the script sets it.
"""

import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
from typing import Callable, List, Optional

DEFAULT_SCRIPT = Path(__file__).resolve().with_name("ci-install-linux-dependencies.sh")
KEY_NAME = "llvm-snapshot.gpg.key"
# What https://apt.llvm.org/ publishes for its archive key: "Fingerprint: 6084 F3CF 814B 57C1 CF12 EFD5 15CF 4D18
# AF4F 7421". The vendored key must be that one, alone, and the installer must pin it.
PUBLISHED = "6084F3CF814B57C1CF12EFD515CF4D18AF4F7421"
VERSION = "22"

# apt-get: `install` is recorded; `update` of the installer's list answers as the state files ask. A counter file
# (index-failing, index-failing-body, index-race, index-not-yet, index-throttled, index-unanswered, lock, timeout)
# fails that many updates, then the host answers; a flag file (index-refused, index-forbidden, key-missing,
# key-expired, key-sqv) fails every one. apt's words follow the locale: French unless LC_ALL is C
APT_GET = r'''#!/usr/bin/env bash
S=$STUB_STATE
echo "apt-get $*" >> "$S/apt-get"
list=""
for a in "$@"; do case "$a" in Dir::Etc::sourcelist=*) list=${a#Dir::Etc::sourcelist=} ;; esac; done
say() { if [ "${LC_ALL:-}" = C ]; then echo "$1"; else echo "$2"; fi; }
take() { local left; left=$(cat "$S/$1" 2>/dev/null || echo 0); [ "$left" -gt 0 ] || return 1; echo $((left - 1)) > "$S/$1"; }
unsigned() { say "E: The repository '$u $suite InRelease' is not signed." "E: Le depot << $u $suite InRelease >> n'est pas signe." >&2; }
case " $* " in
  *" update "*)
    [ -n "$list" ] || exit 0
    read -r _ _ uri suite _ < "$list"
    u=${uri%/}; d=${uri}dists/$suite; ip="[IP: 192.0.2.1 443]"
    echo "$uri $suite" >> "$S/updates"
    if take timeout; then exit 124; fi
    if take lock; then
      say "E: Could not get lock /var/lib/apt/lists/lock. It is held by process 4242 (apt-get)" \
          "E: Impossible d'obtenir le verrou /var/lib/apt/lists/lock. Il est tenu par le processus 4242 (apt-get)" >&2
      say "E: Unable to lock directory /var/lib/apt/lists/" "E: Impossible de verrouiller le repertoire /var/lib/apt/lists/" >&2
      exit 100
    fi
    if [ -f "$S/index-refused" ]; then
      echo "Ign:1 $u $suite InRelease"; echo "Err:2 $u $suite Release"; echo "  404  Not Found $ip"
      say "E: The repository '$u $suite Release' does not have a Release file." \
          "E: Le depot << $u $suite Release >> n'a pas de fichier Release." >&2
      exit 100
    fi
    if [ -f "$S/index-forbidden" ]; then
      echo "Err:1 $u $suite InRelease"; echo "  403  Forbidden $ip"
      say "E: Failed to fetch $d/InRelease  403  Forbidden $ip" "E: Impossible de recuperer $d/InRelease  403  Forbidden $ip" >&2
      unsigned; exit 100
    fi
    if [ -f "$S/key-missing" ] || [ -f "$S/key-expired" ] || [ -f "$S/key-sqv" ]; then
      echo "Get:1 $u $suite InRelease [5560 B]"; echo "Err:1 $u $suite InRelease"
      if [ -f "$S/key-missing" ]; then
        why="The following signatures couldn't be verified because the public key is not available: NO_PUBKEY 15CF4D18AF4F7421"
        echo "  $why"; echo "W: GPG error: $u $suite InRelease: $why" >&2
      elif [ -f "$S/key-expired" ]; then
        why="The following signatures were invalid: EXPKEYSIG 15CF4D18AF4F7421 Sylvestre Ledru - Debian LLVM packages"
        echo "  $why"; echo "W: GPG error: $u $suite InRelease: $why" >&2
      else
        why="Sub-process /usr/bin/sqv returned an error code (1), error message is: Missing key 6084F3CF814B57C1CF12EFD515CF4D18AF4F7421, which is needed to verify signature."
        echo "  $why"; echo "W: OpenPGP signature verification failed: $u $suite InRelease: $why" >&2
      fi
      unsigned; exit 100
    fi
    if take index-race; then
      echo "Get:1 $u $suite InRelease [5560 B]"; echo "Get:2 $u $suite/main amd64 Packages [13.5 kB]"
      echo "Err:2 $u $suite/main amd64 Packages"
      echo "  File has unexpected size (13512 != 13498). Mirror sync in progress? $ip"
      say "E: Failed to fetch $d/main/binary-amd64/Packages.gz  File has unexpected size (13512 != 13498). Mirror sync in progress? $ip" \
          "E: Impossible de recuperer $d/main/binary-amd64/Packages.gz  Le fichier n'a pas la taille attendue (13512 != 13498). Synchronisation du miroir en cours ? $ip" >&2
      say "E: Some index files failed to download. They have been ignored, or old ones used instead." \
          "E: Le telechargement de quelques fichiers d'index a echoue." >&2
      exit 100
    fi
    if take index-not-yet; then
      echo "Get:1 $u $suite InRelease [5560 B]"
      say "E: Release file for $d/InRelease is not valid yet (invalid for another 2h 59min 48s). Updates for this repository will not be applied." \
          "E: Le fichier Release pour $d/InRelease n'est pas encore valable (invalide pendant encore 2h 59min 48s)." >&2
      exit 100
    fi
    if take index-failing; then
      echo "Err:1 $u $suite InRelease"; echo "  503  Service Unavailable $ip"
      say "E: Failed to fetch $d/InRelease  503  Service Unavailable $ip" "E: Impossible de recuperer $d/InRelease  503  Service Unavailable $ip" >&2
      unsigned; exit 100
    fi
    if take index-throttled; then
      echo "Err:1 $u $suite InRelease"; echo "  429  Too Many Requests $ip"
      say "E: Failed to fetch $d/InRelease  429  Too Many Requests $ip" "E: Impossible de recuperer $d/InRelease  429  Too Many Requests $ip" >&2
      unsigned; exit 100
    fi
    if take index-failing-body; then
      echo "Ign:1 $u $suite InRelease"; echo "Ign:1 $u $suite InRelease"; echo "Ign:1 $u $suite InRelease"
      echo "Err:1 $u $suite InRelease"; echo "  503  Service Unavailable $ip"
      say "W: Failed to fetch $d/InRelease  503  Service Unavailable $ip" "W: Impossible de recuperer $d/InRelease  503  Service Unavailable $ip" >&2
      say "W: Some index files failed to download. They have been ignored, or old ones used instead." \
          "W: Le telechargement de quelques fichiers d'index a echoue." >&2
      exit 0
    fi
    if take index-unanswered; then
      echo "Ign:1 $u $suite InRelease"; echo "Err:1 $u $suite InRelease"; echo "  Could not resolve 'apt.llvm.org'"
      say "W: Failed to fetch $d/InRelease  Could not resolve 'apt.llvm.org'" \
          "W: Impossible de recuperer $d/InRelease  Echec de la resolution de << apt.llvm.org >>" >&2
      say "W: Some index files failed to download. They have been ignored, or old ones used instead." \
          "W: Le telechargement de quelques fichiers d'index a echoue." >&2
      exit 0
    fi
    echo "Get:1 $u $suite InRelease [5560 B]"; echo "Get:2 $u $suite/main amd64 Packages [13.6 kB]"
    echo "$uri $suite" > "$S/index"
    exit 0 ;;
  *" install "*) echo "$*" >> "$S/installed"; exit 0 ;;
esac
exit 0
'''

# apt-cache: `show` finds every package; `policy` answers as apt does -- nothing for a package no source holds, in
# French unless LC_ALL is C. An entry of the installer's source in another list under another keyring is refused, as
# apt 3.0 refused it (round 59's lab); one with no signed-by is refused under apt2 (a state file), as apt 2.x refuses
# it, and read otherwise, as apt 3.0 reads it
APT_CACHE = r'''#!/usr/bin/env bash
S=$STUB_STATE; L=$QB_CI_APT_ETC/sources.list.d/apt.llvm.org.list
case "$1" in
  show) exit 0 ;;
  policy)
    if [ -f "$L" ]; then
      read -r _ opts uri suite _ < "$L"
      ours=${opts#[signed-by=}; ours=${ours%]}
      # the signed-by of each other entry of the source (- none), one-line files then each enabled deb822 stanza
      others=$(for f in "$QB_CI_APT_ETC/sources.list" "$QB_CI_APT_ETC"/sources.list.d/*.list; do
                 [ "$f" != "$L" ] && [ -f "$f" ] || continue
                 grep -E "^deb( \[[^]]*\])? ${uri%/}/? +$suite " "$f" | sed -E 's/^deb \[signed-by=([^] ]+)\].*/\1/; t; s/.*/-/'
               done
               for f in "$QB_CI_APT_ETC"/sources.list.d/*.sources; do
                 [ -f "$f" ] || continue
                 awk -v RS= -v uri="${uri%/}" -v suite="$suite" '{
                   n = split($0, l, "\n"); u = 0; s = 0; on = 1; key = ""; fld = ""
                   for (i = 1; i <= n; i++) {
                     if (l[i] ~ /^#/) continue
                     if (l[i] ~ /^[ \t]/) { if (fld == "signed-by") key = "(inline)"; continue }
                     fld = tolower(substr(l[i], 1, index(l[i], ":") - 1)); v = substr(l[i], index(l[i], ":") + 1)
                     gsub(/^[ \t]+|[ \t]+$/, "", v); m = split(v, w, /[ \t]+/)
                     for (j = 1; j <= m; j++) { x = w[j]; sub(/\/$/, "", x); if (fld == "uris" && x == uri) u = 1; if (fld == "suites" && x == suite) s = 1 }
                     if (fld == "enabled" && tolower(v) == "no") on = 0
                     if (fld == "signed-by") key = v
                   }
                   if (u && s && on) print (key == "" ? "-" : key)
                 }' "$f"
               done)
      while IFS= read -r other; do
        if { [ "$other" != - ] && [ "$other" != "$ours" ]; } || { [ "$other" = - ] && [ -f "$S/apt2" ]; }; then
          echo "E: Conflicting values set for option Signed-By regarding source ${uri} ${suite}: ${ours} != ${other#-}" >&2
          echo "E: The list of sources could not be read." >&2
          exit 100
        fi
      done < <([ -n "$others" ] && printf '%s\n' "$others")
    fi
    if [ ! -f "$S/index" ] || [ -f "$S/index-without-clang" ]; then exit 0; fi
    read -r uri suite < "$S/index"
    if [ "${LC_ALL:-}" = C ]; then
      I="  Installed:"; C="  Candidate:"; T="  Version table:"; N="(none)"
    else
      I="  Installe :"; C="  Candidat :"; T="  Table de version :"; N="(aucun)"
    fi
    ours="1:${STUB_VERSION}.1.8~++20251202093846+0d0f8c9f5ff5-1~exp1~20251202093906.62"
    echo "$2:"
    if [ -f "$S/candidate-installed" ]; then
      echo "$I $ours"; echo "$C $ours"; echo "$T"
      echo " *** $ours 500"
      echo "        500 ${uri%/} $suite/main amd64 Packages"
      echo "        100 /var/lib/dpkg/status"
    elif [ -f "$S/candidate-none" ]; then
      echo "$I $N"; echo "$C $N"; echo "$T"
      echo "     $ours -1"
      echo "         -1 ${uri%/} $suite/main amd64 Packages"
    elif [ -f "$S/candidate-elsewhere" ]; then
      echo "$I $N"; echo "$C 1:${STUB_VERSION}.9.0-1"; echo "$T"
      echo "     1:${STUB_VERSION}.9.0-1 500"
      echo "        500 http://archive.ubuntu.com/ubuntu noble/universe amd64 Packages"
      echo "     $ours 500"
      echo "        500 ${uri%/} $suite/main amd64 Packages"
    else
      echo "$I $N"; echo "$C $ours"; echo "$T"
      echo "     $ours 500"
      echo "        500 ${uri%/} $suite/main amd64 Packages"
    fi ;;
esac
exit 0
'''

STUBS = {
    "apt-get": APT_GET,
    "apt-cache": APT_CACHE,
    "sudo": '#!/usr/bin/env bash\nexec "$@"\n',
    "sleep": '#!/usr/bin/env bash\necho "$1" >> "$STUB_STATE/slept"\n',
    "wget": '#!/usr/bin/env bash\necho "wget $*" >> "$STUB_STATE/wget"\necho "wget: (stub) no network" >&2\nexit 4\n',
    "lsb_release": ('#!/usr/bin/env bash\n. /etc/os-release\n'
                    'case "$1" in -cs) echo "${UBUNTU_CODENAME:-$VERSION_CODENAME}" ;; *) echo "$NAME" ;; esac\n'),
}


def codename() -> str:
    fields = {}
    for line in Path("/etc/os-release").read_text().splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            fields[k] = v.strip().strip('"')
    return fields.get("UBUNTU_CODENAME") or fields.get("VERSION_CODENAME") or ""


def gpg(home: Path, *args: str) -> str:
    return subprocess.run(["gpg", "--batch", *args], env=dict(os.environ, GNUPGHOME=str(home)), text=True,
                          capture_output=True, check=True).stdout


def primaries(records: List[str]) -> List[str]:
    """The fingerprint of each primary key in gpg's --with-colons records, in order: the fpr record that follows a pub
    record (a subkey's follows its sub record, and is not one)."""
    out, after_pub = [], False
    for r in records:
        f = r.split(":")
        if f[0] == "pub":
            after_pub = True
        elif f[0] == "fpr" and after_pub:
            out.append(f[9])
            after_pub = False
    return out


def primary_keys(path: Path) -> List[str]:
    """The fingerprint of each primary key gpg reads in an armored or binary key file, in order."""
    with tempfile.TemporaryDirectory(prefix="qb-llvm-show-") as home:
        return primaries(gpg(Path(home), "--with-colons", "--show-keys", str(path)).splitlines())


def host_files(tmp: Path) -> dict:
    """Every file of the host's apt directory and of its keyrings (host-keyrings) -- the script's own list and keyring
    excepted -- with its bytes: what the script must leave as it found it."""
    own = {Path("etc-apt/sources.list.d/apt.llvm.org.list"), Path("etc-apt/keyrings/apt.llvm.org.gpg")}
    return {p.relative_to(tmp): p.read_bytes() for d in ("etc-apt", "host-keyrings") if (tmp / d).is_dir()
            for p in sorted((tmp / d).rglob("*")) if p.is_file() and p.relative_to(tmp) not in own}


class Run:
    def __init__(self, rc: int, output: str, tmp: Path, before: dict):
        state = tmp / "state"
        etc = tmp / "etc-apt"
        self.rc, self.output = rc, output
        read = lambda p: p.read_text().splitlines() if p.exists() else []
        self.updates = read(state / "updates")
        self.slept = [int(x) for x in read(state / "slept")]
        self.installed = read(state / "installed")
        self.wget = read(state / "wget")
        self.sourcelists = re.findall(r"Dir::Etc::sourcelist=(\S+)", "\n".join(read(state / "apt-get")))
        lst = etc / "sources.list.d" / "apt.llvm.org.list"
        self.list = lst.read_text() if lst.exists() else None
        ring = etc / "keyrings" / "apt.llvm.org.gpg"
        self.keyring = primary_keys(ring) if ring.exists() else None
        self.etc = etc
        after = host_files(tmp)
        self.touched = sorted(str(p) for p in set(before) | set(after) if before.get(p) != after.get(p))


def run(script: Path, setup: Optional[Callable[[Path, Path], None]] = None, args=("--llvm-clang",),
        key: Optional[bytes] = None) -> Run:
    with tempfile.TemporaryDirectory(prefix="qb-llvm-apt-") as tmp:
        tmp = Path(tmp)
        bin_dir, state, etc = tmp / "bin", tmp / "state", tmp / "etc-apt"
        for d in (bin_dir, state, etc / "sources.list.d"):
            d.mkdir(parents=True)
        for name, body in STUBS.items():
            (bin_dir / name).write_text(body)
            (bin_dir / name).chmod(0o755)
        installer = script
        if key is not None:  # the installer and a key of the case's beside it
            (tmp / "scripts").mkdir()
            installer = tmp / "scripts" / script.name
            shutil.copyfile(script, installer)
            (tmp / "scripts" / KEY_NAME).write_bytes(key)
        if setup:
            setup(etc, state)
        before = host_files(tmp)
        env = dict(os.environ, PATH=f"{bin_dir}:{os.environ['PATH']}", QB_CI_APT_ETC=str(etc), STUB_STATE=str(state),
                   STUB_VERSION=VERSION, LLVM_VERSION=VERSION, GITHUB_ENV=str(tmp / "github-env"))
        # apt's words are read in the C locale the script asks for, and in no other: the stubs answer in French
        # unless LC_ALL is C, so a call that does not ask for it reads words the script does not match
        for name in ("GITHUB_ACTIONS", "LC_ALL"):
            env.pop(name, None)
        result = subprocess.run(["bash", str(installer), *args], env=env, text=True, capture_output=True, timeout=120)
        return Run(result.returncode, result.stdout + result.stderr, tmp, before)


FAILED: List[str] = []
# what the step installs: none of it may be installed by a run that fails
LLVM_PACKAGES = {f"{p}-{VERSION}" for p in ("clang", "lldb", "lld", "clangd", "clang-format")}


def check(case: str, run_: Run, **want) -> None:
    """want: ok (bool), updates (int), slept (list), says (regexes), never (regexes), list (bool), keyring (bool),
    installs (list of packages the last install names), outside (bool: the index fetched through a list outside the
    host's sources); a run that fails must have installed no LLVM package, and no run may touch a host's file"""
    bad = []
    if (run_.rc == 0) != want["ok"]:
        bad.append(f"exit {run_.rc}, {'0' if want['ok'] else 'not 0'} expected")
    if run_.touched:
        bad.append(f"the host's files touched: {run_.touched}")
    if "outside" in want and run_.sourcelists:
        inside = [s for s in run_.sourcelists if s.startswith(str(run_.etc))]
        if want["outside"] != (not inside):
            bad.append(f"the index fetched through {run_.sourcelists}")
    if not want["ok"]:
        llvm = sorted({p for line in run_.installed for p in line.split() if p in LLVM_PACKAGES})
        if llvm:
            bad.append(f"installed {llvm} on a run that fails")
    if "updates" in want and len(run_.updates) != want["updates"]:
        bad.append(f"{len(run_.updates)} updates of the source, {want['updates']} expected")
    if "slept" in want and run_.slept != want["slept"]:
        bad.append(f"pauses asked {run_.slept}, {want['slept']} expected")
    for rx in want.get("says", []):
        if not re.search(rx, run_.output, re.M):
            bad.append(f"no line matching {rx!r}")
    for rx in want.get("never", []):
        if re.search(rx, run_.output, re.M):
            bad.append(f"a line matching {rx!r}")
    if "list" in want and (run_.list is not None) != want["list"]:
        bad.append(f"the source list {'written' if run_.list is not None else 'absent'}")
    if "keyring" in want and (run_.keyring is not None) != want["keyring"]:
        bad.append(f"the keyring {'written' if run_.keyring is not None else 'absent'}")
    if "installs" in want:
        last = run_.installed[-1].split() if run_.installed else []
        if not all(p in last for p in want["installs"]):
            bad.append(f"the last install {last}, {want['installs']} expected in it")
    if run_.wget:
        bad.append(f"a request through wget: {run_.wget}")
    if bad:
        FAILED.append(case)
        print(f"FAIL {case}: " + "; ".join(bad))
        print("     " + "\n     ".join(run_.output.splitlines()[-12:]))
    else:
        print(f"PASS {case}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--script", type=Path, default=DEFAULT_SCRIPT,
                        help="installer under test (default: the adjacent repository script, its key beside it)")
    script = parser.parse_args().script.resolve()
    if not script.is_file():
        parser.error(f"installer not found: {script}")
    key_file = script.with_name(KEY_NAME)
    code = codename()
    if not code:
        parser.error("/etc/os-release names no codename")
    suite = f"llvm-toolchain-{code}-{VERSION}"
    uri = f"https://apt.llvm.org/{code}/"
    index_url = re.escape(f"{uri}dists/{suite}/")
    packages = [f"{p}-{VERSION}" for p in ("clang", "lldb", "lld", "clangd")]

    # the key, as shipped: apt.llvm.org's, alone, and the one the installer pins
    shipped = primary_keys(key_file) if key_file.is_file() else []
    pinned = re.findall(r'^LLVM_APT_KEY_FINGERPRINT="([0-9A-F]{40})"', script.read_text(), re.M)
    if shipped == [PUBLISHED] and pinned == [PUBLISHED]:
        print(f"PASS the vendored key: one primary key, {PUBLISHED}, the one the installer pins")
    else:
        FAILED.append("the vendored key")
        print(f"FAIL the vendored key: {key_file} holds {shipped}, the installer pins {pinned}; [{PUBLISHED}] expected")

    # two keys made here: the published one with another after it (one armored block), and the other alone
    with tempfile.TemporaryDirectory(prefix="qb-llvm-keys-") as home:
        home = Path(home)
        home.chmod(0o700)
        gpg(home, "--import", str(key_file))
        gpg(home, "--pinentry-mode", "loopback", "--passphrase", "", "--quick-gen-key",
            "qb installer test <qb-installer-test@invalid>", "ed25519", "sign", "never")
        other = [f for f in primaries(gpg(home, "--with-colons", "--list-keys").splitlines()) if f != PUBLISHED][0]
        two_keys = gpg(home, "--armor", "--export", PUBLISHED, other).encode()
        other_key = gpg(home, "--armor", "--export", other).encode()
        subprocess.run(["gpgconf", "--kill", "gpg-agent"], env=dict(os.environ, GNUPGHOME=str(home)),
                       capture_output=True)
    with tempfile.TemporaryDirectory(prefix="qb-llvm-plant-") as d:
        (Path(d) / "two").write_bytes(two_keys)
        planted = primary_keys(Path(d) / "two")
    if planted != [PUBLISHED, other]:
        FAILED.append("the two-key fixture")
        print(f"FAIL the two-key fixture reads {planted}, not the published key first and another second")

    def dearmor(armored: bytes) -> bytes:
        """The binary keyring of an armored key file, as a host's /usr/share/keyrings holds one."""
        with tempfile.TemporaryDirectory(prefix="qb-llvm-ring-") as d:
            (Path(d) / "in.asc").write_bytes(armored)
            subprocess.run(["gpg", "--batch", "--yes", "--dearmor", "-o", str(Path(d) / "out.gpg"),
                            str(Path(d) / "in.asc")], env=dict(os.environ, GNUPGHOME=d), capture_output=True, check=True)
            return (Path(d) / "out.gpg").read_bytes()

    pinned_ring, other_ring, two_rings = dearmor(key_file.read_bytes()), dearmor(other_key), dearmor(two_keys)

    def write(name: str, text: str) -> Callable[[Path, Path], None]:
        return lambda etc, state: (etc / "sources.list.d" / name).write_text(text)

    def state_file(name: str, text: str = "") -> Callable[[Path, Path], None]:
        return lambda etc, state: (state / name).write_text(text)

    # the stubs' own control: apt-cache answers in the C locale only when asked for it, so a locale the script did not
    # set is one it would read French in
    with tempfile.TemporaryDirectory(prefix="qb-llvm-locale-") as d:
        stub, st = Path(d) / "apt-cache", Path(d) / "state"
        stub.write_text(APT_CACHE)
        st.mkdir()
        (st / "index").write_text(f"{uri} {suite}\n")
        base = {k: v for k, v in os.environ.items() if k != "LC_ALL"}
        base.update(STUB_STATE=str(st), STUB_VERSION=VERSION, QB_CI_APT_ETC=d)
        said = [subprocess.run(["bash", str(stub), "policy", f"clang-{VERSION}"], env=dict(base, **extra), text=True,
                               capture_output=True).stdout for extra in ({}, {"LC_ALL": "C"})]
    if "  Candidat :" in said[0] and "  Candidate:" in said[1]:
        print("PASS the stubs answer in French unless LC_ALL is C")
    else:
        FAILED.append("the stubs' locale")
        print(f"FAIL the stubs' locale: without LC_ALL {said[0]!r}, with LC_ALL=C {said[1]!r}")

    ok = dict(ok=True, updates=1, slept=[], list=True, keyring=True, installs=packages)
    failed_once = dict(ok, updates=2, slept=[10])
    refused = dict(ok=False, updates=1, slept=[], list=False)
    r = run(script)
    check("apt.llvm.org answering", r, **ok)
    want_list = f"deb [signed-by={r.etc}/keyrings/apt.llvm.org.gpg] {uri} {suite} main\n"
    if r.list != want_list or r.keyring != [PUBLISHED]:
        FAILED.append("the source and its keyring")
        print(f"FAIL the source and its keyring: {r.list!r} (want {want_list!r}), keyring {r.keyring}")
    else:
        print("PASS the source signed-by the keyring, the keyring the published key alone")
    check("clang-format when asked", run(script, args=("--llvm-format",)),
          **dict(ok, installs=packages + [f"clang-format-{VERSION}"]))
    check("a candidate installed already (***), the suite's: installed", run(script, state_file("candidate-installed")),
          **ok)

    # asked again: what may pass, three fetches at most, apt's line the status
    check("the index unanswered twice: asked three times, 10 s then 20 s apart, apt's line the status",
          run(script, state_file("index-unanswered", "2")),
          **dict(ok, updates=3, slept=[10, 20],
                 says=[rf"^::warning::.*{index_url} -- W: Failed to fetch .*Could not resolve 'apt\.llvm\.org' "
                       r"\(attempt 2/3\)"]))
    check("the index unanswered three times: the host, the URL and apt's last line named, the source removed again",
          run(script, state_file("index-unanswered", "3")),
          ok=False, updates=3, slept=[10, 20], list=False,
          says=[rf"^::error::.*apt\.llvm\.org, {index_url}: 3 attempts failed, the last -- W: Failed to fetch "
                r".*Could not resolve"])
    check("the host fails the index twice (503, no body: E:): asked three times, the status named",
          run(script, state_file("index-failing", "2")),
          **dict(ok, updates=3, slept=[10, 20],
                 says=[rf"^::warning::.*{index_url} -- E: Failed to fetch .*  503  Service Unavailable .*\(attempt 2/3\)"],
                 never=[r"refused it"]))
    check("the host fails it three times (503): the host, the URL and the status named, the source removed again",
          run(script, state_file("index-failing", "3")),
          ok=False, updates=3, slept=[10, 20], list=False,
          says=[rf"^::error::.*apt\.llvm\.org, {index_url}: 3 attempts failed, the last -- E: Failed to fetch .*  503  "
                r"Service Unavailable"])
    check("the host fails the index twice (503 with a body: apt retried it itself, W:, exit 0): asked three times",
          run(script, state_file("index-failing-body", "2")),
          **dict(ok, updates=3, slept=[10, 20],
                 says=[rf"^::warning::.*{index_url} -- W: Failed to fetch .*  503  Service Unavailable .*\(attempt 2/3\)"]))
    check("a publish under way (an index whose size is not the InRelease's), then the host answers: asked again",
          run(script, state_file("index-race", "1")),
          **dict(failed_once, says=[r"^::warning::.* -- E: Failed to fetch .*Mirror sync in progress\? .*\(attempt 1/3\)"],
                 never=[r"refused it"]))
    check("a Release not valid yet, then valid: asked again", run(script, state_file("index-not-yet", "1")),
          **dict(failed_once, says=[r"^::warning::.* -- E: Release file for .* is not valid yet"], never=[r"refused it"]))
    check("a 429 with no body (E:), then the host answers: asked again, never a refusal",
          run(script, state_file("index-throttled", "1")),
          **dict(failed_once, says=[r"^::warning::.* -- E: Failed to fetch .*  429  Too Many Requests"],
                 never=[r"refused it", r"does not verify"]))
    check("apt's lock held once (no host named): asked again, apt's last line the status",
          run(script, state_file("lock", "1")),
          **dict(failed_once, says=[r"^::warning::.* -- E: Unable to lock directory /var/lib/apt/lists/ \(attempt 1/3\)"]))
    check("apt's lock held three times: apt's last line carried, never 'did not answer'",
          run(script, state_file("lock", "3")),
          ok=False, updates=3, slept=[10, 20], list=False,
          says=[r"^::error::.*3 attempts failed, the last -- E: Unable to lock directory"], never=[r"did not answer"])
    check("apt-get update timed out three times (timeout's 124): said so, never 'did not answer'",
          run(script, state_file("timeout", "3")),
          ok=False, updates=3, slept=[10, 20], list=False,
          says=[r"^::error::.*3 attempts failed, the last -- timed out after 120 s"], never=[r"did not answer"])

    # told at once: what will not pass
    check("the host refuses the suite (404): asked once, apt's line carried, the source removed again",
          run(script, state_file("index-refused")),
          **dict(refused, says=[r"^::error::.*refused it.*E: The repository '.*' does not have a Release file\."]))
    check("the host forbids the InRelease (403): asked once, apt's line carried",
          run(script, state_file("index-forbidden")),
          **dict(refused, says=[rf"^::error::.*refused it.*E: Failed to fetch {index_url}InRelease  403  Forbidden"]))
    key_error = (rf"^::error::.*its signature does not verify with {KEY_NAME} \({PUBLISHED}\), not asked again -- "
                 r"{}.* -- a new archive key moves that file and LLVM_APT_KEY_FINGERPRINT together")
    check("a key apt does not hold (gpgv's NO_PUBKEY): the vendored file and the pin named, asked once",
          run(script, state_file("key-missing")), **dict(refused, says=[key_error.format("W: GPG error: .*NO_PUBKEY")],
                                                        never=[r"refused it"]))
    check("an expired key (gpgv's EXPKEYSIG): the vendored file and the pin named, asked once",
          run(script, state_file("key-expired")), **dict(refused, says=[key_error.format("W: GPG error: .*EXPKEYSIG")]))
    check("a key apt does not hold (apt 3.0's sqv, 'Missing key'): 'is not signed' after the InRelease arrived",
          run(script, state_file("key-sqv")),
          **dict(refused, says=[key_error.format(r"E: The repository '.*' is not signed\.")]))
    check("the suite's index arrived and names no clang of the version: told at once, the source removed again",
          run(script, state_file("index-without-clang")),
          **dict(refused, says=[rf"^::error::.*{suite} arrived and names no clang-{VERSION}"]))
    check("the candidate elsewhere (a higher version in the distribution's archive): refused by name",
          run(script, state_file("candidate-elsewhere")),
          ok=False, updates=1, list=False, says=[rf"^::error::clang-{VERSION}: its candidate is not {suite}'s"])
    check("no candidate at all (Candidate: (none), the suite's version pinned out): refused by name",
          run(script, state_file("candidate-none")),
          ok=False, updates=1, list=False, says=[rf"^::error::clang-{VERSION}: its candidate is not {suite}'s"])
    check("a key file of two primary keys, the published one first: refused, nothing written",
          run(script, key=two_keys),
          ok=False, updates=0, list=False, keyring=False, says=[r"^::error::.*: 2 primary key\(s\).*refused"])
    check("a key file of another key: refused, nothing written", run(script, key=other_key),
          ok=False, updates=0, list=False, keyring=False, says=[rf"^::error::.*: 1 primary key\(s\), the first {other}"])

    # the same source elsewhere, each entry named for what it is
    # the file and the line add-apt-repository wrote for llvm.sh in qb's sanitize job of 2026-11-13
    llvm_sh = f"archive_uri-https_apt_llvm_org_{code}_-{code}.list"
    llvm_sh_line = write(llvm_sh, f"deb {uri} {suite} main\n# deb-src {uri} {suite} main\n")

    def named(where: str, what: str) -> str:
        return rf"^::warning::.*{where} lists {re.escape(uri)} {suite} {what}"

    def apt2(etc: Path, state: Path) -> None:
        llvm_sh_line(etc, state)
        (state / "apt2").write_text("")

    check("llvm.sh's line already listed, apt 2.x refusing the two entries: the file named, apt's refusal carried at "
          "once, the source removed again", run(script, apt2),
          **dict(refused, says=[named(rf"{re.escape(llvm_sh)}:1", "with no signed-by"),
                                r"^::error::apt-cache policy cannot read the sources -- E: Conflicting values set for "
                                r"option Signed-By"], never=[r"did not answer"]))
    check("llvm.sh's line already listed, apt 3.0 reading both: the file named in a warning, the source added",
          run(script, llvm_sh_line), **dict(ok, says=[named(rf"{re.escape(llvm_sh)}:1", "with no signed-by")]))
    check("the same source in sources.list itself: named, its line given",
          run(script, lambda etc, state: (etc / "sources.list").write_text(f"# the archive\ndeb {uri} {suite} main\n")),
          **dict(ok, says=[named(r"/etc-apt/sources\.list:2", "with no signed-by")]))
    # the host's own entry of the source, signed-by a keyring of the host's (the io runners' image ships
    # /etc/apt/sources.list.d/llvm-22.list = `deb [signed-by=/usr/share/keyrings/llvm.gpg] https://apt.llvm.org/noble/
    # llvm-toolchain-noble-22 main`): reused when the keyring holds the pinned key alone, refused otherwise
    def host_entry(ring: Optional[bytes], file: str = "llvm-22.list", of: str = suite) -> Callable[[Path, Path], None]:
        def setup(etc: Path, state: Path) -> None:
            keyrings = etc.parent / "host-keyrings"
            keyrings.mkdir(exist_ok=True)
            if ring is not None:
                (keyrings / "llvm.gpg").write_bytes(ring)
            (etc / "sources.list.d" / file).write_text(f"deb [signed-by={keyrings / 'llvm.gpg'}] {uri} {of} main\n")
        return setup

    def both(*setups: Callable[[Path, Path], None]) -> Callable[[Path, Path], None]:
        return lambda etc, state: [s(etc, state) for s in setups] and None

    def host_says(what: str, file: str = r"llvm-22\.list:1") -> str:
        return rf"^::{what}.*/{file} lists {re.escape(uri.rstrip('/'))}/ {suite} signed-by "

    reused = dict(ok, list=False, keyring=False, outside=True)
    check("the io runners' image: the source listed signed-by a keyring of the pinned key alone -> that entry reused, "
          "no entry and no keyring of this script's, the host's file and keyring as they were",
          run(script, host_entry(pinned_ring)),
          **dict(reused, says=[host_says("notice") + rf".*llvm\.gpg, which holds the pinned key alone \({PUBLISHED}\): "
                                                     r"that entry is the source -- reused"],
                 never=[r"^::warning::", r"^::error::"]))
    check("the same, the suite then refused (404): told at once, the host's entry left as it was, nothing written",
          run(script, both(host_entry(pinned_ring), state_file("index-refused"))),
          **dict(refused, keyring=False, outside=True,
                 says=[r"^::error::.*llvm-22\.list:1, the host's entry that was used, left as it was"]))
    check("the source listed signed-by a keyring of another key: refused at once, the fingerprints named, nothing written",
          run(script, host_entry(other_ring)),
          ok=False, updates=0, list=False, keyring=False,
          says=[host_says("error") + rf".*llvm\.gpg, in which gpg reads {other} -- the pin is {PUBLISHED}, alone: a "
                                     r"second key for the source, refused"])
    check("the source listed signed-by a keyring of the pinned key AND another: refused at once, both named",
          run(script, host_entry(two_rings)),
          ok=False, updates=0, list=False, keyring=False,
          says=[host_says("error") + rf".*in which gpg reads {PUBLISHED} {other} -- the pin is"])
    check("the source listed signed-by a keyring that is not there: refused at once, 'no key', nothing written",
          run(script, host_entry(None, file="gone.list")),
          ok=False, updates=0, list=False, keyring=False,
          says=[host_says("error", r"gone\.list:1") + r".*in which gpg reads no key -- the pin is"])
    check("another suite of apt.llvm.org (-21) listed signed-by another keyring: named, not refused, the source added",
          run(script, host_entry(other_ring, file="llvm-21.list", of=f"llvm-toolchain-{code}-21")),
          **dict(ok, says=[r"^::notice::.*llvm-21\.list names apt\.llvm\.org too"], never=[r"^::warning::",
                                                                                         r"^::error::"]))
    check("the same source already in a deb822 file without Signed-By: the file named in a warning",
          run(script, write("llvm.sources", f"Types: deb\nURIs: {uri}\nSuites: {suite}\nComponents: main\n")),
          **dict(ok, says=[named(r"llvm\.sources:1", "with no signed-by")]))
    check("a deb822 file of two stanzas, field names in another case: the stanza of the source named, at its line",
          run(script, write("two.sources", f"Types: deb\nURIs: https://example.invalid/apt/\nSuites: {suite}\n"
                                           f"Signed-By: /usr/share/keyrings/x.gpg\n\n# llvm.sh\ntypes: deb\n"
                                           f"uris: {uri}\nsuites: {suite}\ncomponents: main\n")),
          **dict(ok, says=[named(r"two\.sources:7", "with no signed-by")], never=[r"two\.sources:1 "]))
    check("a deb822 stanza of the source with Enabled: no: named as naming the host, no warning",
          run(script, write("off.sources", f"Types: deb\nURIs: {uri}\nSuites: {suite}\nComponents: main\n"
                                           f"Enabled: no\n")),
          **dict(ok, says=[r"^::notice::.*off\.sources names apt\.llvm\.org too"], never=[r"^::warning::"]))
    inline_pin = "".join(f" {line}\n" if line else " .\n" for line in key_file.read_text().splitlines())
    check("a deb822 stanza of the source whose Signed-By holds the pinned key itself: read like a keyring, reused",
          run(script, write("inline.sources", f"Types: deb\nURIs: {uri}\nSuites: {suite}\nComponents: main\n"
                                              f"Signed-By:\n{inline_pin}")),
          **dict(reused, says=[host_says("notice", r"inline\.sources:1") + r"a key written in its Signed-By field, "
                                                                            r"which holds the pinned key alone"]))
    check("a deb822 stanza of the source whose Signed-By holds no key gpg reads: refused at once, nothing written",
          run(script, write("broken.sources", f"Types: deb\nURIs: {uri}\nSuites: {suite}\nComponents: main\n"
                                              f"Signed-By:\n -----BEGIN PGP PUBLIC KEY BLOCK-----\n .\n x\n")),
          ok=False, updates=0, list=False, keyring=False,
          says=[host_says("error", r"broken\.sources:1") + r"a key written in its Signed-By field, in which gpg reads "
                                                             r"no key"])
    check("another URI of the host (http) and another suite listed: named, no warning, the source added",
          run(script, write("other.list", f"deb http://apt.llvm.org/{code}/ {suite} main\n"
                                          f"deb {uri} llvm-toolchain-{code}-19 main\n")),
          **dict(ok, says=[r"^::notice::.*other\.list names apt\.llvm\.org too"], never=[r"^::warning::"]))

    if FAILED:
        print(f"{len(FAILED)} case(s) failed: {', '.join(FAILED)}")
        return 1
    print("every case passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
