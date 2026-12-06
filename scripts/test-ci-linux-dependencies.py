#!/usr/bin/env python3
"""Run the Linux dependency installer's apt.llvm.org step against a stubbed apt, sudo and network (Huly QB-1283).

ci-install-linux-dependencies.sh adds apt.llvm.org's repository itself. The archive key is read beside it
(llvm-snapshot.gpg.key, never fetched) and dearmored only when gpg reads exactly one primary key in it, of the
fingerprint apt.llvm.org publishes, valid. The source is written with signed-by in zz-apt.llvm.org.list, read after the
host's lists; that list of an earlier run is removed before the general update. A host that lists the source is read
BEFORE the general update reads it: its entries parsed as apt reads them (the file names apt reads, a stanza `Enabled:`
false in any of StringToBool's words), an entry trusted unverified or whose Signed-By is not one path or an inline key
refused by name, the keyring each names judged with no network (of the pinned key alone and valid: a deb entry reused,
nothing of the script's written; any other key, none gpg reads, a stale pin: refused, the fingerprints named; no
signed-by: a warning; where gpg is not installed yet, judged once the base packages bring it), then the suite's index
fetched through a copy of them, its failures told by their class -- never by the general update's three generic
attempts. The source's index is fetched by apt; a refusal of the host (the suite not published -- "does not have", or
"no longer has", a Release file --, a 4xx but 408 and 429 on its InRelease, apt refusing the entries together) and a
key error (gpgv's NO_PUBKEY / EXPKEYSIG, apt 3.0's "Missing key", their W:-only form when the lists of an earlier fetch
are there, a Release that "is not signed" or "is no longer signed") are told at once with apt's line, the key's naming
the keyring that did not verify; every other failure is asked again, three fetches at most, apt's line its status (a
5xx with or without a body, a publish under way, "not valid yet", a 429, nothing answering, apt's lock, a time-out).
Each package is installed only when its candidate is the suite's. The general update is asked three times at most, 15 s
then 30 s apart, apt's last line in each warning and in its error.
This runs the real script with the real gpg; apt-get and apt-cache (one Python stub, APT below), wget, sudo,
lsb_release and sleep are stubbed first on PATH, and the apt directory is a temporary one (QB_CI_APT_ETC): nothing is
fetched, installed or written outside it, and its directories and files take a host's modes (0755, 0644) whatever the
umask. The stub reads the host's sources as apt 2.8.4 does, from apt's behaviour measured on the hosted ubuntu-24.04
(QB-1283 round 61, qb run 47636627390), never from the installer's parser -- sources.list, then the files of
sources.list.d apt reads (ASCII letters, digits, `_`, `-`, `:` and `.`, no leading dot, `.list` or `.sources`) in one
name order; a deb822 stanza disabled by an `Enabled:` apt's StringToBool reads as false (no, false, off, 0, disable,
without, any case; 00, +0, 0x0); a Signed-By a path, a list of paths and fingerprints, or an inline key, wherever its
value stands; Signed-By merged over a source's deb and deb-src entries as apt 2.8.4 merges it (state apt2: an entry
with no signed-by read after one with it refused) or apt 3.0 (kept); the source's trusted option merged as apt does
(two entries that differ refused, in either order), a source trusted unverified taking an index that does not verify;
a keyring verifies only when apt's verifier, which runs as _apt, can read it (the file readable by others, every
directory above it searchable) and it holds the pin; an entry with no signed-by is verified by the global keys
(trusted.gpg, trusted.gpg.d) -- and refuses nothing the script asks of it but records a violation for a restricted
update whose list is neither the host's entries of the source nor one entry signed-by the script's keyring (or the
keyring of the host's deb-src entry), names trusted=, or lacks Dir::Etc::sourceparts=- or APT::Get::List-Cleanup=0.
Each case asserts the exit, the messages, the requests (the restricted updates of the source, and the general
updates that read it), the pauses asked, the files written, that the host's own files kept their bytes, that the
stub recorded no violation, and a failing one that no LLVM package was installed. The stubs print what apt printed
for each case: apt 2.8.4 on the hosted ubuntu-24.04 (QB-1283 round 60, qb runs 47602471103 and 47606186469: NO_PUBKEY,
EXPKEYSIG, the W:-only form of a key error once the lists are there, a 404 / 403 / 5xx / 408 / 429 with and without a
body, a size mismatch, "not valid yet", the Signed-By conflicts, its lists lock; round 61, qb run 47636627390: "no
longer has a Release file", an unsigned Release that "is not signed" or "is no longer signed", the Trusted conflict, a
source trusted unverified) and apt 3.0 on this project's Debian
(rounds 58-60: sqv's "Missing key", the lock). apt's words follow the locale: the stubs answer in French unless LC_ALL
is C, as the script sets it where it reads them.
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
OWN_LIST = "zz-apt.llvm.org.list"
# What https://apt.llvm.org/ publishes for its archive key: "Fingerprint: 6084 F3CF 814B 57C1 CF12 EFD5 15CF 4D18
# AF4F 7421". The vendored key must be that one, alone, and the installer must pin it.
PUBLISHED = "6084F3CF814B57C1CF12EFD515CF4D18AF4F7421"
VERSION = "22"

# apt-get and apt-cache, one stub (the name it runs by says which). apt-get: `install` recorded (gnupg brings gpg
# where the state gpg-arrives says it was missing); `update` of a list (Dir::Etc::sourcelist) is a restricted update of
# the source, recorded in `updates`, checked (violations); `update` of everything reads the host's sources and, when
# they list the source, fetches it too (recorded in `general`); `general-failing` fails that many general updates
# first. A fetch of the source: apt's Signed-By and Trusted merge, then a counter file (timeout, lock, index-race,
# index-not-yet, index-failing, index-throttled, index-failing-body, index-unanswered) fails that many fetches, a flag
# file (index-refused, index-forbidden, index-unsigned, key-missing, key-expired, key-sqv) every one, and a keyring that
# does not verify is NO_PUBKEY -- in W: lines alone, exit 0, once the source's lists of an earlier fetch are there
# (`release`), where a refusal says "no longer has a Release file" and an unsigned Release "is no longer signed"; a
# source trusted unverified takes an index that does not verify, with a W: line, while no lists of it are there.
# apt-cache: `show` finds every package; `policy` reads the host's sources (the merge refuses as apt does) and names the
# suite's candidate once its binary index arrived and a deb entry of the source is listed
APT = r'''#!/usr/bin/env python3
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

S = Path(os.environ["STUB_STATE"])
ETC = Path(os.environ["QB_CI_APT_ETC"])
OWN_KEYRING = str(ETC / "keyrings" / "apt.llvm.org.gpg")
PIN, URI, SUITE = os.environ["STUB_PIN"], os.environ["STUB_URI"], os.environ["STUB_SUITE"]
C = os.environ.get("LC_ALL") == "C"
D, IP = f"{URI}/dists/{SUITE}", "[IP: 192.0.2.1 443]"


def say(en, fr):
    print(en if C else fr, file=sys.stderr)


def note(name, line):
    with (S / name).open("a") as f:
        f.write(line + "\n")


def flag(name):
    return (S / name).exists()


def take(name):
    p = S / name
    left = int(p.read_text().strip() or "0") if p.exists() else 0
    if left <= 0:
        return False
    p.write_text(str(left - 1))
    return True


class Entry:
    def __init__(self, kind, uri, suite, key, where, opts="", trusted=None):
        self.kind, self.uri, self.suite, self.key, self.where, self.opts = kind, uri.rstrip("/"), suite, key, where, opts
        self.trusted = trusted  # the entry's trusted option as apt reads it: True, False, or None (not given)


def string_to_bool(text, default):
    """apt's StringToBool (apt-pkg/contrib/strutl.cc), measured on apt 2.8.4 through Enabled: (QB-1283 round 61, qb run
    47636627390): a value strtol reads whole (base 0) as 0 or 1 is that; then no / false / without / off / disable and
    yes / true / with / on / enable in any case; anything else, the empty value included, the default"""
    t = text.strip()
    m = re.fullmatch(r"([+-]?)(0[xX][0-9a-fA-F]+|0[0-7]*|[1-9][0-9]*)", t)
    if m:
        digits = m.group(2)
        v = int(digits, 16) if digits[:2] in ("0x", "0X") else int(digits, 8) if digits.startswith("0") else int(digits)
        v = -v if m.group(1) == "-" else v
        if v in (0, 1):
            return bool(v)
    if t.lower() in ("no", "false", "without", "off", "disable"):
        return False
    if t.lower() in ("yes", "true", "with", "on", "enable"):
        return True
    return default


def read_entries(path):
    """Every enabled entry of a sources file: one-line, or deb822 (*.sources) stanza by stanza (disabled by an
    `Enabled:` StringToBool reads as false); its key the signed-by value -- a path, a list or fingerprints as written,
    the inline key's text, or "" for none --, its trusted option as StringToBool reads it (default false)"""
    out, text = [], path.read_text() if path.is_file() else ""
    if path.suffix != ".sources":
        for n, line in enumerate(text.splitlines(), 1):
            m = re.match(r"^\s*(deb|deb-src)\s+(?:\[([^]]*)\]\s+)?(\S+)\s+(\S+)", line)
            if m:
                opts = m.group(2) or ""
                key = next((o.split("=", 1)[1] for o in opts.split() if o.startswith("signed-by=")), "")
                given = next((o.split("=", 1)[1] for o in opts.split() if o.startswith("trusted=")), None)
                trusted = None if given is None else string_to_bool(given, False)
                out.append(Entry(m.group(1), m.group(3), m.group(4), key, f"{path}:{n}", opts, trusted))
        return out
    fields, at, field = {}, 0, ""
    for n, line in enumerate(text.splitlines() + [""], 1):
        if not line.strip():
            if fields and string_to_bool((fields.get("enabled") or [""])[0], True):
                key = "\n".join(fields.get("signed-by", [])).strip()
                trusted = None if "trusted" not in fields else string_to_bool((fields["trusted"] or [""])[0], False)
                for kind in fields.get("types", [""])[0].split():
                    for uri in fields.get("uris", [""])[0].split():
                        for suite in fields.get("suites", [""])[0].split():
                            out.append(Entry(kind, uri, suite, key, f"{path}:{at}", "", trusted))
            fields, at, field = {}, 0, ""
        elif line.startswith("#"):
            continue
        elif line[0] in " \t":
            if field == "signed-by":
                fields[field].append("" if line[1:] == "." else line[1:])
        else:
            at = at or n
            field, _, value = line.partition(":")
            field = field.strip().lower()
            fields[field] = [value.strip()] if value.strip() else []
    return out


def host_files(but=None):
    """apt's order: sources.list, then sources.list.d's *.list and *.sources in one name order -- of the names apt
    reads, measured on apt 2.8.4 (qb run 47636627390): ASCII letters, digits, `_`, `-`, `:` and `.`, not beginning with
    a dot, the extension in lower case (`+`, `~`, `@`, `,`, `=`, a space, a non-ASCII letter, a leading dot and `.LIST`
    each left unread, silently)"""
    d = ETC / "sources.list.d"
    parts = sorted((p for p in d.iterdir() if p.suffix in (".list", ".sources") and re.fullmatch(r"[A-Za-z0-9_:.-]+", p.name)
                    and not p.name.startswith(".")), key=lambda p: p.name.encode())
    return [p for p in [ETC / "sources.list", *parts] if p.is_file() and str(p) != str(but)]


def of_source(entries):
    return [e for e in entries if e.uri == URI and e.suite == SUITE]


def host_entries(but=None):
    return of_source([e for f in host_files(but) for e in read_entries(f)])


def shown(key):
    return "(an inline key)" if key.startswith("-----BEGIN") else key


def merge(entries):
    """apt's Signed-By of one source, over its deb and deb-src entries in reading order (debmetaindex.cc SetSignedBy):
    a set value after an empty one replaces it, two set values that differ conflict, and an empty value after a set
    one conflicts on apt 2.8.4 (state apt2) and is kept by apt 3.0. Then its Trusted (SetTrusted): the entries' trusted
    options must be the same -- given or not --, else apt refuses them, in either order (measured on apt 2.8.4, qb run
    47636627390: [trusted=yes] beside an entry without the option). (key, trusted, None) or (None, None, apt's line)"""
    cur = None
    for e in entries:
        if cur is None or e.key == cur:
            cur = e.key
        elif cur == "":
            cur = e.key
        elif e.key == "" and not flag("apt2"):
            continue
        else:
            return None, None, f"E: Conflicting values set for option Signed-By regarding source {URI}/ {SUITE}: {shown(cur)} != {shown(e.key)}"
    if len({e.trusted for e in entries}) > 1:
        return None, None, f"E: Conflicting values set for option Trusted regarding source {URI}/ {SUITE}"
    return cur or "", bool(entries) and entries[0].trusted is True, None


def fingerprints(path):
    with tempfile.TemporaryDirectory() as home:
        r = subprocess.run([os.environ["STUB_GPG"], "--batch", "--with-colons", "--show-keys", path],
                           env=dict(os.environ, GNUPGHOME=home), capture_output=True, text=True)
    return [line.split(":")[9] for line in r.stdout.splitlines() if line.startswith("fpr:")]


def readable_by_apt(p):
    """apt's verifier runs as _apt: the file readable by others, every directory above it searchable by others"""
    try:
        if not p.is_file() or not p.stat().st_mode & 0o004:
            return False
        return all(d.stat().st_mode & 0o001 for d in p.resolve().parents)
    except OSError:
        return False


def global_keys():
    glob = [ETC / "trusted.gpg"] + sorted((ETC / "trusted.gpg.d").glob("*") if (ETC / "trusted.gpg.d").is_dir() else [])
    return any(p.is_file() and PIN in fingerprints(str(p)) for p in glob)


def verifies(key):
    if key.startswith("-----BEGIN"):  # apt hands an inline key to its verifier itself
        with tempfile.NamedTemporaryFile("w", suffix=".asc", delete=False) as f:
            f.write(key + "\n")
        try:
            return PIN in fingerprints(f.name)
        finally:
            os.unlink(f.name)
    if key:  # paths and fingerprints, separated by commas or white space (measured on apt 2.8.4: both read)
        for item in (i for i in re.split(r"[,\s]+", key) if i):
            if item.startswith("/") and readable_by_apt(Path(item)) and PIN in fingerprints(item):
                return True
            if item.rstrip("!").upper() == PIN and global_keys():
                return True
        return False
    return global_keys()


def unsigned():
    say(f"E: The repository '{URI} {SUITE} InRelease' is not signed.", f"E: Le depot << {URI} {SUITE} InRelease >> n'est pas signe.")


def unreadable():
    say("E: The list of sources could not be read.", "E: La liste des sources ne peut etre lue.")


def fetch(entries):
    key, trusted, conflict = merge(entries)
    if conflict:
        print(conflict, file=sys.stderr)
        unreadable()
        sys.exit(100)
    kept = flag("release")  # the source's lists of an earlier fetch
    u = URI
    if take("timeout"):
        sys.exit(124)
    if take("lock"):
        say("E: Could not get lock /var/lib/apt/lists/lock. It is held by process 4242 (apt-get)",
            "E: Impossible d'obtenir le verrou /var/lib/apt/lists/lock. Il est tenu par le processus 4242 (apt-get)")
        say("E: Unable to lock directory /var/lib/apt/lists/", "E: Impossible de verrouiller le repertoire /var/lib/apt/lists/")
        sys.exit(100)
    if flag("index-refused"):  # with the lists of an earlier fetch there: "no longer has" (apt 2.8.4, qb run 47636627390)
        print(f"Ign:1 {u} {SUITE} InRelease"); print(f"Err:2 {u} {SUITE} Release"); print(f"  404  Not Found {IP}")
        if kept:
            say(f"E: The repository '{u} {SUITE} Release' no longer has a Release file.",
                f"E: Le depot << {u} {SUITE} Release >> n'a plus de fichier Release.")
        else:
            say(f"E: The repository '{u} {SUITE} Release' does not have a Release file.",
                f"E: Le depot << {u} {SUITE} Release >> n'a pas de fichier Release.")
        sys.exit(100)
    if flag("index-forbidden"):
        print(f"Err:1 {u} {SUITE} InRelease"); print(f"  403  Forbidden {IP}")
        say(f"E: Failed to fetch {D}/InRelease  403  Forbidden {IP}", f"E: Impossible de recuperer {D}/InRelease  403  Forbidden {IP}")
        unsigned()
        sys.exit(100)
    if flag("index-unsigned"):  # a Release with no InRelease and no Release.gpg (apt 2.8.4, qb run 47636627390)
        print(f"Ign:1 {u} {SUITE} InRelease"); print(f"Get:2 {u} {SUITE} Release [287 B]"); print(f"Ign:3 {u} {SUITE} Release.gpg")
        if kept:  # before apt looks at a trusted option (measured: [trusted=yes signed-by=...] refused the same)
            say(f"E: The repository '{u} {SUITE} Release' is no longer signed.", f"E: Le depot << {u} {SUITE} Release >> n'est plus signe.")
            sys.exit(100)
        if not trusted:
            say(f"E: The repository '{u} {SUITE} Release' is not signed.", f"E: Le depot << {u} {SUITE} Release >> n'est pas signe.")
            sys.exit(100)
    elif trusted and not kept and (flag("key-missing") or not verifies(key)):
        # the source trusted unverified: apt warns and takes the index (apt 2.8.4, qb run 47636627390, [trusted=yes]
        # with no key: `W: GPG error ... NO_PUBKEY`, exit 0, the candidate the suite's)
        print(f"Get:1 {u} {SUITE} InRelease [5560 B]"); print(f"Ign:1 {u} {SUITE} InRelease")
        say(f"W: GPG error: {u} {SUITE} InRelease: The following signatures couldn't be verified because the public key is not "
            "available: NO_PUBKEY 15CF4D18AF4F7421", f"W: Erreur de GPG : {u} {SUITE} InRelease : NO_PUBKEY 15CF4D18AF4F7421")
    elif flag("key-missing") or flag("key-expired") or flag("key-sqv") or not verifies(key):
        # with the lists of an earlier fetch there, trusted=yes or not: the W: lines and the old index (measured)
        print(f"Get:1 {u} {SUITE} InRelease [5560 B]"); print(f"Err:1 {u} {SUITE} InRelease")
        if flag("key-expired"):
            why = "The following signatures were invalid: EXPKEYSIG 15CF4D18AF4F7421 Sylvestre Ledru - Debian LLVM packages"
        elif flag("key-sqv"):
            why = (f"Sub-process /usr/bin/sqv returned an error code (1), error message is: Missing key {PIN}, which is "
                   "needed to verify signature.")
        else:
            why = "The following signatures couldn't be verified because the public key is not available: NO_PUBKEY 15CF4D18AF4F7421"
        print(f"  {why}")
        gpg_error = ("OpenPGP signature verification failed" if flag("key-sqv") else "GPG error")
        if kept:  # apt 2.8.4, measured: W: lines alone and exit 0, the previous index kept
            say(f"W: An error occurred during the signature verification. The repository is not updated and the previous "
                f"index files will be used. {gpg_error}: {u} {SUITE} InRelease: {why}",
                f"W: Une erreur s'est produite lors de la verification de la signature. {gpg_error}: {u} {SUITE} InRelease: {why}")
            say(f"W: Failed to fetch {D}/InRelease  {why}", f"W: Impossible de recuperer {D}/InRelease  {why}")
            say("W: Some index files failed to download. They have been ignored, or old ones used instead.",
                "W: Le telechargement de quelques fichiers d'index a echoue.")
            sys.exit(0)
        say(f"W: {gpg_error}: {u} {SUITE} InRelease: {why}", f"W: {gpg_error} : {u} {SUITE} InRelease : {why}")
        unsigned()
        sys.exit(100)
    if take("index-race"):
        print(f"Get:1 {u} {SUITE} InRelease [5560 B]"); print(f"Get:2 {u} {SUITE}/main amd64 Packages [13.5 kB]")
        print(f"Err:2 {u} {SUITE}/main amd64 Packages")
        print(f"  File has unexpected size (13512 != 13498). Mirror sync in progress? {IP}")
        say(f"E: Failed to fetch {D}/main/binary-amd64/Packages  File has unexpected size (13512 != 13498). Mirror sync in progress? {IP}",
            f"E: Impossible de recuperer {D}/main/binary-amd64/Packages  Le fichier n'a pas la taille attendue (13512 != 13498). Synchronisation du miroir en cours ? {IP}")
        say("E: Some index files failed to download. They have been ignored, or old ones used instead.",
            "E: Le telechargement de quelques fichiers d'index a echoue.")
        sys.exit(100)
    if take("index-not-yet"):
        print(f"Get:1 {u} {SUITE} InRelease [5560 B]")
        say(f"E: Release file for {D}/InRelease is not valid yet (invalid for another 2h 59min 48s). Updates for this repository will not be applied.",
            f"E: Le fichier Release pour {D}/InRelease n'est pas encore valable (invalide pendant encore 2h 59min 48s).")
        sys.exit(100)
    for counter, code, text in (("index-failing", "503", "Service Unavailable"), ("index-throttled", "429", "Too Many Requests")):
        if take(counter):
            print(f"Err:1 {u} {SUITE} InRelease"); print(f"  {code}  {text} {IP}")
            say(f"E: Failed to fetch {D}/InRelease  {code}  {text} {IP}", f"E: Impossible de recuperer {D}/InRelease  {code}  {text} {IP}")
            unsigned()
            sys.exit(100)
    if take("index-failing-body"):
        print(f"Ign:1 {u} {SUITE} InRelease\n" * 3 + f"Err:1 {u} {SUITE} InRelease\n  503  Service Unavailable {IP}")
        say(f"W: Failed to fetch {D}/InRelease  503  Service Unavailable {IP}", f"W: Impossible de recuperer {D}/InRelease  503  Service Unavailable {IP}")
        say("W: Some index files failed to download. They have been ignored, or old ones used instead.",
            "W: Le telechargement de quelques fichiers d'index a echoue.")
        sys.exit(0)
    if take("index-unanswered"):
        print(f"Ign:1 {u} {SUITE} InRelease"); print(f"Err:1 {u} {SUITE} InRelease"); print("  Could not resolve 'apt.llvm.org'")
        say(f"W: Failed to fetch {D}/InRelease  Could not resolve 'apt.llvm.org'",
            f"W: Impossible de recuperer {D}/InRelease  Echec de la resolution de << apt.llvm.org >>")
        say("W: Some index files failed to download. They have been ignored, or old ones used instead.",
            "W: Le telechargement de quelques fichiers d'index a echoue.")
        sys.exit(0)
    print(f"Get:1 {u} {SUITE} InRelease [5560 B]")
    (S / "release").write_text("")
    if any(e.kind == "deb" for e in entries):
        print(f"Get:2 {u} {SUITE}/main amd64 Packages [13.6 kB]")
        (S / "index").write_text(f"{URI}/ {SUITE}\n")
    if any(e.kind == "deb-src" for e in entries):
        print(f"Get:3 {u} {SUITE}/main Sources [2217 B]")
    sys.exit(0)


def same_key(copied, host):
    if host.startswith("-----BEGIN"):
        p = Path(copied)
        return p.is_file() and p.read_text().strip() == host.strip()
    return copied == host


def check_restricted(args, path):
    """A restricted update (review 59 m2): its list is the host's entries of the source copied -- their order, kinds and
    keyrings, an inline key a file of its text -- or one deb entry signed-by the script's keyring, or by the keyring of
    the host's deb-src entry; never trusted=; Dir::Etc::sourceparts=- and APT::Get::List-Cleanup=0 given"""
    bad = [f"{o} not given" for o in ("Dir::Etc::sourceparts=-", "APT::Get::List-Cleanup=0") if o not in args]
    text = path.read_text() if path.is_file() else ""
    got, host = of_source(read_entries(path)), host_entries(but=path)
    if "trusted=" in text:
        bad.append("trusted= in the list")
    copy = len(got) == len(host) > 0 and all(a.kind == b.kind and same_key(a.key, b.key) for a, b in zip(got, host))
    one = len(got) == 1 and got[0].kind == "deb" and got[0].key != "" and (
        got[0].key == OWN_KEYRING or any(h.kind == "deb-src" and h.key == got[0].key for h in host))
    if not (copy or one):
        bad.append(f"the list is neither the host's entries of the source nor one deb entry signed-by the script's keyring: {text!r}")
    for b in bad:
        note("violations", f"{path}: {b}")


def update(args):
    note("apt-get", "apt-get " + " ".join(args))
    lst = next((a.split("=", 1)[1] for a in args if a.startswith("Dir::Etc::sourcelist=")), None)
    if lst is None:
        if take("general-failing"):
            print(f"Err:1 http://archive.ubuntu.com/ubuntu noble InRelease"); print(f"  503  Service Unavailable {IP}")
            say(f"E: Failed to fetch http://archive.ubuntu.com/ubuntu/dists/noble/InRelease  503  Service Unavailable {IP}",
                f"E: Impossible de recuperer http://archive.ubuntu.com/ubuntu/dists/noble/InRelease  503  Service Unavailable {IP}")
            sys.exit(100)
        entries = host_entries()
        if not entries:
            sys.exit(0)
        note("general", f"{URI} {SUITE}")
    else:
        check_restricted(args, Path(lst))
        entries = of_source(read_entries(Path(lst)))
        note("updates", f"{URI} {SUITE}")
    fetch(entries)


def policy():
    key, trusted, conflict = merge(host_entries())
    if conflict:
        print(conflict, file=sys.stderr)
        unreadable()
        sys.exit(100)
    if not (S / "index").exists() or flag("index-without-clang") or not any(e.kind == "deb" for e in host_entries()):
        sys.exit(0)
    uri, suite = (S / "index").read_text().split()
    if C:
        i, c, t, n = "  Installed:", "  Candidate:", "  Version table:", "(none)"
    else:
        i, c, t, n = "  Installe :", "  Candidat :", "  Table de version :", "(aucun)"
    v = os.environ["STUB_VERSION"]
    ours = f"1:{v}.1.8~++20251202093846+0d0f8c9f5ff5-1~exp1~20251202093906.62"
    print(f"{sys.argv[2]}:")
    if flag("candidate-installed"):
        print(f"{i} {ours}\n{c} {ours}\n{t}\n *** {ours} 500\n        500 {uri.rstrip('/')} {suite}/main amd64 Packages\n        100 /var/lib/dpkg/status")
    elif flag("candidate-none"):
        print(f"{i} {n}\n{c} {n}\n{t}\n     {ours} -1\n         -1 {uri.rstrip('/')} {suite}/main amd64 Packages")
    elif flag("candidate-elsewhere"):
        print(f"{i} {n}\n{c} 1:{v}.9.0-1\n{t}\n     1:{v}.9.0-1 500\n        500 http://archive.ubuntu.com/ubuntu noble/universe amd64 Packages\n"
              f"     {ours} 500\n        500 {uri.rstrip('/')} {suite}/main amd64 Packages")
    else:
        print(f"{i} {n}\n{c} {ours}\n{t}\n     {ours} 500\n        500 {uri.rstrip('/')} {suite}/main amd64 Packages")
    sys.exit(0)


name, args = Path(sys.argv[0]).name, sys.argv[1:]
if name == "apt-get":
    if "update" in args:
        update(args)
    if "install" in args:
        note("installed", " ".join(args))
        if flag("gpg-arrives") and "gnupg" in args and not (Path(os.environ["STUB_SYSBIN"]) / "gpg").exists():
            os.symlink(os.environ["STUB_GPG"], Path(os.environ["STUB_SYSBIN"]) / "gpg")
    sys.exit(0)
if args[:1] == ["policy"]:
    policy()
sys.exit(0)
'''

STUBS = {
    "apt-get": APT,
    "apt-cache": APT,
    "sudo": '#!/usr/bin/env bash\nexec "$@"\n',
    "sleep": '#!/usr/bin/env bash\necho "$1" >> "$STUB_STATE/slept"\n',
    "wget": '#!/usr/bin/env bash\necho "wget $*" >> "$STUB_STATE/wget"\necho "wget: (stub) no network" >&2\nexit 4\n',
    "lsb_release": ('#!/usr/bin/env bash\n. /etc/os-release\n'
                    'case "$1" in -cs) echo "${UBUNTU_CODENAME:-$VERSION_CODENAME}" ;; *) echo "$NAME" ;; esac\n'),
}
GPG = shutil.which("gpg") or "gpg"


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
    own = {Path(f"etc-apt/sources.list.d/{OWN_LIST}"), Path("etc-apt/keyrings/apt.llvm.org.gpg")}
    return {p.relative_to(tmp): p.read_bytes() for d in ("etc-apt", "host-keyrings") if (tmp / d).is_dir()
            for p in sorted((tmp / d).rglob("*")) if p.is_file() and p.relative_to(tmp) not in own}


class Run:
    def __init__(self, rc: int, output: str, tmp: Path, before: dict):
        state = tmp / "state"
        etc = tmp / "etc-apt"
        self.rc, self.output = rc, output
        read = lambda p: p.read_text().splitlines() if p.exists() else []
        self.updates = read(state / "updates")
        self.general = read(state / "general")
        self.violations = read(state / "violations")
        self.slept = [int(x) for x in read(state / "slept")]
        self.installed = read(state / "installed")
        self.wget = read(state / "wget")
        self.sourcelists = re.findall(r"Dir::Etc::sourcelist=(\S+)", "\n".join(read(state / "apt-get")))
        lst = etc / "sources.list.d" / OWN_LIST
        self.list = lst.read_text() if lst.exists() else None
        ring = etc / "keyrings" / "apt.llvm.org.gpg"
        self.keyring = primary_keys(ring) if ring.exists() else None
        self.etc = etc
        after = host_files(tmp)
        self.touched = sorted(str(p) for p in set(before) | set(after) if before.get(p) != after.get(p))


def without_gpg(tmp: Path) -> str:
    """A PATH directory of every program of the system's but gpg: the host before its base packages brought gnupg"""
    sysbin = tmp / "sysbin"
    sysbin.mkdir()
    for d in ("/usr/local/sbin", "/usr/local/bin", "/usr/sbin", "/usr/bin", "/sbin", "/bin"):
        if not os.path.isdir(d):
            continue
        for name in os.listdir(d):
            target = Path(d) / name
            if name != "gpg" and not (sysbin / name).exists() and os.access(target, os.X_OK) and target.is_file():
                (sysbin / name).symlink_to(target)
    return str(sysbin)


def run(script: Path, setup: Optional[Callable[[Path, Path], None]] = None, args=("--llvm-clang",),
        key: Optional[bytes] = None, pin: str = PUBLISHED, no_gpg: bool = False) -> Run:
    with tempfile.TemporaryDirectory(prefix="qb-llvm-apt-") as tmp:
        tmp = Path(tmp)
        tmp.chmod(0o755)  # what apt's verifier (_apt) reads must be readable by others: the host's keyrings are
        bin_dir, state, etc = tmp / "bin", tmp / "state", tmp / "etc-apt"
        for d in (bin_dir, state, etc / "sources.list.d"):
            d.mkdir(parents=True)
        for name, body in STUBS.items():
            (bin_dir / name).write_text(body)
            (bin_dir / name).chmod(0o755)
        installer = script
        if key is not None or pin != PUBLISHED:  # the installer and a key of the case's beside it, its pin the case's
            (tmp / "scripts").mkdir()
            installer = tmp / "scripts" / script.name
            installer.write_text(script.read_text().replace(PUBLISHED, pin))
            (tmp / "scripts" / KEY_NAME).write_bytes(key if key is not None else script.with_name(KEY_NAME).read_bytes())
        if setup:
            setup(etc, state)
        # the host's apt directory and keyrings as a host has them, whatever umask this test runs under: directories
        # 0755, files 0644 -- under 027 or 077 apt's verifier (_apt) would read none of them, and every case of a host
        # keyring would be a NO_PUBKEY (review 60 d10)
        for d in (etc, tmp / "host-keyrings"):
            for p in ([d, *d.rglob("*")] if d.is_dir() else []):
                if not p.is_symlink():
                    p.chmod(0o755 if p.is_dir() else 0o644)
        before = host_files(tmp)
        path = f"{bin_dir}:{without_gpg(tmp)}" if no_gpg else f"{bin_dir}:{os.environ['PATH']}"
        if no_gpg:
            (state / "gpg-arrives").write_text("")
        code = codename()
        env = dict(os.environ, PATH=path, QB_CI_APT_ETC=str(etc), STUB_STATE=str(state), STUB_VERSION=VERSION,
                   LLVM_VERSION=VERSION, GITHUB_ENV=str(tmp / "github-env"), STUB_PIN=pin, STUB_GPG=GPG,
                   STUB_SYSBIN=str(tmp / "sysbin"), STUB_URI=f"https://apt.llvm.org/{code}",
                   STUB_SUITE=f"llvm-toolchain-{code}-{VERSION}")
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
    """want: ok (bool), updates (int: restricted updates of the source), general (int: general updates that read it),
    slept (list), says (regexes), never (regexes), list (bool), keyring (bool), installs (list of packages the last
    install names), outside (bool: every restricted update through a list outside the host's sources); a run that fails
    must have installed no LLVM package, no run may touch a host's file, and the stub must have recorded no violation"""
    bad = []
    if (run_.rc == 0) != want["ok"]:
        bad.append(f"exit {run_.rc}, {'0' if want['ok'] else 'not 0'} expected")
    if run_.touched:
        bad.append(f"the host's files touched: {run_.touched}")
    if run_.violations:
        bad.append(f"the apt stub recorded {run_.violations}")
    if "outside" in want and run_.sourcelists:
        inside = [s for s in run_.sourcelists if s.startswith(str(run_.etc))]
        if want["outside"] != (not inside):
            bad.append(f"the index fetched through {run_.sourcelists}")
    if not want["ok"]:
        llvm = sorted({p for line in run_.installed for p in line.split() if p in LLVM_PACKAGES})
        if llvm:
            bad.append(f"installed {llvm} on a run that fails")
    if "updates" in want and len(run_.updates) != want["updates"]:
        bad.append(f"{len(run_.updates)} restricted updates of the source, {want['updates']} expected")
    if "general" in want and len(run_.general) != want["general"]:
        bad.append(f"{len(run_.general)} general updates read the source, {want['general']} expected")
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

    # keys made here: the published one with another after it (one armored block), the other alone, and three of
    # their own for a case's pin (valid, expired, revoked: gpg's validity field)
    with tempfile.TemporaryDirectory(prefix="qb-llvm-keys-") as home:
        home = Path(home)
        home.chmod(0o700)
        gen = ("--pinentry-mode", "loopback", "--passphrase", "")
        gpg(home, "--import", str(key_file))
        gpg(home, *gen, "--quick-gen-key", "qb installer test <qb-installer-test@invalid>", "ed25519", "sign", "never")
        gpg(home, *gen, "--quick-gen-key", "qb installer pin <qb-installer-pin@invalid>", "ed25519", "sign", "never")
        gpg(home, *gen, "--faked-system-time", "20200101T000000", "--quick-gen-key",
            "qb installer expired <qb-installer-expired@invalid>", "ed25519", "sign", "1d")
        gpg(home, *gen, "--quick-gen-key", "qb installer revoked <qb-installer-revoked@invalid>", "ed25519", "sign", "never")

        def fpr_of(uid: str) -> str:
            return primaries(gpg(home, "--with-colons", "--list-keys", uid).splitlines())[0]
        other, mine, expired, revoked = (fpr_of(u) for u in ("qb-installer-test@", "qb-installer-pin@",
                                                             "qb-installer-expired@", "qb-installer-revoked@"))
        rev = (home / "openpgp-revocs.d" / f"{revoked}.rev").read_text().replace(":-----BEGIN", "-----BEGIN")
        (home / "rev.asc").write_text(rev)
        gpg(home, "--import", str(home / "rev.asc"))
        two_keys = gpg(home, "--armor", "--export", PUBLISHED, other).encode()
        other_key = gpg(home, "--armor", "--export", other).encode()
        mine_key, expired_key, revoked_key = (gpg(home, "--armor", "--export", f).encode() for f in (mine, expired, revoked))
        subprocess.run(["gpgconf", "--kill", "gpg-agent"], env=dict(os.environ, GNUPGHOME=str(home)),
                       capture_output=True)
    with tempfile.TemporaryDirectory(prefix="qb-llvm-plant-") as d:
        (Path(d) / "two").write_bytes(two_keys)
        planted = primary_keys(Path(d) / "two")
        states = {}
        for n, k in (("expired", expired_key), ("revoked", revoked_key), ("mine", mine_key)):
            (Path(d) / n).write_bytes(k)
            states[n] = subprocess.run(["gpg", "--batch", "--with-colons", "--show-keys", str(Path(d) / n)],
                                       env=dict(os.environ, GNUPGHOME=d), text=True, capture_output=True).stdout
    if planted != [PUBLISHED, other]:
        FAILED.append("the two-key fixture")
        print(f"FAIL the two-key fixture reads {planted}, not the published key first and another second")
    if not (states["expired"].startswith("pub:e:") and states["revoked"].startswith("pub:r:")
            and states["mine"].startswith("pub:-:")):
        FAILED.append("the stale-key fixtures")
        print(f"FAIL the stale-key fixtures: gpg reads {states}")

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

    def both(*setups: Callable[[Path, Path], None]) -> Callable[[Path, Path], None]:
        return lambda etc, state: [s(etc, state) for s in setups] and None

    def global_pin(etc: Path, state: Path) -> None:
        """llvm.sh's key among the global keys: /etc/apt/trusted.gpg.d/apt.llvm.org.asc, as its `tee` writes it"""
        (etc / "trusted.gpg.d").mkdir(exist_ok=True)
        (etc / "trusted.gpg.d" / "apt.llvm.org.asc").write_bytes(key_file.read_bytes())

    # the stubs' own control: apt-cache answers in the C locale only when asked for it, so a locale the script did not
    # set is one it would read French in
    with tempfile.TemporaryDirectory(prefix="qb-llvm-locale-") as d:
        stub, st, etc = Path(d) / "apt-cache", Path(d) / "state", Path(d) / "etc"
        stub.write_text(APT)
        st.mkdir()
        (etc / "sources.list.d").mkdir(parents=True)
        (etc / "sources.list.d" / "one.list").write_text(f"deb {uri} {suite} main\n")
        (st / "index").write_text(f"{uri} {suite}\n")
        base = {k: v for k, v in os.environ.items() if k != "LC_ALL"}
        base.update(STUB_STATE=str(st), STUB_VERSION=VERSION, QB_CI_APT_ETC=str(etc), STUB_PIN=PUBLISHED,
                    STUB_URI=uri.rstrip("/"), STUB_SUITE=suite, STUB_GPG=GPG)
        said = [subprocess.run([sys.executable, str(stub), "policy", f"clang-{VERSION}"], env=dict(base, **extra),
                               text=True, capture_output=True).stdout for extra in ({}, {"LC_ALL": "C"})]
    if "  Candidat :" in said[0] and "  Candidate:" in said[1]:
        print("PASS the stubs answer in French unless LC_ALL is C")
    else:
        FAILED.append("the stubs' locale")
        print(f"FAIL the stubs' locale: without LC_ALL {said[0]!r}, with LC_ALL=C {said[1]!r}")

    ok = dict(ok=True, updates=1, general=0, slept=[], list=True, keyring=True, installs=packages)
    failed_once = dict(ok, updates=2, slept=[10])
    refused = dict(ok=False, updates=1, general=0, slept=[], list=False)
    r = run(script)
    check("apt.llvm.org answering", r, **ok)
    want_list = f"deb [signed-by={r.etc}/keyrings/apt.llvm.org.gpg] {uri} {suite} main\n"
    if r.list != want_list or r.keyring != [PUBLISHED]:
        FAILED.append("the source and its keyring")
        print(f"FAIL the source and its keyring: {r.list!r} (want {want_list!r} in {OWN_LIST}), keyring {r.keyring}")
    else:
        print(f"PASS the source signed-by the keyring, in {OWN_LIST}, the keyring the published key alone")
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
    check("a key apt does not hold (apt 3.0's sqv, 'Missing key'): told at once by its W: line",
          run(script, state_file("key-sqv")),
          **dict(refused, says=[key_error.format(r"W: OpenPGP signature verification failed: .*Missing key")]))
    check("the suite's lists of an earlier fetch there, the key then failing: apt 2.8.4's W: lines alone and exit 0 -- "
          "still a key error, never the old index",
          run(script, both(state_file("release"), state_file("index", f"{uri} {suite}\n"), state_file("key-missing"))),
          **dict(refused, says=[key_error.format("W: An error occurred during the signature verification.*NO_PUBKEY")]))
    check("the suite's lists of an earlier fetch there, the key then failing under sqv (apt 3.0's W:-only form): a key "
          "error, never the old index",
          run(script, both(state_file("release"), state_file("index", f"{uri} {suite}\n"), state_file("key-sqv"))),
          **dict(refused, says=[key_error.format("W: An error occurred during the signature verification.*OpenPGP signature "
                                                 "verification failed: .*Missing key")]))
    # the forms apt prints once the suite's lists of an earlier fetch are there (review 60 d5; measured on apt 2.8.4)
    check("the suite's lists of an earlier fetch there, then the suite refused (404): 'no longer has a Release file', "
          "told at once",
          run(script, both(state_file("release"), state_file("index-refused"))),
          **dict(refused, says=[r"^::error::.*refused it, not asked again -- E: The repository '.*' no longer has a Release "
                                r"file\."], never=[r"attempt [12]/3"]))
    check("a Release with no signature (no InRelease, no Release.gpg): 'is not signed', a key error told at once",
          run(script, state_file("index-unsigned")),
          **dict(refused, says=[key_error.format(r"E: The repository '.*' is not signed\.")], never=[r"attempt [12]/3"]))
    check("the suite's lists of an earlier fetch there, then a Release with no signature: 'is no longer signed', a key "
          "error told at once",
          run(script, both(state_file("release"), state_file("index-unsigned"))),
          **dict(refused, says=[key_error.format(r"E: The repository '.*' is no longer signed\.")],
                 never=[r"attempt [12]/3"]))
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

    # the general update (apt_retry): three attempts at most, 15 s then 30 s apart, apt's last line in each
    check("the general update failing twice: asked again 15 s then 30 s after, apt's line in each warning",
          run(script, state_file("general-failing", "2")),
          **dict(ok, slept=[15, 30], says=[r"^::warning::apt-get update failed \(attempt 2/3\): E: .*archive\.ubuntu\.com"
                                           r".*503.*; again in 30 s"]))
    check("the general update failing three times: no pause after the third, apt's last line in the error, never "
          "'retrying'", run(script, state_file("general-failing", "3")),
          ok=False, updates=0, slept=[15, 30], list=False,
          says=[r"^::error::apt-get update failed three times, the last -- E: .*archive\.ubuntu\.com"],
          never=[r"retrying"])

    # the same source elsewhere, each entry named for what it is
    # the file and the line add-apt-repository wrote for llvm.sh in qb's sanitize job of 2026-11-13
    llvm_sh = f"archive_uri-https_apt_llvm_org_{code}_-{code}.list"
    llvm_sh_line = both(global_pin, write(llvm_sh, f"deb {uri} {suite} main\n# deb-src {uri} {suite} main\n"))

    def named(where: str, what: str) -> str:
        return rf"^::warning::.*{where} lists {re.escape(uri)} {suite} \(deb\) {what}"

    no_signed_by = dict(ok, updates=2, general=1)
    check("llvm.sh's line already listed (read before this script's list), apt 2.8.4: the pair read, the source added",
          run(script, both(llvm_sh_line, state_file("apt2"))),
          **dict(no_signed_by, says=[named(rf"{re.escape(llvm_sh)}:1", "with no signed-by"),
                                     rf"beside this script's entry, read after it \({re.escape(OWN_LIST)}\), the source "
                                     r"is verified by the pin"], never=[r"^::error::"]))
    check("llvm.sh's line already listed, apt 3.0: the file named in a warning, the source added",
          run(script, llvm_sh_line), **dict(no_signed_by, says=[named(rf"{re.escape(llvm_sh)}:1", "with no signed-by")]))
    check("an entry with no signed-by in a file read AFTER this script's list, apt 2.8.4: apt's refusal carried at once, "
          "the source removed again",
          run(script, both(global_pin, write("zzz-late.list", f"deb {uri} {suite} main\n"), state_file("apt2"))),
          ok=False, updates=2, general=1, list=False,
          says=[r"^::error::apt-cache policy cannot read the sources -- E: Conflicting values set for option Signed-By"],
          never=[r"did not answer", r"failed three times"])
    check("the same source in sources.list itself (read first), apt 2.8.4: named, its line given, the source added",
          run(script, both(global_pin, state_file("apt2"),
                           lambda etc, state: (etc / "sources.list").write_text(f"# the archive\ndeb {uri} {suite} main\n"))),
          **dict(no_signed_by, says=[named(r"/etc-apt/sources\.list:2", "with no signed-by")]))
    check("llvm.sh's line, its key NOT among the global keys: the key error at the fetch before the general update names "
          "the global keys, never apt_retry's attempts",
          run(script, write(llvm_sh, f"deb {uri} {suite} main\n")),
          ok=False, updates=1, general=0, slept=[], list=False, keyring=False,
          says=[rf"^::error::.*its signature does not verify with the host's entries of the source \(.*{re.escape(llvm_sh)}"
                r":1 with no signed-by: the global keys\), not asked again"],
          never=[r"failed three times", rf"{KEY_NAME} \("])

    # the host's own entry of the source, signed-by a keyring of the host's (the io runners' image ships
    # /etc/apt/sources.list.d/llvm-22.list = `deb [signed-by=/usr/share/keyrings/llvm.gpg] https://apt.llvm.org/noble/
    # llvm-toolchain-noble-22 main`): read, judged and fetched before the general update reads it (review 59 m1)
    def host_entry(ring: Optional[bytes], file: Optional[str] = "llvm-22.list", of: str = suite, kind: str = "deb",
                   name: str = "llvm.gpg") -> Callable[[Path, Path], None]:
        """the host's keyring (host-keyrings/<name>), and an entry signed-by it in sources.list.d/<file> (none: no
        entry)"""
        def setup(etc: Path, state: Path) -> None:
            keyrings = etc.parent / "host-keyrings"
            keyrings.mkdir(exist_ok=True)
            if ring is not None:
                (keyrings / name).write_bytes(ring)
            if file is not None:
                with (etc / "sources.list.d" / file).open("a") as f:
                    f.write(f"{kind} [signed-by={keyrings / name}] {uri} {of} main\n")
        return setup

    def host_says(what: str, file: str = r"llvm-22\.list:1", kind: str = "") -> str:
        return rf"^::{what}.*/{file} lists {re.escape(uri.rstrip('/'))}/ {suite} {kind}"

    reused = dict(ok, updates=1, general=1, list=False, keyring=False, outside=True)
    told_before = dict(ok=False, updates=0, general=0, slept=[], list=False, keyring=False)
    check("the io runners' image: the source listed signed-by a keyring of the pinned key alone -> that entry reused, "
          "its index fetched before the general update, no entry and no keyring of this script's",
          run(script, host_entry(pinned_ring)),
          **dict(reused, says=[host_says("notice") + rf"signed-by .*llvm\.gpg, which holds the pinned key alone "
                                                     rf"\({PUBLISHED}\): that entry is the source -- reused"],
                 never=[r"^::warning::", r"^::error::"]))
    check("the same, the suite then refused (404): told at once by the fetch before the general update -- never "
          "apt_retry's three attempts -- the host's entry left as it was",
          run(script, both(host_entry(pinned_ring), state_file("index-refused"))),
          **dict(refused, keyring=False, outside=True,
                 says=[r"^::error::.*refused it.*does not have a Release file",
                       r"^::error::the host's entries of .* left as they were: this script wrote nothing"],
                 never=[r"failed three times", r"^::warning::apt-get update failed"]))
    check("the same, the suite's lists of an earlier fetch there, then the suite refused (404): 'no longer has a Release "
          "file' told at once by the fetch before the general update",
          run(script, both(host_entry(pinned_ring), state_file("release"), state_file("index-refused"))),
          **dict(refused, keyring=False, outside=True,
                 says=[r"^::error::.*refused it, not asked again -- E: The repository '.*' no longer has a Release file\."],
                 never=[r"attempt [12]/3", r"failed three times"]))
    check("the same, a publish under way once: asked again through the host's entry, then the general update reads it",
          run(script, both(host_entry(pinned_ring), state_file("index-race", "1"))),
          **dict(reused, updates=2, slept=[10], says=[r"^::warning::.*through the host's entries: .* -- E: Failed to fetch "
                                                      r".*Mirror sync in progress\? .*\(attempt 1/3\)"]))
    check("the same, the host's keyring not verifying (NO_PUBKEY): the key error names the HOST's keyring, never the "
          "vendored file",
          run(script, both(host_entry(pinned_ring), state_file("key-missing"))),
          **dict(refused, keyring=False, outside=True,
                 says=[r"^::error::.*its signature does not verify with the host's entries of the source \(.*llvm-22\.list:1 "
                       r"signed-by .*host-keyrings/llvm\.gpg\), not asked again -- W: GPG error: .*NO_PUBKEY"],
                 never=[rf"{KEY_NAME} \(", r"failed three times"]))
    check("the source listed signed-by a keyring of another key: refused before any network, the fingerprints named",
          run(script, host_entry(other_ring)),
          **dict(told_before, says=[host_says("error") + rf"\(deb\) signed-by .*llvm\.gpg, in which gpg reads {other} -- "
                                                         rf"the pin is {PUBLISHED}, alone and valid: another key for the "
                                                         r"source, refused"]))
    check("the source listed signed-by a keyring of the pinned key AND another: refused before any network, both named",
          run(script, host_entry(two_rings)),
          **dict(told_before, says=[host_says("error") + rf"\(deb\) .*in which gpg reads {PUBLISHED} {other} -- the pin is"]))
    check("the source listed signed-by a keyring that is not there: refused before any network, 'no key'",
          run(script, host_entry(None, file="gone.list")),
          **dict(told_before, says=[host_says("error", r"gone\.list:1") + r"\(deb\) .*in which gpg reads no key -- the pin is"]))
    check("two entries of the source signed-by two keyrings of the pin (two paths): apt's refusal of the pair told at "
          "once by the fetch before the general update",
          run(script, both(host_entry(pinned_ring), host_entry(pinned_ring, file="llvm-zz.list", name="llvm-copy.gpg"))),
          ok=False, updates=1, general=0, list=False, keyring=False,
          says=[r"^::error::.*apt refuses the entries of the source together .* -- E: Conflicting values set for option "
                r"Signed-By"], never=[r"failed three times"])
    check("another suite of apt.llvm.org (-21) listed signed-by another keyring: named, not refused, the source added",
          run(script, host_entry(other_ring, file="llvm-21.list", of=f"llvm-toolchain-{code}-21")),
          **dict(ok, says=[r"^::notice::.*llvm-21\.list names apt\.llvm\.org too"], never=[r"^::warning::",
                                                                                         r"^::error::"]))

    # a stale pin in a host's keyring (d6): the case's own key pinned (a copy of the installer, its pin and its key
    # replaced), the host's keyring that key, valid, expired or revoked
    check("POSITIVE CONTROL of the cases' own pin: the host's keyring of that key, valid -> reused",
          run(script, host_entry(dearmor(mine_key)), key=mine_key, pin=mine),
          **dict(reused, says=[host_says("notice") + r"signed-by .*, which holds the pinned key alone"]))
    check("the host's keyring of the pinned key, EXPIRED: refused before any network, '(expired)' named",
          run(script, host_entry(dearmor(expired_key)), key=expired_key, pin=expired),
          **dict(told_before, says=[host_says("error") + rf"\(deb\) .*in which gpg reads {expired} \(expired\) -- the pin is"]))
    check("the host's keyring of the pinned key, REVOKED: refused before any network, '(revoked)' named",
          run(script, host_entry(dearmor(revoked_key)), key=revoked_key, pin=revoked),
          **dict(told_before, says=[host_says("error") + rf"\(deb\) .*in which gpg reads {revoked} \(revoked\) -- the pin is"]))

    # a host without gpg until its base packages bring gnupg: the keyrings read then, the index fetched before
    check("no gpg yet, the host's keyring of another key: the fetch before the general update tells the key error, "
          "naming the host's keyring -- never apt_retry's attempts",
          run(script, host_entry(other_ring), no_gpg=True),
          ok=False, updates=1, general=0, slept=[], list=False, keyring=False,
          says=[r"^::notice::gpg is not installed yet", r"^::error::.*its signature does not verify with the host's "
                r"entries of the source \(.*llvm-22\.list:1 signed-by .*llvm\.gpg\)"],
          never=[r"failed three times"])
    check("no gpg yet, the host's keyring of the pin AND another: fetched (the pin verifies), then refused once gpg came",
          run(script, host_entry(two_rings), no_gpg=True),
          ok=False, updates=1, general=1, slept=[], list=False, keyring=False,
          says=[r"^::notice::gpg is not installed yet", host_says("error") + rf"\(deb\) .*in which gpg reads {PUBLISHED} {other}"])
    check("no gpg yet, the host's keyring of the pinned key alone: fetched, then reused once gpg came",
          run(script, host_entry(pinned_ring), no_gpg=True),
          **dict(reused, says=[r"^::notice::gpg is not installed yet", host_says("notice") + r"signed-by .*reused"]))

    # deb822 files
    check("the same source already in a deb822 file without Signed-By: the file named in a warning",
          run(script, both(global_pin, write("llvm.sources", f"Types: deb\nURIs: {uri}\nSuites: {suite}\nComponents: main\n"))),
          **dict(no_signed_by, says=[named(r"llvm\.sources:1", "with no signed-by")]))
    check("a deb822 file of two stanzas, field names in another case: the stanza of the source named, at its line",
          run(script, both(global_pin, write("two.sources", f"Types: deb\nURIs: https://example.invalid/apt/\n"
                                                            f"Suites: {suite}\nSigned-By: /usr/share/keyrings/x.gpg\n\n"
                                                            f"# llvm.sh\ntypes: deb\nuris: {uri}\nsuites: {suite}\n"
                                                            f"components: main\n"))),
          **dict(no_signed_by, says=[named(r"two\.sources:7", "with no signed-by")], never=[r"two\.sources:1 "]))
    check("a deb822 stanza of the source with Enabled: no: named as naming the host, no warning",
          run(script, write("off.sources", f"Types: deb\nURIs: {uri}\nSuites: {suite}\nComponents: main\n"
                                           f"Enabled: no\n")),
          **dict(ok, says=[r"^::notice::.*off\.sources names apt\.llvm\.org too"], never=[r"^::warning::"]))
    inline_pin = "".join(f" {line}\n" if line else " .\n" for line in key_file.read_text().splitlines())
    check("a deb822 stanza whose Signed-By holds the pinned key itself: reused, the copy's key a file apt's verifier "
          "(_apt) reads -- review 59 m3",
          run(script, write("inline.sources", f"Types: deb\nURIs: {uri}\nSuites: {suite}\nComponents: main\n"
                                              f"Signed-By:\n{inline_pin}")),
          **dict(reused, says=[host_says("notice", r"inline\.sources:1") + r"signed-by a key written in its Signed-By "
                                                                            r"field, which holds the pinned key alone"]))
    check("a deb822 stanza whose Signed-By holds no key gpg reads: refused before any network",
          run(script, write("broken.sources", f"Types: deb\nURIs: {uri}\nSuites: {suite}\nComponents: main\n"
                                              f"Signed-By:\n -----BEGIN PGP PUBLIC KEY BLOCK-----\n .\n x\n")),
          **dict(told_before, says=[host_says("error", r"broken\.sources:1") + r"\(deb\) signed-by a key written in its "
                                                                             r"Signed-By field, in which gpg reads no key"]))
    check("a deb822 stanza of the source, Types: deb deb-src, signed-by the pinned key's keyring: reused, both entries "
          "copied",
          run(script, both(host_entry(pinned_ring, file=None),
                           lambda etc, state: (etc / "sources.list.d" / "llvm.sources").write_text(
                               f"Types: deb deb-src\nURIs: {uri}\nSuites: {suite}\nComponents: main\n"
                               f"Signed-By: {etc.parent / 'host-keyrings' / 'llvm.gpg'}\n"))),
          **dict(reused, says=[host_says("notice", r"llvm\.sources:1") + r"signed-by .*reused"]))

    # the host's sources read as apt reads them, and what apt reads that this script does not judge (review 60 d3, d4;
    # measured on apt 2.8.4, qb run 47636627390)
    def ring_of(etc: Path, name: str = "llvm.gpg") -> str:
        return str(etc.parent / "host-keyrings" / name)

    def line_with(options: str, ring: bytes = pinned_ring) -> Callable[[Path, Path], None]:
        """an entry of the source in sources.list.d/llvm-22.list whose options are `options` -- {ring}: the host's
        keyring, `ring`"""
        def setup(etc: Path, state: Path) -> None:
            host_entry(ring, file=None)(etc, state)
            (etc / "sources.list.d" / "llvm-22.list").write_text(
                f"deb [{options.replace('{ring}', ring_of(etc))}] {uri} {suite} main\n")
        return setup

    def stanza(fields: str, ring: bytes = pinned_ring, file: str = "llvm.sources") -> Callable[[Path, Path], None]:
        """a deb822 stanza of the source in sources.list.d/<file>, `fields` after its Components -- {ring}: the host's
        keyring, `ring`"""
        def setup(etc: Path, state: Path) -> None:
            host_entry(ring, file=None)(etc, state)
            (etc / "sources.list.d" / file).write_text(f"Types: deb\nURIs: {uri}\nSuites: {suite}\nComponents: main\n"
                                                      + fields.replace("{ring}", ring_of(etc)))
        return setup

    trusts = r"trusted=yes: the host trusts the source unverified -- refused, nothing written"
    check("an entry [trusted=yes signed-by=<a keyring of the pin>] (one-line): refused by name before any network -- apt "
          "would verify nothing for the source",
          run(script, line_with("trusted=yes signed-by={ring}")),
          **dict(told_before, says=[host_says("error") + rf"\(deb\) {trusts}"], never=[r"reused"]))
    check("a deb822 stanza Trusted: yes, Signed-By a keyring of the pin: refused by name before any network",
          run(script, stanza("Signed-By: {ring}\nTrusted: yes\n")),
          **dict(told_before, says=[host_says("error", r"llvm\.sources:1") + rf"\(deb\) {trusts}"]))
    check("an entry [trusted=yes] with no signed-by, the pin among the global keys: refused by name, never named as "
          "verified by the global keys",
          run(script, both(global_pin, write("llvm-22.list", f"deb [trusted=yes] {uri} {suite} main\n"))),
          **dict(told_before, says=[host_says("error") + rf"\(deb\) {trusts}"], never=[r"^::warning::"]))
    check("an entry [trusted=maybe signed-by=<a keyring of the pin>] (a value StringToBool reads as neither): refused by "
          "name -- how apt takes it is not this script's to guess",
          run(script, line_with("trusted=maybe signed-by={ring}")),
          **dict(told_before, says=[host_says("error") + r"\(deb\) trusted=maybe, a value apt's StringToBool does not read "
                                                         r"as false: the host may trust the source unverified -- refused"]))
    check("POSITIVE CONTROL: an entry [trusted=no signed-by=<a keyring of the pin>] (no less verified): reused",
          run(script, line_with("trusted=no signed-by={ring}")),
          **dict(reused, says=[host_says("notice") + r"signed-by .*llvm\.gpg, which holds the pinned key alone"]))
    one_path = r"this script reads one keyring path or an inline key -- refused, nothing written"
    check("an entry signed-by=<the pin's fingerprint> (apt reads it; this script does not): refused by name, never as "
          "'no key'",
          run(script, line_with(f"signed-by={PUBLISHED}")),
          **dict(told_before, says=[host_says("error") + rf"\(deb\) signed-by {PUBLISHED}: {one_path}"],
                 never=[r"gpg reads no key"]))
    check("an entry signed-by=<a list of two keyrings>: refused by name",
          run(script, line_with("signed-by={ring},{ring}")),
          **dict(told_before, says=[host_says("error") + rf"\(deb\) signed-by /.*llvm\.gpg,/.*llvm\.gpg: {one_path}"]))
    check("a deb822 stanza Signed-By: <the pin's fingerprint>: refused by name",
          run(script, stanza(f"Signed-By: {PUBLISHED}\n")),
          **dict(told_before, says=[host_says("error", r"llvm\.sources:1") + rf"\(deb\) signed-by {PUBLISHED}: {one_path}"]))
    check("a deb822 stanza whose Signed-By path stands on a continuation line: read as the path it is, reused",
          run(script, stanza("Signed-By:\n {ring}\n")),
          **dict(reused, says=[host_says("notice", r"llvm\.sources:1") + r"signed-by .*llvm\.gpg, which holds the pinned "
                                                                          r"key alone"]))
    for value in ("false", "OFF", "0x0", "without"):
        check(f"a deb822 stanza of the source Enabled: {value} (apt's StringToBool: false), signed-by a keyring of another "
              f"key: not read, the source added",
              run(script, stanza(f"Signed-By: {{ring}}\nEnabled: {value}\n", ring=other_ring, file="off.sources")),
              **dict(ok, says=[r"^::notice::.*off\.sources names apt\.llvm\.org too"], never=[r"^::error::", r"^::warning::"]))
    check("POSITIVE CONTROL: the same stanza Enabled: junk (StringToBool's default, true): read, refused for its key",
          run(script, stanza("Signed-By: {ring}\nEnabled: junk\n", ring=other_ring, file="off.sources")),
          **dict(told_before, says=[host_says("error", r"off\.sources:1") + rf"\(deb\) .*in which gpg reads {other}"]))
    for name in ("llvm+22.list", "llvm 22.list"):
        check(f"an entry signed-by a keyring of another key in {name!r}, a name apt does not read: not read, said, the "
              f"source added",
              run(script, host_entry(other_ring, file=name)),
              **dict(ok, says=[rf"^::notice::.*/{re.escape(name)} names apt\.llvm\.org, and apt reads no file of that name"],
                     never=[r"^::error::", r"^::warning::"]))

    # this script's own list of an earlier run (review 60 d6): removed before the general update reads it
    def earlier_run(etc: Path, state: Path) -> None:
        (etc / "keyrings").mkdir(exist_ok=True)
        (etc / "keyrings" / "apt.llvm.org.gpg").write_bytes(pinned_ring)
        (etc / "sources.list.d" / OWN_LIST).write_text(f"deb [signed-by={etc / 'keyrings' / 'apt.llvm.org.gpg'}] {uri} {suite} main\n")

    removed = rf"^::notice::.*/{re.escape(OWN_LIST)}, this script's list of an earlier run, removed before apt-get update reads it"
    check("this script's list of an earlier run there, the suite answering: removed first, then written again",
          run(script, earlier_run), **dict(ok, says=[removed]))
    check("this script's list of an earlier run there, the suite then refused (404): removed before the general update, "
          "the refusal told by its class -- never apt_retry's three attempts",
          run(script, both(earlier_run, state_file("index-refused"))),
          **dict(refused, says=[removed, r"^::error::.*refused it, not asked again"],
                 never=[r"failed three times", r"^::warning::apt-get update failed"]))

    # deb-src: apt compares a source's keyrings across deb and deb-src (measured on apt 2.8.4)
    check("the suite listed deb-src only, signed-by a keyring of the pinned key: this script's deb entry signed-by THAT "
          "keyring (apt refuses two), the source added, no keyring of this script's",
          run(script, host_entry(pinned_ring, kind="deb-src")),
          **dict(ok, updates=2, general=1, keyring=False,
                 says=[host_says("notice", kind=r"deb-src only, signed-by .*llvm\.gpg")],
                 never=[r"names no clang", r"^::error::"]))
    check("the suite listed deb-src only with no signed-by: a warning, this script's own entry beside it, apt 2.8.4 "
          "reading the pair",
          run(script, both(global_pin, write("llvm-22.list", f"deb-src {uri} {suite} main\n"), state_file("apt2"))),
          **dict(no_signed_by, says=[rf"^::warning::.*llvm-22\.list:1 lists {re.escape(uri)} {suite} \(deb-src\) with no "
                                     r"signed-by"]))
    check("the suite listed deb-src only, its key written in its Signed-By field: refused by name, nothing written",
          run(script, write("src.sources", f"Types: deb-src\nURIs: {uri}\nSuites: {suite}\nComponents: main\n"
                                           f"Signed-By:\n{inline_pin}")),
          **dict(told_before, says=[r"^::error::the host lists .* deb-src only, its key written in its Signed-By field: "
                                    r".* refused"]))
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
