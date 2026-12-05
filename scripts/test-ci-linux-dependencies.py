#!/usr/bin/env python3
"""Run the Linux dependency installer's apt.llvm.org step against a stubbed apt, sudo and network (Huly QB-1283).

ci-install-linux-dependencies.sh adds apt.llvm.org's repository itself. The archive key is read beside it
(llvm-snapshot.gpg.key, never fetched) and dearmored only when gpg reads exactly one primary key in it, of the
fingerprint apt.llvm.org publishes. The source is written with signed-by, the same source listed elsewhere without
that keyring (llvm.sh's line) named in a warning. The source's index is fetched by apt and asked again while nothing
answers or the host fails it with a 5xx; a refusal of the host is told at once, with apt's line, and so is apt
refusing its sources. Each package is installed only when its candidate is the suite's. This runs the real script
with the real gpg; apt-get, apt-cache, wget, sudo, lsb_release and sleep are stubbed first on PATH, and the apt
directory is a temporary one (QB_CI_APT_ETC): nothing is fetched, installed or written outside it. Each case asserts
the exit, the messages, the requests, the pauses asked and the files written. The stubs print what apt 3.0 printed
against a local host for each case (a host answering, refusing with 404, failing with 503, not answering; a package
no source holds), and, for two entries of one source of which one has no signed-by -- which apt 3.0 reads and apt 2.x
refuses -- the refusal in the form apt 2.x prints it (not run here).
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

APT_GET = r'''#!/usr/bin/env bash
S=$STUB_STATE
echo "apt-get $*" >> "$S/apt-get"
list=""
for a in "$@"; do case "$a" in Dir::Etc::sourcelist=*) list=${a#Dir::Etc::sourcelist=} ;; esac; done
case " $* " in
  *" update "*)
    [ -n "$list" ] || exit 0
    read -r _ _ uri suite _ < "$list"
    echo "$uri $suite" >> "$S/updates"
    if [ -f "$S/index-refused" ]; then
      echo "Ign:1 ${uri%/} $suite InRelease"
      echo "Err:2 ${uri%/} $suite Release"
      echo "  404  Not Found [IP: 192.0.2.1 443]"
      echo "Reading package lists..."
      echo "E: The repository '${uri%/} $suite Release' does not have a Release file." >&2
      exit 100
    fi
    left=$(cat "$S/index-failing" 2>/dev/null || echo 0)
    if [ "$left" -gt 0 ]; then
      echo $((left - 1)) > "$S/index-failing"
      echo "Err:1 ${uri%/} $suite InRelease"
      echo "  503  Service Unavailable [IP: 192.0.2.1 443]"
      echo "Reading package lists..."
      echo "E: Failed to fetch ${uri}dists/$suite/InRelease  503  Service Unavailable [IP: 192.0.2.1 443]" >&2
      echo "E: The repository '${uri%/} $suite InRelease' is not signed." >&2
      exit 100
    fi
    left=$(cat "$S/index-unanswered" 2>/dev/null || echo 0)
    if [ "$left" -gt 0 ]; then
      echo $((left - 1)) > "$S/index-unanswered"
      echo "Ign:1 ${uri%/} $suite InRelease"
      echo "Err:1 ${uri%/} $suite InRelease"
      echo "  Could not resolve 'apt.llvm.org'"
      echo "Reading package lists..."
      echo "W: Failed to fetch ${uri}dists/$suite/InRelease  Could not resolve 'apt.llvm.org'" >&2
      echo "W: Some index files failed to download. They have been ignored, or old ones used instead." >&2
      exit 0
    fi
    echo "Get:1 ${uri%/} $suite InRelease [5560 B]"
    echo "Get:2 ${uri%/} $suite/main amd64 Packages [13.6 kB]"
    echo "Reading package lists..."
    echo "$uri $suite" > "$S/index"
    exit 0 ;;
  *" install "*) echo "$*" >> "$S/installed"; exit 0 ;;
esac
exit 0
'''

# apt-cache: `show` finds every package; `policy` answers as apt does: nothing for a package no source holds. Under
# apt2 (a state file), two entries of one source -- the installer's and one with no signed-by in another list -- are
# refused as apt 2.x refuses them; without it they are read, as apt 3.0 reads them
APT_CACHE = r'''#!/usr/bin/env bash
S=$STUB_STATE; L=$QB_CI_APT_ETC/sources.list.d/apt.llvm.org.list
case "$1" in
  show) exit 0 ;;
  policy)
    if [ -f "$L" ] && [ -f "$S/apt2" ]; then
      read -r _ opts uri suite _ < "$L"
      for f in "$QB_CI_APT_ETC"/sources.list.d/*.list; do
        [ "$f" != "$L" ] && [ -f "$f" ] || continue
        if grep -qE "^deb ${uri%/}/? +$suite " "$f"; then
          key=${opts#[signed-by=}; key=${key%]}
          echo "E: Conflicting values set for option Signed-By regarding source ${uri} ${suite}: ${key} != " >&2
          echo "E: The list of sources could not be read." >&2
          exit 100
        fi
      done
    fi
    if [ ! -f "$S/index" ] || [ -f "$S/index-without-clang" ]; then exit 0; fi
    echo "$2:"
    echo "  Installed: (none)"
    read -r uri suite < "$S/index"
    ours="1:${STUB_VERSION}.1.8~++20251202093846+0d0f8c9f5ff5-1~exp1~20251202093906.62"
    if [ -f "$S/candidate-elsewhere" ]; then
      echo "  Candidate: 1:${STUB_VERSION}.9.0-1"
      echo "  Version table:"
      echo "     1:${STUB_VERSION}.9.0-1 500"
      echo "        500 http://archive.ubuntu.com/ubuntu noble/universe amd64 Packages"
      echo "     $ours 500"
      echo "        500 ${uri%/} $suite/main amd64 Packages"
    else
      echo "  Candidate: $ours"
      echo "  Version table:"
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


class Run:
    def __init__(self, rc: int, output: str, tmp: Path):
        state = tmp / "state"
        etc = tmp / "etc-apt"
        self.rc, self.output = rc, output
        read = lambda p: p.read_text().splitlines() if p.exists() else []
        self.updates = read(state / "updates")
        self.slept = [int(x) for x in read(state / "slept")]
        self.installed = read(state / "installed")
        self.wget = read(state / "wget")
        lst = etc / "sources.list.d" / "apt.llvm.org.list"
        self.list = lst.read_text() if lst.exists() else None
        ring = etc / "keyrings" / "apt.llvm.org.gpg"
        self.keyring = primary_keys(ring) if ring.exists() else None
        self.etc = etc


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
        env = dict(os.environ, PATH=f"{bin_dir}:{os.environ['PATH']}", QB_CI_APT_ETC=str(etc), STUB_STATE=str(state),
                   STUB_VERSION=VERSION, LLVM_VERSION=VERSION, GITHUB_ENV=str(tmp / "github-env"))
        env.pop("GITHUB_ACTIONS", None)
        result = subprocess.run(["bash", str(installer), *args], env=env, text=True, capture_output=True, timeout=120)
        return Run(result.returncode, result.stdout + result.stderr, tmp)


FAILED: List[str] = []


def check(case: str, run_: Run, **want) -> None:
    """want: ok (bool), updates (int), slept (list), says (regexes), never (regexes), list (bool), keyring (bool),
    installs (list of packages the last install names)"""
    bad = []
    if (run_.rc == 0) != want["ok"]:
        bad.append(f"exit {run_.rc}, {'0' if want['ok'] else 'not 0'} expected")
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

    def write(name: str, text: str) -> Callable[[Path, Path], None]:
        return lambda etc, state: (etc / "sources.list.d" / name).write_text(text)

    def state_file(name: str, text: str = "") -> Callable[[Path, Path], None]:
        return lambda etc, state: (state / name).write_text(text)

    ok = dict(ok=True, updates=1, slept=[], list=True, keyring=True, installs=packages)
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
    check("the index unanswered twice: asked three times, 10 s then 20 s apart",
          run(script, state_file("index-unanswered", "2")),
          **dict(ok, updates=3, slept=[10, 20], says=[rf"^::warning::.*{index_url} did not answer \(attempt 2/3\)"]))
    check("the index unanswered three times: the host and the URL named, the source removed again",
          run(script, state_file("index-unanswered", "3")),
          ok=False, updates=3, slept=[10, 20], list=False,
          says=[rf"^::error::.*apt\.llvm\.org did not answer {index_url} in 3 attempts"])
    check("the host fails the index twice (503): asked three times, the status named",
          run(script, state_file("index-failing", "2")),
          **dict(ok, updates=3, slept=[10, 20],
                 says=[rf"^::warning::.*{index_url} answered 503 Service Unavailable \(attempt 2/3\)"],
                 never=[r"did not answer"]))
    check("the host fails it three times (503): the host, the URL and the status named, the source removed again",
          run(script, state_file("index-failing", "3")),
          ok=False, updates=3, slept=[10, 20], list=False,
          says=[rf"^::error::.*apt\.llvm\.org answered {index_url} with 503 Service Unavailable 3 times"])
    check("the host refuses the suite (404): asked once, apt's line carried, the source removed again",
          run(script, state_file("index-refused")),
          ok=False, updates=1, slept=[], list=False,
          says=[r"^::error::.*refused it.*E: The repository '.*' does not have a Release file\."],
          never=[r"did not answer"])
    check("the suite's index arrived and names no clang of the version: told at once, the source removed again",
          run(script, state_file("index-without-clang")),
          ok=False, updates=1, slept=[], list=False,
          says=[rf"^::error::.*{suite} arrived and names no clang-{VERSION}"], never=[r"did not answer"])
    check("the candidate elsewhere (a higher version in the distribution's archive): refused by name",
          run(script, state_file("candidate-elsewhere")),
          ok=False, updates=1, list=False, says=[rf"^::error::clang-{VERSION}: its candidate is not {suite}'s"])
    check("a key file of two primary keys, the published one first: refused, nothing written",
          run(script, key=two_keys),
          ok=False, updates=0, list=False, keyring=False, says=[r"^::error::.*: 2 primary key\(s\).*refused"])
    check("a key file of another key: refused, nothing written", run(script, key=other_key),
          ok=False, updates=0, list=False, keyring=False, says=[rf"^::error::.*: 1 primary key\(s\), the first {other}"])
    # the file and the line add-apt-repository wrote for llvm.sh in qb's sanitize job of 2026-11-13
    llvm_sh = f"archive_uri-https_apt_llvm_org_{code}_-{code}.list"
    llvm_sh_line = write(llvm_sh, f"deb {uri} {suite} main\n# deb-src {uri} {suite} main\n")
    warned = rf"^::warning::.*{re.escape(llvm_sh)} already lists {re.escape(uri)} {suite} without signed-by="

    def apt2(etc: Path, state: Path) -> None:
        llvm_sh_line(etc, state)
        (state / "apt2").write_text("")

    check("llvm.sh's line already listed, apt 2.x refusing the two entries: the file named, apt's refusal carried at "
          "once, the source removed again", run(script, apt2),
          ok=False, updates=1, slept=[], list=False,
          says=[warned, r"^::error::apt-cache policy cannot read the sources -- E: Conflicting values set for option "
                        r"Signed-By"], never=[r"did not answer"])
    check("llvm.sh's line already listed, apt 3.0 reading both: the file named in a warning, the source added",
          run(script, llvm_sh_line), **dict(ok, says=[warned]))
    check("the same source already in a deb822 file without Signed-By: the file named in a warning",
          run(script, write("llvm.sources", f"Types: deb\nURIs: {uri}\nSuites: {suite}\nComponents: main\n")),
          **dict(ok, says=[r"^::warning::.*llvm\.sources already lists"]))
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
