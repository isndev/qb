#!/usr/bin/env python3
"""Run the Linux dependency installer's apt.llvm.org step against a stubbed apt, sudo and network (Huly QB-1283).

ci-install-linux-dependencies.sh adds apt.llvm.org's repository itself. The archive key is read beside it
(llvm-snapshot.gpg.key, never fetched) and dearmored only when gpg reads exactly one primary key in it, of the
fingerprint apt.llvm.org publishes, valid. The source is written with signed-by in zz-apt.llvm.org.list, 0644 under
any umask, read after the host's lists; that list of an earlier run is set aside before the general update, whatever
the profile, dropped when the step writes the source anew, dropped, said, when it is an entry of the source and the step
reused a host's entry of that source (a second entry of the source beside it) -- whatever fails after --, put back on
every other path. A host that lists the source -- an entry of the suite whose URI apt keys as the script's: http:// and
https://, `:` and `:0` one source, a host in capitals, a port, `//<codename>/` another --
is read BEFORE the general update reads it: its entries parsed as apt reads them, byte by byte (the file names apt
reads, a one-line entry's words decoded -- a %00 kept, every octet below 0x21 one field of the script's lines --, a
stanza with a non-empty `Enabled:` false in any of StringToBool's words, a one-line file apt refuses whole holding no
entry: an error at once, before any network, when the line apt refuses it at names no host), the line naming the host
that apt refuses a one-line file at (the whole file), an entry of the suite in a spelling the script reads -- the path
apt requests, the URI, dists/ and the suite joined (a path split across the two too; a flat entry joined to the source's
own Release URL is the source -- one source to apt 2.8.4, measured -- and judged as it, never reused) -- trusted
unverified, weakening its verification (allow-insecure, allow-weak, allow-downgrade-to-insecure), or, of the source,
whose Signed-By is not one path or an inline key, refused by name, and so is an entry of any suite whose URI holds the
host's name before its path in a spelling the script does not read (the host in brackets, no `//`, a `/` in the user
part; a mirror whose path holds it is another repository); a trusted=no
on every entry carried by the script's own, beside an entry with none refused; the keyring each names judged with no
network (of the pinned key alone and valid: a deb entry reused, nothing of the script's written; any other key, none
gpg reads, a stale pin: refused, the fingerprints named; no signed-by: a warning; where gpg is not installed yet,
judged once the base packages bring it), then the suite's index fetched through a copy of them, its failures told by
their class -- never by the general update's three generic attempts. The source's index is fetched by apt; a refusal
of the host (the suite not published -- "does not have", or "no longer has", a Release file --, a 4xx but 408 and 429
on its InRelease, apt refusing the entries together) and a key error (gpgv's NO_PUBKEY / EXPKEYSIG / BADSIG, apt
3.0's "Missing key", their W:-only form when the lists of an earlier fetch are there) are told at once with apt's line,
the key's naming the keyring that did not verify; a suite served unsigned ("is not signed", "is no longer signed") and
every
other failure are asked again, three fetches at most, apt's line its status (a 5xx with or without a body, a publish
under way, "not valid yet", a 429, nothing answering, apt's lock, a time-out). Each package is installed only when its
candidate is the suite's of the source. The general update is asked three times at most, 15 s then 30 s apart, apt's
last line in each warning and in its error.
This runs the real script with the real gpg; apt-get and apt-cache (one Python stub, APT below), wget, sudo, lsb_release
and sleep are stubbed first on PATH (and awk, the system's but for a file named awk-fails.* and for a file holding an
octet past 0x7F read outside the C locale), and the apt directory is a temporary one (QB_CI_APT_ETC): nothing is
fetched, installed or written outside it, and its directories and files take a host's modes (0755, 0644) whatever the
umask. The stub reads the host's sources as apt 2.8.4 does, from apt's behaviour
measured on the hosted ubuntu-24.04 (QB-1283, qb runs 47636627390 and 47672926654) and apt 3.0.3
on this project's Debian, never from the installer's parser -- sources.list, then the files of
sources.list.d apt reads (ASCII letters, digits, `_`, `-`, `:` and `.`, no leading dot, `.list` or `.sources`) in one
name order; a one-line entry cut at its first `#` outside an option's brackets, its words read by ParseQuoteWord (%XX
decoded, `"` dropped, a %00 kept as a NUL, the word going on: measured), its options refused as apt refuses them
-- unparsable, too short, not assignment, no key, no value: its whole file --, and so are a type apt does not know, no
URI, no suite, a URI with no `:`, no component, and a component after a flat suite (a file apt refuses refuses the list
of sources; a restricted update, which reads its own list alone, copies none of its entries); a value with a NUL read by
StringToBool to the NUL; a deb822 stanza's values as written, the stanza disabled by a non-empty `Enabled:` apt's
StringToBool reads as false (no, false, off, 0, disable, without, any case; 00, +0, 0x0, 0b0; the empty value is false
to StringToBool, the empty `Enabled:` enabled); a Signed-By a path, a list of paths and fingerprints, or an inline key,
wherever its value stands; a source keyed as apt keys it (URItoFileName: the access method and any user dropped, the
port as atoi reads it -- http:// and https:// one source; a flat entry joined to the source's own Release URL one
source with it, measured on apt 2.8.4); Signed-By merged over a source's deb and deb-src entries as
apt 2.8.4 merges it (state apt2: an entry with no signed-by read after one with it refused) or apt 3.0 (kept); the
source's trusted option merged as apt does (two entries that differ refused, in either order; an empty deb822 `Trusted:`
a value, false), a source trusted unverified, or allow-insecure, taking an index that does not verify; a keyring
verifies only when apt's verifier, which runs as _apt, can read it (the file readable by others, every directory above
it searchable) and it holds the pin; apt-cache, run as the caller, refusing a sources file others cannot read; an entry
with no signed-by is verified by the global keys (trusted.gpg, trusted.gpg.d) -- and refuses nothing the script asks of
it but records a violation for a restricted update whose list is neither the host's entries of the source nor one entry
signed-by the script's keyring (or the keyring of the host's deb-src entry), names trusted=, or lacks
Dir::Etc::sourceparts=- or APT::Get::List-Cleanup=0.
Each case asserts the exit, the messages, the requests (the restricted updates of the source, and the general
updates that read it), the pauses asked, the files written, that the host's own files kept their bytes, that the
stub recorded no violation, and a failing one that no LLVM package was installed. The stubs print what apt printed
for each case: apt 2.8.4 on the hosted ubuntu-24.04 (QB-1283, qb runs 47602471103 and 47606186469: NO_PUBKEY,
EXPKEYSIG, the W:-only form of a key error once the lists are there, a 404 / 403 / 5xx / 408 / 429 with and without a
body, a size mismatch, "not valid yet", the Signed-By conflicts, its lists lock; qb run 47636627390: "no
longer has a Release file", an unsigned Release that "is not signed" or "is no longer signed", the Trusted conflict, a
source trusted unverified), apt 2.8.4 in an Ubuntu 24.04 container on a repository signed there, one byte of its
signed text then changed (gpgv's BADSIG behind "GPG error", with the lists of an earlier fetch and without) and apt 3.0
on this project's Debian (measured: sqv's "Missing key", the lock). apt's words follow the locale: the stubs answer in
French unless LC_ALL is C, as the script sets it where it reads them.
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
# first; `install-failing` fails every install of the suite's packages (a 503 apt names). A fetch of the source: apt's
# Signed-By and Trusted merge, then a counter file (timeout, lock, index-race,
# index-not-yet, index-failing, index-throttled, index-failing-body, index-unanswered, index-unsigned-n,
# index-unsigned-503-n) fails that many
# fetches, a flag file (index-refused, index-forbidden, index-unsigned, key-missing, key-expired, key-tampered,
# key-revoked, key-sqv, key-unbound; key-second-line: the second of the two lines of a key error, alone) every one --
# candidate-other-uri and candidate-other-uri-lldb hold the candidate under another source of apt.llvm.org -- and a keyring that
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


WEAKENING = ("allow-insecure", "allow-weak", "allow-downgrade-to-insecure")


class Entry:
    def __init__(self, kind, uri, suite, key, where, opts="", trusted=None, weak=()):
        self.kind, self.uri, self.suite, self.key, self.where, self.opts = kind, uri, suite, key, where, opts
        self.trusted = trusted  # the entry's trusted option as apt reads it: True, False, or None (not given)
        self.weak = set(weak)   # the options that take verification away, read as true


class Malformed(Exception):
    """A one-line entry apt cannot read -- an option it refuses: unparsable, too short, not assignment, no key, no
    value --: apt refuses the whole file, and the list of sources with it"""


WHITE = " \t\n\v\f\r"  # C's isspace


def quote_word(s, i):
    """apt's ParseQuoteWord (apt-pkg/contrib/strutl.cc), measured on apt 3.0.3 (QB-1283, what it does with a NUL
    included): from i, spaces skipped, one word to the next white space -- a `"` reaches the next `"`,
    a `[` the next `]` --, its %XX escapes decoded and its `"` dropped -- a %00 kept as a NUL in the word, which goes on
    (a std::string: `[tru%00sted=yes]` is an option apt does not know). (the word, the position after it and the white
    space that follows) or (None, i) when there is no word, or a `"` or a `[` is not closed"""
    n = len(s)
    while i < n and s[i] == " ":
        i += 1
    if i >= n:
        return None, i
    start = i
    while i < n and s[i] not in WHITE:
        if s[i] in "\"[":
            k = s.find('"' if s[i] == '"' else "]", i + 1)
            if k < 0:
                return None, i
            i = k
        i += 1
    raw, out, j = s[start:i], "", 0
    while j < len(raw):
        if raw[j] == "%" and j + 2 < len(raw) and all(c in "0123456789abcdefABCDEF" for c in raw[j + 1:j + 3]):
            out += chr(int(raw[j + 1:j + 3], 16))
            j += 3
            continue
        if raw[j] != '"':
            out += raw[j]
        j += 1
    while i < n and s[i] in WHITE:
        i += 1
    return out, i


def one_line(line, n, path):
    """A one-line entry as apt 3.0.3 reads it (sourcelist.cc, measured, QB-1283): the line cut at its
    first `#` outside an option's brackets; its type the first word as written -- anything but deb and deb-src (`d%65b`,
    `"deb"`, `foo`) a type apt does not know, the whole file refused --; then its words read by ParseQuoteWord
    (quote_word): `[` options `]`, each option refused as apt refuses it -- the whole file with it --, the URI (one with
    no `:` refused: FixupURI, "URI parse"), the suite, the component (none after a suite that ends with `/`, the flat
    form: "absolute Suite Component"; one after any other). (kind, options, URI, suite), or None for a line that holds
    no entry (blank, or a comment)"""
    at = 0
    while (k := line.find("#", at)) >= 0:
        if line[:k].count("[") > line[:k].count("]"):  # "a # in an option" (sourcelist.cc): kept
            at = k + 1
            continue
        line = line[:k]
        break
    m = re.match(r"[ \t\r]*(\S+)[ \t\r\n\v\f]*(.*)$", line, re.S)
    if not m:
        return None
    if not m.group(2).strip():  # a type alone (measured: `deb`)
        raise Malformed(f"E: Malformed line {n} in source list {path} (type)")
    if m.group(1) not in ("deb", "deb-src"):
        raise Malformed(f"E: Type '{m.group(1)}' is not known on line {n} in source list {path}")
    kind, rest, opts, i = m.group(1), m.group(2).rstrip(" \t\r"), {}, 0

    def bad(why):
        raise Malformed(f"E: Malformed entry {n} in list file {path} ([option] {why})")
    if rest.startswith("["):
        i = 1
        while i < len(rest) and rest[i] in WHITE:
            i += 1
        while i >= len(rest) or rest[i] != "]":
            word, j = quote_word(rest, i)
            if word is None:
                bad("unparsable")
            if len(word) < 3:
                bad("too short")
            if word.endswith("]"):  # "accept options even if the last has no space before the ]-end marker"
                j = rest.rfind("]", 0, j + 1)
                if j < 0:
                    bad("unparsable")
                word = word[:-1]
            i = j
            name, eq, value = word.partition("=")
            if not eq:
                bad("not assignment")
            if not name:
                bad("no key")
            if not value:
                bad("no value")
            opts[name] = value
        i += 1
        while i < len(rest) and rest[i] in WHITE:
            i += 1
    uri, i = quote_word(rest, i)
    suite, i = quote_word(rest, i) if uri is not None else (None, i)
    if uri is None or suite is None:
        raise Malformed(f"E: Malformed entry {n} in list file {path} ({'URI' if uri is None else 'Suite'})")
    if ":" not in uri:  # FixupURI
        raise Malformed(f"E: Malformed entry {n} in list file {path} (URI parse)")
    component, i = quote_word(rest, i)
    if suite.endswith("/") and component is not None:
        raise Malformed(f"E: Malformed entry {n} in list file {path} (absolute Suite Component)")
    if not suite.endswith("/") and component is None:
        raise Malformed(f"E: Malformed entry {n} in list file {path} (Component)")
    return kind, opts, uri, suite


def string_to_bool(text, default):
    """apt's StringToBool (apt-pkg/contrib/strutl.cc), measured on apt 2.8.4 through Enabled: (QB-1283, qb run
    47636627390; the empty value and 0b measured too): a value strtol reads whole (base 0, 0b.. binary under the
    hosted image's glibc) as 0 or 1 is that -- the EMPTY value too: strtol converts nothing and reads 0, false --; then
    no / false / without / off / disable and yes / true / with / on / enable in any case; anything else the default. A
    value that holds a NUL (a one-line %00, measured): strtol stops at the NUL and never converts it whole, and the
    words are compared as a C string, to the NUL"""
    if "\0" in text:
        t = text.split("\0", 1)[0].lower()
        return False if t in ("no", "false", "without", "off", "disable") else True if t in ("yes", "true", "with", "on", "enable") else default
    t = text.strip()
    if t == "":
        return False  # strtol converts nothing: its end is the text's end, and it read 0
    m = re.fullmatch(r"([+-]?)(0[xX][0-9a-fA-F]+|0[bB][01]+|0[0-7]*|[1-9][0-9]*)", t)
    if m:
        digits = m.group(2)
        v = (int(digits, 16) if digits[:2] in ("0x", "0X") else int(digits[2:], 2) if digits[:2] in ("0b", "0B")
             else int(digits, 8) if digits.startswith("0") else int(digits))
        v = -v if m.group(1) == "-" else v
        if v in (0, 1):
            return bool(v)
    if t.lower() in ("no", "false", "without", "off", "disable"):
        return False
    if t.lower() in ("yes", "true", "with", "on", "enable"):
        return True
    return default


def read_entries(path):
    """Every enabled entry of a sources file: one-line (one_line: its words as apt reads them, %XX decoded and `"`
    dropped), or deb822 (*.sources) stanza by stanza, its values as written (apt decodes none of them: measured on apt
    3.0.3), a stanza disabled by a non-empty `Enabled:` StringToBool reads as false (sourcelist.cc tests
    `Enabled.empty() == false` first); its key the signed-by value -- a path, a list or fingerprints as written, the
    inline key's text, or "" for none --, its trusted option as StringToBool reads it (default false), the options that
    take verification away read as true. A one-line entry whose options apt refuses raises Malformed: apt refuses the
    file"""
    out, text = [], path.read_text() if path.is_file() else ""
    if path.suffix != ".sources":
        for n, line in enumerate(text.splitlines(), 1):
            read = one_line(line, n, path)
            if read:
                kind, opts, uri, suite = read
                trusted = None if "trusted" not in opts else string_to_bool(opts["trusted"], False)
                weak = [w for w in WEAKENING if w in opts and string_to_bool(opts[w], False)]
                out.append(Entry(kind, uri, suite, opts.get("signed-by", ""), f"{path}:{n}",
                                 " ".join(f"{k}={v}" for k, v in opts.items()), trusted, weak))
        return out
    fields, at, field = {}, 0, ""
    for n, line in enumerate(text.splitlines() + [""], 1):
        if not line.strip():
            enabled = (fields.get("enabled") or [""])[0]
            if fields and (enabled == "" or string_to_bool(enabled, True)):
                key = "\n".join(fields.get("signed-by", [])).strip()
                trusted = None if "trusted" not in fields else string_to_bool((fields["trusted"] or [""])[0], False)
                weak = [w for w in WEAKENING if w in fields and string_to_bool((fields[w] or [""])[0], False)]
                for kind in fields.get("types", [""])[0].split():
                    for uri in fields.get("uris", [""])[0].split():
                        for suite in fields.get("suites", [""])[0].split():
                            out.append(Entry(kind, uri, suite, key, f"{path}:{at}", "", trusted, weak))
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


def atoi(text):
    """C's atoi, as apt's URI::CopyFrom reads a port: its leading white space skipped (C's isspace), then a sign and
    the decimal digits that begin the text, 0 for none -- an unsigned int then (URI::Port): `:%20443` of a one-line
    word is the port 443"""
    m = re.match(r"[ \t\n\v\f\r]*([-+]?)([0-9]+)", text)
    return (int(m.group(2)) * (-1 if m.group(1) == "-" else 1)) % 2 ** 32 if m else 0


def apt_key(uri):
    """The key apt compares two entries of a source by (URItoFileName, debmetaindex.cc; measured on apt 2.8.4 and on
    apt 3.0.3): the URI with its access method and any user (to its last `@`) dropped, the
    host as written, the port as atoi reads it -- `:`, `:0`, `:abc` no port, `:0443` the port 443 --, the path as
    written, a slash added when it does not end with one -- http:// and https:// are one source, a host in capitals,
    an explicit port, `//<codename>/` or `/<codename>/./` another"""
    rest = uri.split("://", 1)[1] if "://" in uri else uri
    auth, slash, path = rest.partition("/")
    host = auth.rsplit("@", 1)[-1]
    if ":" in host:
        host, _, port = host.rpartition(":")
        if atoi(port):
            host += f":{atoi(port)}"
    path = "/" + path
    return host + (path if path.endswith("/") else path + "/")


def printed(uri):
    """The URI of a source as apt-cache policy prints it (apt 3.0.3, measured): the access method, the host,
    the port as atoi reads it when it is not 0, the path, no user, no trailing slash"""
    return uri.split("://", 1)[0] + "://" + apt_key(uri).rstrip("/")


def joined(uri, suite):
    """The Release URL apt joins for an entry, keyed as apt keys a URI: the URI, a slash added when none ends it, then
    nothing for the suite `/`, the suite for one that ends with `/` (the flat form), `dists/`, the suite and `/` for any
    other"""
    base = uri if uri.endswith("/") else uri + "/"
    return apt_key(base + ("" if suite == "/" else suite if suite.endswith("/") else f"dists/{suite}/"))


def flat(e):
    return e.suite.endswith("/")


def of_source(entries):
    """The entries apt keys as the source: its URI and its suite -- and a flat entry whose joined Release URL is the
    source's own, ONE source with it to apt (measured on apt 2.8.4 by a QB-1283 probe, qb run 48348612925: two
    keyrings refused together, "Conflicting values set for option Signed-By"), which lists no `<suite>/main` index"""
    return [e for e in entries if (apt_key(e.uri) == apt_key(URI) and e.suite == SUITE)
            or (flat(e) and joined(e.uri, e.suite) == joined(URI, SUITE))]


def host_entries(but=None, apt_reads_none_of_a_malformed_file=False):
    """The host's entries of the source. A file apt refuses whole (Malformed) refuses the list of sources -- raised --,
    or, asked so, gives no entry: apt reads none of its entries (what a restricted update copies is judged by)"""
    out = []
    for f in host_files(but):
        try:
            out += read_entries(f)
        except Malformed:
            if not apt_reads_none_of_a_malformed_file:
                raise
    return of_source(out)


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
    except (OSError, ValueError):  # ValueError: a path that holds a NUL (a one-line %00) -- no file this stub opens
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
    unsigned_503 = take("index-unsigned-503-n")
    unsigned_now = flag("index-unsigned") or take("index-unsigned-n") or unsigned_503
    insecure = any("allow-insecure" in e.weak for e in entries)
    downgrade = any("allow-downgrade-to-insecure" in e.weak for e in entries)
    if unsigned_now:  # a Release with no InRelease and no Release.gpg (apt 2.8.4, qb run 47636627390)
        print(f"Ign:1 {u} {SUITE} InRelease"); print(f"Get:2 {u} {SUITE} Release [287 B]")
        if unsigned_503:  # its Release.gpg answered 503 with a body: apt 3.0.3 names that fetch, then says the same
            print(f"Err:3 {u} {SUITE} Release.gpg"); print(f"  503  Service Unavailable {IP}")
        else:
            print(f"Ign:3 {u} {SUITE} Release.gpg")
        if kept and not (downgrade and (trusted or insecure)):  # before apt looks at trusted= (measured)
            say(f"E: The repository '{u} {SUITE} Release' is no longer signed.", f"E: Le depot << {u} {SUITE} Release >> n'est plus signe.")
            sys.exit(100)
        if not (trusted or insecure):
            say(f"E: The repository '{u} {SUITE} Release' is not signed.", f"E: Le depot << {u} {SUITE} Release >> n'est pas signe.")
            sys.exit(100)
        say(f"W: The repository '{u} {SUITE} Release' is not signed.", f"W: Le depot << {u} {SUITE} Release >> n'est pas signe.")
    elif trusted and not kept and (flag("key-missing") or not verifies(key)):
        # the source trusted unverified: apt warns and takes the index (apt 2.8.4, qb run 47636627390, [trusted=yes]
        # with no key: `W: GPG error ... NO_PUBKEY`, exit 0, the candidate the suite's)
        print(f"Get:1 {u} {SUITE} InRelease [5560 B]"); print(f"Ign:1 {u} {SUITE} InRelease")
        say(f"W: GPG error: {u} {SUITE} InRelease: The following signatures couldn't be verified because the public key is not "
            "available: NO_PUBKEY 15CF4D18AF4F7421", f"W: Erreur de GPG : {u} {SUITE} InRelease : NO_PUBKEY 15CF4D18AF4F7421")
    elif (any(map(flag, ("key-missing", "key-expired", "key-tampered", "key-revoked", "key-sqv", "key-unbound")))
          or not verifies(key)):
        # with the lists of an earlier fetch there, trusted=yes or not: the W: lines and the old index (measured)
        print(f"Get:1 {u} {SUITE} InRelease [5560 B]"); print(f"Err:1 {u} {SUITE} InRelease")
        if flag("key-expired"):
            why = "The following signatures were invalid: EXPKEYSIG 15CF4D18AF4F7421 Sylvestre Ledru - Debian LLVM packages"
        elif flag("key-tampered"):  # the signed text is not the one the key signed: gpgv's BADSIG, the key's id and name
            why = "The following signatures were invalid: BADSIG 15CF4D18AF4F7421 Sylvestre Ledru - Debian LLVM packages"
        elif flag("key-revoked"):  # gpgv's status for a revoked key: apt words it as it words the two above
            why = "The following signatures were invalid: REVKEYSIG 15CF4D18AF4F7421 Sylvestre Ledru - Debian LLVM packages"
        elif flag("key-sqv"):
            why = (f"Sub-process /usr/bin/sqv returned an error code (1), error message is: Missing key {PIN}, which is "
                   "needed to verify signature.")
        elif flag("key-unbound"):  # sqv holds the key and refuses it, a hash its policy no longer takes for one
            why = (f"Sub-process /usr/bin/sqv returned an error code (1), error message is: Signing key on {PIN} is not "
                   "bound")
        else:
            why = "The following signatures couldn't be verified because the public key is not available: NO_PUBKEY 15CF4D18AF4F7421"
        print(f"  {why}")
        gpg_error = ("OpenPGP signature verification failed" if flag("key-sqv") or flag("key-unbound") else "GPG error")
        if kept:  # apt 2.8.4, measured: W: lines alone and exit 0, the previous index kept
            if not flag("key-second-line"):  # with it, the second line alone: only its status word tells a key error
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
    indexed = [e for e in entries if e.kind == "deb" and not flat(e)]  # a flat entry lists no <suite>/main index
    if indexed:
        print(f"Get:2 {u} {SUITE}/main amd64 Packages [13.6 kB]")
        (S / "index").write_text(f"{printed(indexed[0].uri)}/ {SUITE}\n")  # the source's URI: its first entry's, as apt prints it
    if any(e.kind == "deb-src" for e in entries):
        print(f"Get:3 {u} {SUITE}/main Sources [2217 B]")
    sys.exit(0)


def same_key(copied, host):
    if host.startswith("-----BEGIN"):
        p = Path(copied)
        return p.is_file() and p.read_text().strip() == host.strip()
    return copied == host


def check_restricted(args, path):
    """A restricted update: its list is the host's entries of the source copied -- their order, kinds and
    keyrings, an inline key a file of its text -- or one deb entry signed-by the script's keyring, or by the keyring of
    the host's deb-src entry; never trusted=; Dir::Etc::sourceparts=- and APT::Get::List-Cleanup=0 given"""
    bad = [f"{o} not given" for o in ("Dir::Etc::sourceparts=-", "APT::Get::List-Cleanup=0") if o not in args]
    text = path.read_text() if path.is_file() else ""
    # the restricted update reads its own list alone (Dir::Etc::sourceparts=-): a host's file apt refuses whole does not
    # refuse it, and holds no entry apt reads -- none the list may copy
    try:
        got = of_source(read_entries(path))
    except Malformed as e:
        note("violations", f"{path}: a restricted update of a list apt refuses: {e}")
        return
    every = host_entries(but=path, apt_reads_none_of_a_malformed_file=True)
    host = [h for h in every if not flat(h)]  # a flat entry of the source is never copied
    # trusted=no only in the script's own entry, and only where every host entry of the source says it
    own_no = len(got) == 1 and got[0].trusted is False and bool(every) and all(h.trusted is False for h in every)
    if "trusted=" in text and not (own_no and re.findall(r"trusted=\S*", text) == ["trusted=no"]):
        bad.append("trusted= in the list")
    if any(w in text for w in WEAKENING):
        bad.append("an option that takes verification away in the list")
    copy = len(got) == len(host) > 0 and all(a.kind == b.kind and same_key(a.key, b.key) for a, b in zip(got, host))
    one = len(got) == 1 and got[0].kind == "deb" and got[0].key != "" and (
        got[0].key == OWN_KEYRING or any((h.kind == "deb-src" or flat(h)) and h.key == got[0].key for h in every))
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
        try:
            entries = host_entries()
        except Malformed as e:
            print(str(e), file=sys.stderr)
            unreadable()
            sys.exit(100)
        if not entries:
            sys.exit(0)
        note("general", f"{URI} {SUITE}")
    else:
        check_restricted(args, Path(lst))
        entries = of_source(read_entries(Path(lst)))
        note("updates", f"{URI} {SUITE}")
    fetch(entries)


def policy():
    # apt-cache runs as the caller (the runner's user): a sources file it cannot read -- written 0600 under a umask of
    # 077 -- refuses the list of sources
    for p in host_files():
        if not p.stat().st_mode & 0o004:
            say(f"E: Opening {p} - ifstream::ifstream (13: Permission denied)", f"E: Ouverture de {p} - ifstream::ifstream (13: Permission non accordee)")
            unreadable()
            sys.exit(100)
    try:
        entries = host_entries()
    except Malformed as e:
        print(str(e), file=sys.stderr)
        unreadable()
        sys.exit(100)
    key, trusted, conflict = merge(entries)
    if conflict:
        print(conflict, file=sys.stderr)
        unreadable()
        sys.exit(100)
    if not (S / "index").exists() or flag("index-without-clang") or not any(e.kind == "deb" for e in entries):
        sys.exit(0)
    uri, suite = (S / "index").read_text().split()
    # the candidate held by another source of the suite alone -- the host in capitals --: every package's,
    # or lldb's alone (the index of the source names clang)
    if flag("candidate-other-uri") or (flag("candidate-other-uri-lldb") and sys.argv[2] == f"lldb-{os.environ['STUB_VERSION']}"):
        uri = uri.replace("apt.llvm.org", "APT.LLVM.ORG", 1)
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
        if flag("install-failing") and f"clang-{os.environ['STUB_VERSION']}" in args:  # the suite's packages fail
            say(f"E: Failed to fetch {URI}/pool/main/l/llvm-toolchain-{os.environ['STUB_VERSION']}/clang.deb  503  Service Unavailable {IP}",
                f"E: Impossible de recuperer {URI}/pool/main/l/llvm-toolchain-{os.environ['STUB_VERSION']}/clang.deb  503  Service Unavailable {IP}")
            sys.exit(100)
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
    # the system's awk, but for a host file named awk-fails.list or awk-fails.sources -- one the reader fails on (exit 2)
    # -- and for a file that holds an octet past 0x7F read outside the C locale: refused as a locale-aware awk refuses
    # it (macOS's awk under a UTF-8 LC_CTYPE, "towc: multibyte conversion failure", exit 2: measured, QB-1283),
    # whatever awk this host has -- a byte-wise one (mawk) would read it either way
    "awk": ('#!/usr/bin/env bash\nfor a; do case "$a" in */awk-fails.list | */awk-fails.sources) '
            'echo "awk: (stub) cannot read $a" >&2; exit 2 ;; esac\n'
            '  if [ "${LC_ALL:-}" != C ] && [ -f "$a" ] && [ -n "$(LC_ALL=C tr -d \'\\000-\\177\' < "$a" | head -c 1)" ]; then\n'
            '    echo "awk: (stub) $a holds an octet past 0x7F, read outside the C locale (LC_ALL=${LC_ALL:-unset})" >&2; exit 2\n'
            '  fi\ndone\nexec "$STUB_AWK" "$@"\n'),
}
GPG = shutil.which("gpg") or "gpg"
AWK = shutil.which("awk") or "/usr/bin/awk"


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
        self.list_mode = (lst.stat().st_mode & 0o777) if lst.exists() else None
        ring = etc / "keyrings" / "apt.llvm.org.gpg"
        self.keyring = primary_keys(ring) if ring.exists() else None
        self.keyring_mode = (ring.stat().st_mode & 0o777) if ring.exists() else None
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
        key: Optional[bytes] = None, pin: str = PUBLISHED, no_gpg: bool = False, umask: Optional[int] = None) -> Run:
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
        # keyring would be a NO_PUBKEY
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
                   STUB_SYSBIN=str(tmp / "sysbin"), STUB_AWK=AWK, STUB_URI=f"https://apt.llvm.org/{code}",
                   STUB_SUITE=f"llvm-toolchain-{code}-{VERSION}")
        # apt's words are read in the C locale the script asks for, and in no other: the stubs answer in French
        # unless LC_ALL is C, so a call that does not ask for it reads words the script does not match
        for name in ("GITHUB_ACTIONS", "LC_ALL"):
            env.pop(name, None)
        # umask: the script's own files take the modes it gives them whatever the caller's; its output read
        # whatever bytes a host's file put in it -- an octet that is no UTF-8 shown escaped, never a crash of this test
        result = subprocess.run(["bash", str(installer), *args], env=env, text=True, errors="backslashreplace",
                                capture_output=True, timeout=120,
                                preexec_fn=(lambda: os.umask(umask)) if umask is not None else None)
        return Run(result.returncode, result.stdout + result.stderr, tmp, before)


# every failed check names its case: a case of two checks (its run, its list) may be named twice -- the summary counts
# the distinct names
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
    lacks = [what for what, there in (("/etc/os-release", Path("/etc/os-release").is_file()), ("gpg", shutil.which("gpg")),
                                      ("bash", shutil.which("bash"))) if not there]
    if lacks:  # the installer is for Debian and Ubuntu; so is this
        print(f"::error::{Path(__file__).name}: cannot run: no {', no '.join(lacks)} here -- the installer runs on Debian "
              "and Ubuntu, and its test with it", file=sys.stderr)
        return 2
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
        (etc / "sources.list.d" / "one.list").chmod(0o644)  # read by apt-cache as others read it, whatever the umask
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
    check("a signed text that is not the one the key signed (gpgv's BADSIG): the vendored file and the pin named, asked "
          "once",
          run(script, state_file("key-tampered")),
          **dict(refused, says=[key_error.format("W: GPG error: .*The following signatures were invalid: BADSIG")],
                 never=[r"refused it"]))
    check("a key its owner revoked (gpgv's REVKEYSIG, a status the installer does not name): told by 'GPG error'",
          run(script, state_file("key-revoked")),
          **dict(refused, says=[key_error.format("W: GPG error: .*REVKEYSIG")], never=[r"refused it"]))
    check("a key sqv holds and refuses (none of the status words): told by 'signature verification'",
          run(script, state_file("key-unbound")),
          **dict(refused, says=[key_error.format("W: OpenPGP signature verification failed: .*is not bound")],
                 never=[r"refused it"]))
    # apt says a key error twice once the lists of an earlier fetch are there. Each status word is read for itself: the
    # second line, "Failed to fetch", names nothing else.
    for state, word in (("key-missing", "NO_PUBKEY"), ("key-expired", "EXPKEYSIG"), ("key-tampered", "BADSIG"),
                        ("key-sqv", "Missing key")):
        check(f"a key error told by its second line alone: {word} is read",
              run(script, both(state_file("release"), state_file("index", f"{uri} {suite}\n"), state_file(state),
                               state_file("key-second-line"))),
              **dict(refused, says=[key_error.format(f"W: Failed to fetch {index_url}InRelease  .*{word}")]))
    check("a key apt does not hold (apt 3.0's sqv, 'Missing key'): told at once by its W: line",
          run(script, state_file("key-sqv")),
          **dict(refused, says=[key_error.format(r"W: OpenPGP signature verification failed: .*Missing key")]))
    check("the suite's lists of an earlier fetch there, the key then failing: apt 2.8.4's W: lines alone and exit 0 -- "
          "still a key error, never the old index",
          run(script, both(state_file("release"), state_file("index", f"{uri} {suite}\n"), state_file("key-missing"))),
          **dict(refused, says=[key_error.format("W: An error occurred during the signature verification.*NO_PUBKEY")]))
    check("the suite's lists of an earlier fetch there, the signed text then not the one the key signed: apt 2.8.4's W: "
          "lines alone and exit 0 -- a key error, never the old index",
          run(script, both(state_file("release"), state_file("index", f"{uri} {suite}\n"), state_file("key-tampered"))),
          **dict(refused, says=[key_error.format("W: An error occurred during the signature verification.*GPG error: .*BADSIG")]))
    check("the suite's lists of an earlier fetch there, the key then failing under sqv (apt 3.0's W:-only form): a key "
          "error, never the old index",
          run(script, both(state_file("release"), state_file("index", f"{uri} {suite}\n"), state_file("key-sqv"))),
          **dict(refused, says=[key_error.format("W: An error occurred during the signature verification.*OpenPGP signature "
                                                 "verification failed: .*Missing key")]))
    # the forms apt prints once the suite's lists of an earlier fetch are there (measured on apt 2.8.4)
    check("the suite's lists of an earlier fetch there, then the suite refused (404): 'no longer has a Release file', "
          "told at once",
          run(script, both(state_file("release"), state_file("index-refused"))),
          **dict(refused, says=[r"^::error::.*refused it, not asked again -- E: The repository '.*' no longer has a Release "
                                r"file\."], never=[r"attempt [12]/3"]))
    # a suite served unsigned is no key error: asked again, as a suite being published, the last
    # attempt naming it, no key remedy
    unsigned = r"the suite was served unsigned: no InRelease, no Release\.gpg -- E: The repository '.*' is {} signed\."
    check("a Release with no signature (no InRelease, no Release.gpg) once, then signed: asked again, never a key error",
          run(script, state_file("index-unsigned-n", "1")),
          **dict(failed_once, says=[r"^::warning::.* -- " + unsigned.format("not") + r" \(attempt 1/3\)"],
                 never=[r"does not verify", r"LLVM_APT_KEY_FINGERPRINT"]))
    check("a Release whose Release.gpg the host answers 503 with a body once (apt 3.0.3: an Err: line before 'is not "
          "signed'), then signed: the same class, asked again, never a key error",
          run(script, state_file("index-unsigned-503-n", "1")),
          **dict(failed_once, says=[r"^::warning::.* -- " + unsigned.format("not") + r" \(attempt 1/3\)"],
                 never=[r"does not verify", r"LLVM_APT_KEY_FINGERPRINT"]))
    check("a Release with no signature every time: three fetches, the last naming the unsigned suite, no key remedy",
          run(script, state_file("index-unsigned")),
          ok=False, updates=3, slept=[10, 20], list=False,
          says=[r"^::error::.*3 attempts failed, the last -- " + unsigned.format("not")],
          never=[r"does not verify", r"LLVM_APT_KEY_FINGERPRINT"])
    check("the suite's lists of an earlier fetch there, then a Release with no signature: 'is no longer signed', asked "
          "again, never a key error",
          run(script, both(state_file("release"), state_file("index-unsigned"))),
          ok=False, updates=3, slept=[10, 20], list=False,
          says=[r"^::error::.*3 attempts failed, the last -- " + unsigned.format("no longer")],
          never=[r"does not verify"])
    check("the suite's index arrived and names no clang of the version: told at once, the source removed again",
          run(script, state_file("index-without-clang")),
          **dict(refused, says=[rf"^::error::.*{suite} arrived and names no clang-{VERSION}"]))
    check("the candidate elsewhere (a higher version in the distribution's archive): refused by name",
          run(script, state_file("candidate-elsewhere")),
          ok=False, updates=1, list=False, says=[rf"^::error::clang-{VERSION}: its candidate is not {re.escape(uri)} {suite}'s"])
    check("no candidate at all (Candidate: (none), the suite's version pinned out): refused by name",
          run(script, state_file("candidate-none")),
          ok=False, updates=1, list=False, says=[rf"^::error::clang-{VERSION}: its candidate is not {re.escape(uri)} {suite}'s"])
    check("the suite's index held by another source of apt.llvm.org alone (a host in capitals): told at once -- the "
          "suite's name is not the pinned source",
          run(script, state_file("candidate-other-uri")),
          ok=False, updates=1, list=False, says=[rf"^::error::.*{suite} arrived and names no clang-{VERSION}: not asked again"])
    check("lldb's candidate held by another source of apt.llvm.org alone, clang's by the source: refused by name",
          run(script, state_file("candidate-other-uri-lldb")),
          ok=False, updates=1, list=False, says=[rf"^::error::lldb-{VERSION}: its candidate is not {re.escape(uri)} {suite}'s"])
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
    # llvm-toolchain-noble-22 main`): read, judged and fetched before the general update reads it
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

    # a stale pin in a host's keyring: the case's own key pinned (a copy of the installer, its pin and its key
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
          "(_apt) reads",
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

    # the host's sources read as apt reads them, and what apt reads that this script does not judge (apt's reading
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
          **dict(told_before, says=[host_says("error") + r"\(deb\) trusted=maybe, a value apt's StringToBool reads as "
                                                         r"neither: the host may trust the source unverified -- refused"]))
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
    for value in ("false", "OFF", "0x0", "without", "0", "disable", "0b0"):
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

    # this script's own list of an earlier run: set aside
    # before the general update reads it, whatever the profile; its bytes dropped when the step writes the source anew;
    # dropped, said, when it is an entry of the source (its suite, a URI apt keys as the source's) and the step reused a
    # host's entry of that source, the reuse PROVEN -- the suite fetched through it before the general update, and every
    # package's candidate the suite's of the source after it --, whatever fails after that (the packages' install); put
    # back, byte for byte, on every other path -- a failure before the reuse is proven (a candidate elsewhere) included
    earlier_text = "# an earlier run of this script\n"

    def earlier_run(etc: Path, state: Path, of: str = suite) -> None:
        (etc / "keyrings").mkdir(exist_ok=True)
        (etc / "keyrings" / "apt.llvm.org.gpg").write_bytes(pinned_ring)
        (etc / "sources.list.d" / OWN_LIST).write_text(
            earlier_text + f"deb [signed-by={etc / 'keyrings' / 'apt.llvm.org.gpg'}] {uri} {of} main\n")

    aside = rf"^::notice::.*/{re.escape(OWN_LIST)}, this script's list of an earlier run, set aside before apt-get update reads it"
    back = rf"^::notice::.*/{re.escape(OWN_LIST)}, this script's list of an earlier run, put back as it was"

    def earlier_back(case: str, r: Run) -> None:
        if r.list is None or not r.list.startswith(earlier_text):
            FAILED.append(case)  # one case, however many of its checks fail: the summary counts cases
            print(f"FAIL {case}: the earlier list is not back as it was: {r.list!r}")

    r = run(script, earlier_run)
    case = ("this script's list of an earlier run there, the suite answering: set aside, then written anew (its old "
            "bytes dropped)")
    check(case, r, **dict(ok, says=[aside], never=[back]))
    if r.list is None or r.list.startswith(earlier_text):
        FAILED.append(case)
        print(f"FAIL {case}: the earlier list not written anew: {r.list!r}")
    case = ("this script's list of an earlier run there, the suite then refused (404): set aside before the general "
            "update, the refusal told by its class -- never apt_retry's three attempts --, the list put back as it was")
    r = run(script, both(earlier_run, state_file("index-refused")))
    check(case, r, **dict(refused, list=True, says=[aside, r"^::error::.*refused it, not asked again", back],
                          never=[r"failed three times", r"^::warning::apt-get update failed"]))
    earlier_back(case, r)
    # beside a host's entry the step reused and fetched through: the host's entry IS the source, and the
    # earlier list -- signed-by this script's keyring, the host's entry by its own -- a second entry of it, which apt
    # refuses beside it at the host's next update (the Signed-By conflict, measured): dropped, said, never put back
    dropped = (rf"^::notice::.*/{re.escape(OWN_LIST)}, this script's list of an earlier run, dropped -- not put back: "
               r"this step reused .*llvm-22\.list:1, the host's entry of the source, and fetched the suite through it; "
               r"the earlier list \(deb \[signed-by=.*apt\.llvm\.org\.gpg\] .*\) would be a second entry of that source")
    case = ("this script's list of an earlier run beside the host's entry of the source signed-by a keyring of the pin: "
            "set aside, the host's entry reused and fetched through, the earlier list dropped -- said, not put back")
    r = run(script, both(earlier_run, host_entry(pinned_ring)))
    check(case, r, **dict(reused, list=False, keyring=True, says=[aside, dropped, host_says("notice") + r"signed-by .*reused"],
                          never=[back]))
    case = ("this script's list of an earlier run beside the host's entry of the source, reused, the candidate then "
            "another source's: a failure -- the earlier list put back as it was, never dropped")
    r = run(script, both(earlier_run, host_entry(pinned_ring), state_file("candidate-elsewhere")))
    check(case, r, **dict(ok=False, list=True, keyring=True, says=[aside, back, r"the host's entry that was used, left as it was"],
                          never=[dropped]))
    earlier_back(case, r)
    # dropped once the reuse is proven, whatever fails after it -- the packages' install included
    case = ("this script's list of an earlier run beside the host's entry of the source, reused and fetched through, the "
            "packages' install then failing: the earlier list dropped all the same -- said, never put back")
    r = run(script, both(earlier_run, host_entry(pinned_ring), state_file("install-failing")))
    check(case, r, ok=False, updates=1, general=1, slept=[15, 30], list=False, keyring=True, outside=True,
          says=[aside, dropped, r"^::error::apt-get install failed three times"], never=[back])
    # an earlier list of ANOTHER suite (an earlier run for another LLVM_VERSION) is no entry of the source the
    # step reused: put back as it was, never dropped
    other_suite = f"llvm-toolchain-{code}-21"
    case = (f"this script's list of an earlier run of another suite ({other_suite}) beside the host's entry of the source, "
            "reused: no entry of that source -- put back as it was, never dropped")
    r = run(script, both(lambda etc, state: earlier_run(etc, state, of=other_suite), host_entry(pinned_ring)))
    check(case, r, **dict(reused, list=True, keyring=True,
                          says=[aside, back + rf": it is no entry of the source this step reused \(.*llvm-22\.list:1\)"],
                          never=[r"dropped -- not put back"]))
    earlier_back(case, r)
    case = ("this script's list of an earlier run, a profile that asks no LLVM: set aside for the general update (which "
            "does not read the source), put back as it was")
    r = run(script, earlier_run, args=("--gcc-14",))
    check(case, r, ok=True, updates=0, general=0, list=True, says=[aside, back])
    earlier_back(case, r)

    # the script's own files under umask 077: the list and the keyring 0644 whatever the caller's umask,
    # read by apt-cache as the caller (the stub refuses a sources file others cannot read)
    r = run(script, umask=0o077)
    check("under umask 077: the source written and fetched, apt-cache reading its list", r, **ok)
    if (r.list_mode, r.keyring_mode) != (0o644, 0o644):
        FAILED.append("the script's own files under umask 077")
        print(f"FAIL the script's own files under umask 077: the list {r.list_mode and oct(r.list_mode)}, "
              f"the keyring {r.keyring_mode and oct(r.keyring_mode)}; 0o644 each expected")
    else:
        print("PASS the script's own files under umask 077: the list and the keyring 0644")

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
          **dict(told_before, says=[r"^::error::the host lists .* deb-src only or flat, its key written in its Signed-By "
                                    r"field: .* refused"]))
    check("the suite listed http:// (ONE source with https:// to apt) with no signed-by, and another suite: the entry a "
          "warning as llvm.sh's line, the other suite named, the source added",
          run(script, both(global_pin, state_file("apt2"), write("other.list", f"deb http://apt.llvm.org/{code}/ {suite} main\n"
                                                                               f"deb {uri} llvm-toolchain-{code}-19 main\n"))),
          **dict(no_signed_by, says=[r"^::notice::.*other\.list names apt\.llvm\.org too",
                                     rf"^::warning::.*other\.list:1 lists http://apt\.llvm\.org/{code}/ {suite} \(deb\) with no "
                                     r"signed-by"],
                 never=[r"^::error::"]))

    # the suite under another spelling of its URI (apt's key measured on apt 2.8.4: http:// and https://
    # one source, a host in capitals or an explicit port another): every entry judged for what takes verification away
    def spelled(url: str, options: str = "") -> Callable[[Path, Path], None]:
        return write("other.list", f"deb {options}{url} {suite} main\n")

    for url in (f"http://apt.llvm.org/{code}/", f"HTTPS://apt.llvm.org/{code}/", f"https://lab@apt.llvm.org/{code}/",
                f"https://APT.LLVM.ORG/{code}/", f"https://apt.llvm.org:443/{code}/"):
        check(f"[trusted=yes] {url} (another spelling of the source's URI): refused by name before any network",
              run(script, spelled(url, "[trusted=yes] ")),
              **dict(told_before, says=[rf"^::error::.*other\.list:1 lists {re.escape(url)} {suite} \(deb\) {trusts}"]))
    check("[allow-insecure=yes] http:// (the same source to apt): refused by name before any network",
          run(script, spelled(f"http://apt.llvm.org/{code}/", "[allow-insecure=yes] ")),
          **dict(told_before, says=[rf"^::error::.*other\.list:1 lists http://apt\.llvm\.org/{code}/ {suite} \(deb\) "
                                    r"allow-insecure=yes: the host weakens the source's verification -- refused"]))
    check("the suite listed http:// signed-by a keyring of the pin: the same source to apt -- reused, fetched as the "
          "host's entry spells it",
          run(script, both(host_entry(pinned_ring, file=None),
                           lambda etc, state: spelled(f"http://apt.llvm.org/{code}/", f"[signed-by={ring_of(etc)}] ")(etc, state))),
          **dict(reused, says=[rf"^::notice::.*other\.list:1 lists http://apt\.llvm\.org/{code}/ {suite} signed-by .*, which holds "
                               r"the pinned key alone"]))
    check("the suite listed https://APT.LLVM.ORG/ (another source to apt) signed-by a keyring of another key: said, not "
          "refused, the source added",
          run(script, both(host_entry(other_ring, file=None),
                           lambda etc, state: spelled(f"https://APT.LLVM.ORG/{code}/", f"[signed-by={ring_of(etc)}] ")(etc, state))),
          **dict(ok, says=[r"^::notice::.*other\.list:1 lists https://APT\.LLVM\.ORG/.* another source to apt .*verified by its "
                           r"own keyring, never the pin"], never=[r"^::error::", r"^::warning::"]))

    # the port as apt reads it (apt's URI::CopyFrom, measured on apt 3.0.3, QB-1283):
    # atoi -- `:`, `:0` no port, the source itself; `:0443` the port 443, another source
    def spelled_by(url: str, ring: bytes) -> Callable[[Path, Path], None]:
        return both(host_entry(ring, file=None), lambda etc, state: spelled(url, f"[signed-by={ring_of(etc)}] ")(etc, state))

    for port in (":", ":0"):
        url = f"https://apt.llvm.org{port}/{code}/"
        check(f"the suite listed {url} (no port to apt: the source itself) signed-by a keyring of another key: judged as "
              f"the source -- refused before any network, the fingerprints named",
              run(script, spelled_by(url, other_ring)),
              **dict(told_before, says=[rf"^::error::.*other\.list:1 lists {re.escape(url)} {suite} \(deb\) signed-by .*, in "
                                        rf"which gpg reads {other} -- the pin is"]))
    url = f"https://apt.llvm.org:0/{code}/"
    check(f"the suite listed {url} signed-by a keyring of the pin: the source itself to apt -- reused, fetched as the "
          f"host's entry spells it",
          run(script, spelled_by(url, pinned_ring)),
          **dict(reused, says=[rf"^::notice::.*other\.list:1 lists {re.escape(url)} {suite} signed-by .*, which holds the "
                               r"pinned key alone"]))
    url = f"https://apt.llvm.org:0443/{code}/"
    check(f"POSITIVE CONTROL: the suite listed {url} (the port 443 to apt: another source) signed-by a keyring of another "
          f"key: said, not refused, the source added",
          run(script, spelled_by(url, other_ring)),
          **dict(ok, says=[rf"^::notice::.*other\.list:1 lists {re.escape(url)} .* another source to apt .*verified by its own "
                           r"keyring, never the pin"], never=[r"^::error::", r"^::warning::"]))
    # the path's spelling: apt keys `//<codename>/`, `/<codename>/./`, `/x/../<codename>/` -- and a host
    # with a trailing dot -- as ANOTHER source (measured) and requests them as written, which a server that
    # normalises the path serves as the suite (measured with a Python server): judged for what takes verification
    # away, never reused
    for url in (f"https://apt.llvm.org//{code}/", f"https://apt.llvm.org/{code}/./", f"https://apt.llvm.org/x/../{code}/",
                f"https://apt.llvm.org/{code}//", f"https://apt.llvm.org./{code}/", f"https://apt.llvm.org:0/{code}/",
                f"https://apt.llvm.org:0443/{code}/"):
        check(f"[trusted=yes] {url} (a spelling apt keys as another source, or as the source): refused by name before any "
              f"network",
              run(script, spelled(url, "[trusted=yes] ")),
              **dict(told_before, says=[rf"^::error::.*other\.list:1 lists {re.escape(url)} {suite} \(deb\) {trusts}"]))
    url = f"https://apt.llvm.org/{code}//"
    check(f"POSITIVE CONTROL: the suite listed {url} (apt adds a slash only when none ends the path: another source) "
          f"signed-by a keyring of another key: said, not refused, the source added",
          run(script, spelled_by(url, other_ring)),
          **dict(ok, says=[rf"^::notice::.*other\.list:1 lists {re.escape(url)} .* another source to apt"],
                 never=[r"^::error::", r"^::warning::"]))
    check(f"[trusted=yes] {uri} ./{suite} (the suite in a spelling apt keys as another source and requests as written: "
          f"dists/./{suite}/): refused by name before any network",
          run(script, write("other.list", f"deb [trusted=yes] {uri} ./{suite} main\n")),
          **dict(told_before, says=[rf"^::error::.*other\.list:1 lists {re.escape(uri)} \./{suite} \(deb\) {trusts}"]))
    escaped = f"https://apt.llvm.org/%{ord(code[0]):02X}{code[1:]}/"
    check(f"a deb822 stanza URIs: {escaped} (apt reads a deb822 value as written: another source, its path requested as "
          f"written, which a server decodes) Trusted: yes: refused by name before any network",
          run(script, write("llvm.sources", f"Types: deb\nURIs: {escaped}\nSuites: {suite}\nComponents: main\nTrusted: yes\n")),
          **dict(told_before, says=[rf"^::error::.*llvm\.sources:1 lists {re.escape(escaped)} {suite} \(deb\) {trusts}"]))
    check(f"POSITIVE CONTROL: a deb822 stanza URIs: {escaped} signed-by a keyring of another key: another source to apt -- "
          f"said, not refused, the source added",
          run(script, both(host_entry(other_ring, file=None),
                           lambda etc, state: write("llvm.sources", f"Types: deb\nURIs: {escaped}\nSuites: {suite}\n"
                                                                    f"Components: main\nSigned-By: {ring_of(etc)}\n")(etc, state))),
          **dict(ok, says=[rf"^::notice::.*llvm\.sources:1 lists {re.escape(escaped)} .* another source to apt"],
                 never=[r"^::error::", r"^::warning::"]))
    # a one-line entry's words as apt reads them (ParseQuoteWord: %XX decoded, `"` dropped -- measured on apt 3.0.3):
    # the URI, the suite, an option's name and value -- each the source, its suite, trusted=yes to apt
    as_read = rf"^::error::.*other\.list:1 lists {re.escape(uri)} {suite} \(deb\) {trusts}"
    host_escaped = f"https://apt%2Ellvm.org/{code}/"
    for written in (f"[trusted=yes] {escaped} {suite}", f'[trusted=yes] "{uri}" {suite}', f"[trusted=yes] {host_escaped} {suite}",
                    f"[trusted=yes] {uri} {suite[:-1]}%{ord(suite[-1]):02X}", f"[tru%73ted=yes] {uri} {suite}",
                    f'["trusted=yes"] {uri} {suite}', f"[trusted=y%65s] {uri} {suite}"):
        check(f"a one-line entry `deb {written} main` (apt decodes its words: the source, trusted=yes): refused by name "
              f"before any network",
              run(script, write("other.list", f"deb {written} main\n")), **dict(told_before, says=[as_read]))
    check(f"a one-line entry signed-by a keyring of the pin, its URI written {escaped} (the source to apt): reused, fetched "
          f"as apt reads it",
          run(script, spelled_by(escaped, pinned_ring)),
          **dict(reused, says=[rf"^::notice::.*other\.list:1 lists {re.escape(uri)} {suite} signed-by .*, which holds the "
                               r"pinned key alone"]))

    # the path apt requests is the URI, `dists/` and the suite JOINED, as written (measured on apt
    # 3.0.3): a suite whose path is split across the URI and the suite field -- `https://apt.llvm.org/
    # ../<codename>/dists/<suite>`, which a server that normalises the path serves as the suite's -- is judged as the
    # suite, for what takes verification away, never reused; the flat form (a suite ending with `/`, no component) is
    # the URI and the suite alone
    for written in (f"https://apt.llvm.org/ ../{code}/dists/{suite} main", f"https://apt.llvm.org/{code}/x/ ../../dists/{suite} main",
                    f"https://apt.llvm.org/x/ ../../{code}/dists/./{suite} main", f"https://apt.llvm.org/ {code}/dists/{suite}/",
                    f"https://apt.llvm.org/{code}/dists/{suite}/ ./"):
        listed = written[:-len(" main")] if written.endswith(" main") else written
        check(f"[trusted=yes] {written} (the suite's path split across the URI and the suite: another source to apt, "
              f"whose request a normalising server serves as the suite's): refused by name before any network",
              run(script, write("other.list", f"deb [trusted=yes] {written}\n")),
              **dict(told_before, says=[rf"^::error::.*other\.list:1 lists {re.escape(listed)} \(deb\) {trusts}"]))
    check(f"a deb822 stanza URIs: https://apt.llvm.org/ Suites: ../{code}/dists/{suite} Trusted: yes (the path split): "
          f"refused by name before any network",
          run(script, write("llvm.sources", f"Types: deb\nURIs: https://apt.llvm.org/\nSuites: ../{code}/dists/{suite}\n"
                                            f"Components: main\nTrusted: yes\n")),
          **dict(told_before, says=[rf"^::error::.*llvm\.sources:1 lists https://apt\.llvm\.org/ \.\./{code}/dists/{suite} "
                                    rf"\(deb\) {trusts}"]))
    check(f"POSITIVE CONTROL: the suite listed https://apt.llvm.org/ ../{code}/dists/{suite} (the path split: another "
          f"source to apt) signed-by a keyring of another key: said, not refused, the source added",
          run(script, both(host_entry(other_ring, file=None),
                           lambda etc, state: write("other.list", f"deb [signed-by={ring_of(etc)}] https://apt.llvm.org/ "
                                                                  f"../{code}/dists/{suite} main\n")(etc, state))),
          **dict(ok, says=[rf"^::notice::.*other\.list:1 lists https://apt\.llvm\.org/ \.\./{code}/dists/{suite} \(deb\): another "
                           r"source to apt"], never=[r"^::error::", r"^::warning::"]))

    # a %00 in a one-line word (measured on apt 3.0.3): ParseQuoteWord keeps the NUL and goes on --
    # an option whose name holds it is one apt does not know, the file read; a value is read by StringToBool to its NUL
    for options in ("tru%00sted=yes signed-by={ring}", "a%00=b signed-by={ring}", "trusted%00=yes signed-by={ring}"):
        check(f"a one-line entry [{options}] (an option apt does not know: the NUL kept, the word going on): the file read "
              f"-- reused, never refused as a malformed option",
              run(script, line_with(options)),
              **dict(reused, says=[host_says("notice") + r"signed-by .*llvm\.gpg, which holds the pinned key alone"],
                     never=[r"^::error::", r"apt refuses the whole file"]))
    check("a one-line entry [trusted=yes%00x signed-by=<a keyring of the pin>] (StringToBool reads `yes`, to the NUL): "
          "refused by name before any network",
          run(script, line_with("trusted=yes%00x signed-by={ring}")),
          **dict(told_before, says=[host_says("error") + rf"\(deb\) {trusts}"]))
    check("a one-line entry [trusted=y%00es signed-by=<a keyring of the pin>] (StringToBool reads `y`, neither): refused by "
          "name before any network, the value as written",
          run(script, line_with("trusted=y%00es signed-by={ring}")),
          **dict(told_before, says=[host_says("error") + r"\(deb\) trusted=y%00es, a value apt's StringToBool reads as "
                                                         r"neither"]))
    check("a one-line entry [allow-insecure=yes%00 signed-by=<a keyring of the pin>] (StringToBool reads `yes`): refused "
          "by name before any network",
          run(script, line_with("allow-insecure=yes%00 signed-by={ring}")),
          **dict(told_before, says=[host_says("error") + r"\(deb\) allow-insecure=yes%00: the host weakens the source's "
                                                         r"verification -- refused"]))
    check("a one-line entry [signed-by=<a keyring of the pin>%00] (a keyring path that holds a NUL): refused by name "
          "before any network -- this script reads one keyring path",
          run(script, line_with("signed-by={ring}%00")),
          **dict(told_before, says=[host_says("error") + r"\(deb\) signed-by .*%00: this script reads one keyring path"]))

    # a value with a NUL read to its NUL: the words StringToBool reads as false there -- `no` --
    # weaken nothing and trust nothing: the entry is read on, reused
    for options in ("trusted=no%00x signed-by={ring}", "allow-insecure=no%00 signed-by={ring}"):
        check(f"POSITIVE CONTROL: a one-line entry [{options}] (StringToBool reads `no`, to the NUL): read on -- reused",
              run(script, line_with(options)),
              **dict(reused, says=[host_says("notice") + r"signed-by .*llvm\.gpg, which holds the pinned key alone"],
                     never=[r"^::error::"]))

    # a spelling of the host this script does not read (QB-1283, the rule that closes the
    # class): an entry whose URI holds apt.llvm.org's name before its path (scheme, user, authority) while the script
    # reads another host in it -- the host in brackets, a URI with no `//`, a `/` in brackets in the user part -- is
    # refused by name before any network, whatever its suite, its options or its keyring; what stays outside by
    # construction is another repository (a mirror, an address), whose URI does not hold the name before its path
    unread = r": a spelling of apt\.llvm\.org this script does not read -- the URI holds its name before its path"
    for written, shown in ((f"https://[apt.llvm.org]//{code}/", None), (f"https:apt.llvm.org//{code}/", None),
                           (f"https://[x/]@apt.llvm.org//{code}/", None), (f"https://[APT.LLVM.ORG]:443/{code}/", None),
                           (f"https://[apt%2Ellvm.org]/{code}/", f"https://[apt.llvm.org]/{code}/")):
        check(f"[trusted=yes] {written} {suite} (a spelling of the host this script does not read): refused by name before "
              f"any network -- never passed unjudged beside this script's entry",
              run(script, write("other.list", f"deb [trusted=yes] {written} {suite} main\n")),
              **dict(told_before, says=[rf"^::error::.*other\.list:1 lists {re.escape(shown or written)} {suite} \(deb\)"
                                        + unread], never=[r"trusts the source unverified"]))
    check(f"a one-line entry signed-by a keyring of the pin, its URI written https://[apt.llvm.org]/{code}/: refused by name "
          f"before any network -- never reused, never judged as the source",
          run(script, spelled_by(f"https://[apt.llvm.org]/{code}/", pinned_ring)),
          **dict(told_before, says=[rf"^::error::.*other\.list:1 lists https://\[apt\.llvm\.org\]/{code}/ {suite} \(deb\)"
                                    + unread], never=[r"reused"]))
    check(f"[trusted=yes] https://[apt.llvm.org]//{code}/ of ANOTHER suite (llvm-toolchain-{code}-21): refused by name all "
          f"the same -- the script reads no host in it, so no suite either",
          run(script, write("llvm-21.list", f"deb [trusted=yes] https://[apt.llvm.org]//{code}/ llvm-toolchain-{code}-21 main\n")),
          **dict(told_before, says=[rf"^::error::.*llvm-21\.list:1 lists https://\[apt\.llvm\.org\]//{code}/ "
                                    rf"llvm-toolchain-{code}-21 \(deb\)" + unread]))
    check(f"a deb822 stanza URIs: https://[apt.llvm.org]//{code}/ Trusted: yes: refused by name before any network",
          run(script, write("llvm.sources", f"Types: deb\nURIs: https://[apt.llvm.org]//{code}/\nSuites: {suite}\n"
                                            f"Components: main\nTrusted: yes\n")),
          **dict(told_before, says=[rf"^::error::.*llvm\.sources:1 lists https://\[apt\.llvm\.org\]//{code}/ {suite} "
                                    r"\(deb\)" + unread]))
    check("POSITIVE CONTROL: [trusted=yes] of a mirror -- another host, apt.llvm.org's name nowhere in its URI -- of the "
          "suite: another repository, outside by construction (verified by its own key): not judged, the source added",
          run(script, write("mirror.list", f"deb [trusted=yes] https://mirror.invalid/llvm/{code}/ {suite} main\n")),
          **dict(ok, never=[r"^::error::", r"^::warning::", r"mirror\.list"]))
    # the three refused spellings' twin: the name in the mirror's PATH, not before it
    check("POSITIVE CONTROL: [trusted=yes] of a mirror whose PATH holds apt.llvm.org's name "
          f"(https://mirror.invalid/apt.llvm.org/{code}/): the name is not before its path -- another repository, not "
          "judged, the source added",
          run(script, write("mirror.list", f"deb [trusted=yes] https://mirror.invalid/apt.llvm.org/{code}/ {suite} main\n")),
          **dict(ok, never=[r"^::error::", r"^::warning::", r"a spelling of apt\.llvm\.org this script does not read"]))
    # the port as C's atoi reads it, its white space skipped:
    # `:%20443` of a one-line word is the port 443 to apt and to the script alike -- another source, never reused
    check(f"the suite listed https://apt.llvm.org:%20443/{code}/ (a one-line word: the port 443, the space skipped as "
          f"atoi skips it) signed-by a keyring of the pin: another source to apt -- said, never reused, the source added",
          run(script, spelled_by(f"https://apt.llvm.org:%20443/{code}/", pinned_ring)),
          **dict(ok, says=[rf"^::notice::.*other\.list:1 lists https://apt\.llvm\.org: 443/{code}/ {suite} \(deb\): another "
                           r"source to apt \(its host, its port"],
                 never=[r"reused", r"^::error::", r"^::warning::", r"names no clang"]))
    # the counter-form of the joined path above: the host's URI whose joined path is NOT the suite's --
    # /x/<codename>/dists/<suite>, a 404 there -- trusted=yes: another path of the host, not judged
    check(f"POSITIVE CONTROL: [trusted=yes] https://apt.llvm.org/x/ ../{code}/dists/./{suite} (the joined path "
          f"/x/{code}/dists/{suite}: not the suite's): not judged, the source added",
          run(script, write("other.list", f"deb [trusted=yes] https://apt.llvm.org/x/ ../{code}/dists/./{suite} main\n")),
          **dict(ok, says=[r"^::notice::.*other\.list names apt\.llvm\.org too"],
                 never=[r"^::error::", r"^::warning::", r"trusts the source unverified"]))
    # a flat entry whose joined Release URL is the source's own: ONE source with the script's to apt --
    # measured on apt 2.8.4 by a QB-1283 probe (qb run 48348612925): beside the source's entry under another
    # keyring, "Conflicting values set for option Signed-By" -- so judged AS THE SOURCE, its form, its trusted value and
    # its keyring against the pin, never copied or reused (it lists no `<suite>/main`); both flat spellings, and the
    # probe's control, `//<codename>/`, another source, as their twin
    one_source = (r"the source's own Release URL once joined \(https://apt\.llvm\.org/{code}/dists/{suite}/\) -- one "
                  r"source with this script's to apt \(measured on apt 2\.8\.4").format(code=code, suite=suite)

    def flat_entry(written: str, ring: bytes) -> Callable[[Path, Path], None]:
        return both(host_entry(ring, file=None),
                    lambda etc, state: write("other.list", f"deb [signed-by={ring_of(etc)}] {written}\n")(etc, state))

    for written in (f"https://apt.llvm.org/ {code}/dists/{suite}/", f"https://apt.llvm.org/{code}/dists/ {suite}/"):
        check(f"a flat entry `{written}` (its joined Release URL the source's own: ONE source to apt, measured) "
              f"signed-by a keyring of another key: judged as the source -- refused before any network, the "
              f"fingerprints named",
              run(script, flat_entry(written, other_ring)),
              **dict(told_before, says=[rf"^::notice::.*other\.list:1 lists {re.escape(written)} \(deb\): " + one_source,
                                        rf"^::error::.*other\.list:1 lists {re.escape(written)} \(deb\) signed-by .*, in "
                                        rf"which gpg reads {other} -- the pin is"]))
    flat_written = f"https://apt.llvm.org/ {code}/dists/{suite}/"
    case = (f"a flat entry `{flat_written}` signed-by a keyring of the pin: the source to apt, never reused (it lists no "
            f"{suite}/main) -- this script's entry signed-by THAT keyring, apt comparing a source's keyrings by path")
    r = run(script, flat_entry(flat_written, pinned_ring))
    check(case, r, **dict(ok, general=1, keyring=False,
                          says=[rf"^::notice::.*other\.list:1 lists {re.escape(flat_written)} \(deb\) signed-by .*llvm\.gpg, "
                                r"which holds the pinned key alone: a flat entry of the source, never reused"],
                          never=[r"that entry is the source -- reused", r"^::error::", r"^::warning::"]))
    if r.list != f"deb [signed-by={r.etc.parent / 'host-keyrings' / 'llvm.gpg'}] {uri} {suite} main\n":
        FAILED.append(case)
        print(f"FAIL {case}: the list {r.list!r}")
    check(f"a flat entry `{flat_written}` signed-by=<the pin's fingerprint>: judged as the source -- refused by name, "
          f"this script reads one keyring path",
          run(script, write("other.list", f"deb [signed-by={PUBLISHED}] {flat_written}\n")),
          **dict(told_before, says=[rf"^::error::.*other\.list:1 lists {re.escape(flat_written)} \(deb\) signed-by "
                                    rf"{PUBLISHED}: {one_path}"]))
    check(f"a deb822 flat stanza URIs: https://apt.llvm.org/ Suites: {code}/dists/{suite}/ whose Signed-By holds the pinned "
          f"key itself: the source to apt, never reused -- refused by name, this script's entry cannot name that keyring",
          run(script, write("flat.sources", f"Types: deb\nURIs: https://apt.llvm.org/\nSuites: {code}/dists/{suite}/\n"
                                            f"Signed-By:\n{inline_pin}")),
          **dict(told_before, says=[r"^::error::the host lists .* deb-src only or flat, its key written in its Signed-By "
                                    r"field: .* refused"]))
    check(f"POSITIVE CONTROL, the flat entries' twin: https://apt.llvm.org//{code}/ {suite} (another source to apt, "
          f"measured on apt 3.0.3 and 2.8.4) signed-by a keyring of another key: said, not refused, the source added",
          run(script, spelled_by(f"https://apt.llvm.org//{code}/", other_ring)),
          **dict(ok, says=[rf"^::notice::.*other\.list:1 lists https://apt\.llvm\.org//{code}/ {suite} \(deb\): another "
                           r"source to apt"],
                 never=[r"^::error::", r"^::warning::", r"one source with this script's"]))
    # a host file this script's reader fails on (a caller's `||` turned `set -e` off inside the reading, and the
    # awk's failure on such a file left its entries unread -- an entry trusted=yes there passed): refused by name before
    # any network, never taken for a file of no entry
    for name, text in (("awk-fails.list", f"deb [trusted=yes] {uri} {suite} main\n"),
                       ("awk-fails.sources", f"Types: deb\nURIs: {uri}\nSuites: {suite}\nComponents: main\nTrusted: yes\n")):
        check(f"a host file this script's reader fails on ({name}: the awk stubbed to exit 2), an entry of the source "
              f"trusted=yes in it: refused by name before any network -- never read as a file of no entry",
              run(script, write(name, text)),
              **dict(told_before, says=[rf"^::error::.*/{re.escape(name)}: this script could not read it \(awk exit 2\)"],
                     never=[r"trusts the source unverified"]))
    # the awk read byte by byte whatever the caller's locale: a suite whose last bytes are a wide space
    # in UTF-8 is no flat suite to apt -- an entry, read on; the awk stub refuses such a file read outside the C locale,
    # as a locale-aware awk does, so the case holds on any awk (measured by a QB-1283 probe)
    check("POSITIVE CONTROL: an entry `deb http://ok.invalid/ x/<U+3000> main` (no flat suite to apt, bytes after its /): "
          "read on byte by byte, never a refusal of its file",
          run(script, lambda etc, state: (etc / "sources.list.d" / "wide.list").write_bytes(
              "deb http://ok.invalid/ x/\u3000 main\n".encode("utf-8"))),
          **dict(ok, never=[r"^::error::", r"^::warning::"]))

    # a one-line file apt refuses whole -- at the first line it refuses -- holds no entry apt reads (each
    # refusal measured on apt 3.0.3): when that line names no host, an error at once names the file,
    # the line and apt's words, before any network -- none of the file's entries read (never reused, never judged), never
    # a warning then the general update's three generic attempts; when it names the host, refused by name
    file_refused = (r"apt refuses the whole file \(.*\), and the list of sources with it: none of its entries is one apt "
                    r"reads -- neither apt-get nor apt-cache reads the host's sources until it is mended; refused, nothing "
                    r"written")
    for first, how in (("deb [trusted] http://other.invalid/ x main", r"a deb entry with the option trusted, not an "
                                                                       r"assignment: "),
                       ("deb http://other.invalid/ x", r"a deb entry with no component: "),
                       ("deb http://other.invalid/", r"a deb entry with no suite: "),
                       ("deb [arch=amd64]", r"a deb entry with no URI: "),
                       ("deb", r"a line holding a type alone \(deb\): "),
                       ("deb other.invalid x main", r"a deb entry with a URI apt cannot parse \(other\.invalid: no `:`\): "),
                       ("foo bar", r"a line whose type apt does not know \(foo\): "),
                       ("deb http://other.invalid/ x/ main", r"a deb entry with a component \(main\) after a suite that "
                                                             r"ends with /, the flat form: ")):
        check(f"a file whose first line `{first}` (naming no host) apt refuses the file at, then the host's entry of the "
              f"source signed-by a keyring of the pin: an error at once naming the line and apt's words, before any "
              f"network -- none of the file's entries read, never reused",
              run(script, lambda etc, state, first=first: (host_entry(pinned_ring, file=None)(etc, state), (
                  etc / "sources.list.d" / "llvm-22.list").write_text(
                  f"{first}\ndeb [signed-by={ring_of(etc)}] {uri} {suite} main\n"))),
              **dict(told_before, says=[r"^::error::.*/llvm-22\.list:1: " + how + file_refused],
                     never=[r"reused", r"^::notice::.*llvm-22\.list:2", r"failed three times"]))
    check("the host's entry of the source, then a line naming no host that apt refuses the file at: the entry before it "
          "dropped too (apt reads none of the file) -- an error at once naming the second line, never reused",
          run(script, lambda etc, state: (host_entry(pinned_ring, file=None)(etc, state), (
              etc / "sources.list.d" / "llvm-22.list").write_text(
              f"deb [signed-by={ring_of(etc)}] {uri} {suite} main\ndeb [trusted] http://other.invalid/ x main\n"))),
          **dict(told_before, says=[r"^::error::.*/llvm-22\.list:2: a deb entry with the option trusted, not an "
                                    r"assignment: " + file_refused],
                 never=[r"reused", r"^::notice::.*llvm-22\.list:1", r"failed three times"]))
    check("a line naming no host that apt refuses its file at, then one naming the host that apt would refuse too: the "
          "first decides, as apt reads it -- an error naming it, never one naming the second",
          run(script, write("llvm-22.list", f"deb [trusted] http://other.invalid/ x main\ndeb [trusted=] {uri} {suite} main\n")),
          **dict(told_before, says=[r"^::error::.*/llvm-22\.list:1: a deb entry with the option trusted, not an "
                                    r"assignment: " + file_refused],
                 never=[r"^::error::.*llvm-22\.list:2", r"failed three times"]))
    check("a malformed file naming no host beside the host's entry in another file: an error at once naming it, before "
          "any network -- never the suite fetched through the host's entry first, never apt-cache's refusal after",
          run(script, both(host_entry(pinned_ring), write("bad.list", "deb [trusted] http://other.invalid/ x main\n"))),
          **dict(told_before, says=[r"^::error::.*/bad\.list:1: a deb entry with the option trusted, not an assignment: "
                                    + file_refused],
                 never=[r"reused", r"apt-cache policy cannot read", r"failed three times"]))
    check("a file apt refuses whole at a line naming no host, then an entry of the source trusted=yes in it: an error at "
          "once naming the refused line -- the entry never judged (apt reads none of the file), never a refusal of it by "
          "name",
          run(script, write("llvm-22.list", f"deb [trusted] http://other.invalid/ x main\ndeb [trusted=yes] {uri} {suite} main\n")),
          **dict(told_before, says=[r"^::error::.*/llvm-22\.list:1: a deb entry with the option trusted, not an "
                                    r"assignment: " + file_refused],
                 never=[r"trusts the source unverified", r"llvm-22\.list:2"]))
    # a word apt decodes to a line feed: the line apt refuses the file at, and a keyring path, are each one
    # field of the script's lines -- every octet below 0x21 encoded
    check("a file whose first line `deb [a%0Ab] http://other.invalid/ x main` (a line feed decoded in the option apt "
          "names) apt refuses the file at: an error at once naming it, the option shown as written -- never a second "
          "line read as an entry of the host's",
          run(script, write("bad.list", "deb [a%0Ab] http://other.invalid/ x main\n")),
          **dict(told_before, says=[r"^::error::.*/bad\.list:1: a deb entry with the option a%0Ab, not an assignment: "
                                    + file_refused],
                 never=[r"gpg reads no key", r"bad\.list:b "]))
    check("a one-line entry [signed-by=<a keyring of the pin>%0Ax] (a keyring path holding a line feed): refused by name "
          "before any network -- never read as the keyring before the line feed, never a second entry",
          run(script, line_with("signed-by={ring}%0Ax")),
          **dict(told_before, says=[host_says("error") + r"\(deb\) signed-by /.*llvm\.gpg_x: this script reads one keyring "
                                                         r"path"],
                 never=[r"reused", r"gpg reads no key"]))
    for line, how in ((f"deb {uri} {suite}", r"with no component: apt refuses the whole file \(\"Malformed entry \.\.\. "
                                             r"\(Component\)\"\)"),
                      (f"deb {uri}", r"with no suite"),
                      (f"deb [trusted=yes] {uri} {suite}/ main", r"with a component \(main\) after a suite that ends with "
                                                                 r"/, the flat form"),
                      (f"d%65b [trusted=yes] {uri} {suite} main", r"whose type apt does not know \(d%65b\): apt refuses "
                                                                  r"the whole file \(\"Type 'd%65b' is not known\"\)")):
        check(f"a line `{line}` naming the host, which apt refuses its file at: refused by name before any network",
              run(script, write("llvm-22.list", line + "\n")),
              **dict(told_before, says=[r"^::error::.*/llvm-22\.list:1(:| lists).* " + how]))

    # trusted=no: apt reads trusted=no as a value of its own (TRI_NO): beside an entry with none it refuses
    # the pair -- this script's entry carries trusted=no too
    def own_list_is(case: str, r: Run, want: str) -> None:
        if r.list != want.replace("{ring}", str(r.etc / "keyrings" / "apt.llvm.org.gpg")):
            FAILED.append(case)
            print(f"FAIL {case}: the list {r.list!r}")

    case = "the host's [trusted=no] with no signed-by, the pin among the global keys: this script's entry trusted=no too"
    r = run(script, both(global_pin, write("llvm-22.list", f"deb [trusted=no] {uri} {suite} main\n"), state_file("apt2")))
    check(case, r, **dict(no_signed_by, never=[r"^::error::"]))
    own_list_is(case, r, f"deb [trusted=no signed-by={{ring}}] {uri} {suite} main\n")
    case = "a deb822 stanza Trusted: no, no Signed-By, the pin among the global keys: this script's entry trusted=no too"
    r = run(script, both(global_pin, write("llvm.sources", f"Types: deb\nURIs: {uri}\nSuites: {suite}\nComponents: main\n"
                                                           f"Trusted: no\n")))
    check(case, r, **dict(no_signed_by, never=[r"^::error::"]))
    own_list_is(case, r, f"deb [trusted=no signed-by={{ring}}] {uri} {suite} main\n")
    check("two entries of the source, one [trusted=no] and one without: refused by name before any network -- apt "
          "refuses them together",
          run(script, both(global_pin, write("llvm-22.list", f"deb [trusted=no] {uri} {suite} main\n"
                                                             f"deb-src {uri} {suite} main\n"))),
          **dict(told_before, says=[r"^::error::the host's entries of .* give trusted= a value read as false on some and none "
                                    r"on others: apt refuses them together"]))

    # an empty value: StringToBool("") is false; a one-line option with no value refuses the whole file
    check("a deb822 stanza Trusted: with an empty value (read as no), Signed-By a keyring of the pin: reused",
          run(script, stanza("Signed-By: {ring}\nTrusted:\n")),
          **dict(reused, says=[host_says("notice", r"llvm\.sources:1") + r"signed-by .*, which holds the pinned key alone"]))
    for option in ("trusted=", "signed-by="):
        check(f"a one-line entry [{option}] (an option with no value): refused by name, the file and the option named",
              run(script, both(global_pin, line_with(f"{option} arch=amd64"))),
              **dict(told_before, says=[host_says("error") + rf"\(deb\) with the option {option} and no value: apt refuses the "
                                                             r"whole file"]))
    # the other options apt refuses whole (sourcelist.cc, each measured on apt 3.0.3): named, never
    # read as an option of no value or as none
    for option, how in (("trusted", r"with the option trusted, not an assignment: apt refuses the whole file \(\"\[option\] "
                                    r"not assignment\"\)"),
                        ("signed-by={ring} trusted", r"with the option trusted, not an assignment"),
                        ("=yes", r"with the option =yes and no key: apt refuses the whole file \(\"\[option\] no key\"\)"),
                        ("a", r"with the option a, too short: apt refuses the whole file \(\"\[option\] too short\"\)"),
                        ('"trusted=yes', r"with options apt cannot parse \(.*\): apt refuses the whole file \(\"\[option\] "
                                         r"unparsable\"\)")):
        check(f"a one-line entry [{option} arch=amd64]: refused by name, the file and apt's words named",
              run(script, both(global_pin, line_with(f"{option} arch=amd64"))),
              **dict(told_before, says=[host_says("error") + rf"\(deb\) {how}"]))
    check("a one-line entry [trusted] of ANOTHER suite of apt.llvm.org: apt refuses the whole file all the same -- refused "
          "by name, never read as trusted=no",
          run(script, write("llvm-21.list", f"deb [trusted] {uri} llvm-toolchain-{code}-21 main\n")),
          **dict(told_before, says=[r"^::error::.*/llvm-21\.list:1: a deb entry naming apt\.llvm\.org with the option trusted, "
                                    r"not an assignment: apt refuses the whole file"]))
    check("POSITIVE CONTROL: an empty option block `[ ]` (apt reads no option): llvm.sh's line, read on",
          run(script, both(global_pin, state_file("apt2"), write("llvm-22.list", f"deb [ ] {uri} {suite} main\n"))),
          **dict(no_signed_by, never=[r"^::error::"]))
    check("POSITIVE CONTROL: a `#` inside an entry's option block (apt keeps it: measured) and a comment after the entry: read "
          "as apt reads them -- reused",
          run(script, both(host_entry(pinned_ring, file=None),
                           lambda etc, state: write("llvm-22.list", f"deb [signed-by={ring_of(etc)} arch=amd64#x] {uri} {suite} "
                                                                    f"main # a comment\n")(etc, state))),
          **dict(reused, says=[host_says("notice") + r"signed-by .*llvm\.gpg, which holds the pinned key alone"]))
    check("POSITIVE CONTROL: a deb822 stanza Enabled: with an empty value stays enabled -- read, refused for its key",
          run(script, stanza("Signed-By: {ring}\nEnabled:\n", ring=other_ring, file="off.sources")),
          **dict(told_before, says=[host_says("error", r"off\.sources:1") + rf"\(deb\) .*in which gpg reads {other}"]))

    # the options that take verification away: refused by name, both forms
    weakens = r": the host weakens the source's verification -- refused, nothing written"
    for option in ("allow-insecure=yes", "allow-weak=1", "allow-downgrade-to-insecure=true"):
        check(f"an entry [{option} signed-by=<a keyring of the pin>]: refused by name before any network",
              run(script, line_with(f"{option} signed-by={{ring}}")),
              **dict(told_before, says=[host_says("error") + rf"\(deb\) {option}{weakens}"], never=[r"reused"]))
    # the deb822 fields, which apt 2.8.4 does not read: refused all the same, fail-closed, the message saying
    # so -- never the one-line form's words, which would claim apt reads them
    weakens822 = (r": the host weakens the source's verification -- a deb822 field apt 2\.8\.4 does not read \(an "
                  r"unsigned Release is refused under it\), refused all the same: an apt that reads it would take what "
                  r"the pin refuses; nothing written")
    for field in ("Allow-Insecure", "Allow-Weak", "Allow-Downgrade-To-Insecure"):
        check(f"a deb822 stanza {field}: yes, Signed-By a keyring of the pin: refused by name before any network, the "
              f"message saying apt 2.8.4 does not read the field",
              run(script, stanza(f"Signed-By: {{ring}}\n{field}: yes\n")),
              **dict(told_before, says=[host_says("error", r"llvm\.sources:1") + rf"\(deb\) {field.lower()}=yes{weakens822}"],
                     never=[weakens]))
    for option in ("allow-insecure=no", "check-valid-until=no"):
        check(f"POSITIVE CONTROL: an entry [{option} signed-by=<a keyring of the pin>] (read as false / a freshness "
              f"option, read on): reused",
              run(script, line_with(f"{option} signed-by={{ring}}")),
              **dict(reused, says=[host_says("notice") + r"signed-by .*llvm\.gpg, which holds the pinned key alone"]))

    # the cases that failed, each once: a case whose checks print two FAIL lines (its run's, and its list's or its earlier
    # list's) is one case -- FAIL lines are never the count
    failed = list(dict.fromkeys(FAILED))
    if failed:
        print(f"{len(failed)} case(s) failed: {' | '.join(failed)}")
        return 1
    print("every case passed")
    return 0


if __name__ == "__main__":
    from bounded import bounded
    sys.exit(bounded(main, 1800))
