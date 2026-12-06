"""QB-1283 round 62 (d7): the HTTP host of the apt labs -- round 61's r61/apt_lab_server.py grown by one form: serves
<root> on 127.0.0.1:<port>; a request under /status-<code>/ is answered with that HTTP status and NO body, one under
/body-<code>/ with that status and a body (text/plain); one under /split-<code>/ answers dists/<suite>/InRelease with 404
(no body) and dists/<suite>/Release with <code> (no body; /split-200/ serves the file); one under /gpg-<code>/ answers
dists/<suite>/InRelease with 404 and dists/<suite>/Release.gpg with <code> (no body), the Release served -- and under
/gpgbody-<code>/ the same with a body: the detached signature failing while the Release answers (review 61 d7).
Everything else from the directory after the prefix. Every request is written to <root>/requests.log. Runs until
killed.
    python3 apt_lab_server.py <root> <port>"""
import http.server
import pathlib
import re
import sys

ROOT = pathlib.Path(sys.argv[1]).resolve()
PORT = int(sys.argv[2])
BODY = b"lab error: the status line says what this is\n"


class Handler(http.server.SimpleHTTPRequestHandler):
    def __init__(self, *args, **kwargs):
        super().__init__(*args, directory=str(ROOT), **kwargs)

    def answer(self, code: int, body: bytes, head: bool) -> None:
        self.send_response(code)
        if body:
            self.send_header("Content-Type", "text/plain")
        self.send_header("Content-Length", str(len(body)))
        if code == 429:
            self.send_header("Retry-After", "1")
        self.end_headers()
        if body and not head:
            self.wfile.write(body)

    def answer_status(self, head: bool) -> bool:
        m = re.match(r"^/(status|body)-(\d{3})/", self.path)
        if m:
            self.answer(int(m.group(2)), BODY if m.group(1) == "body" else b"", head)
            return True
        m = re.match(r"^/split-(\d{3})(/.*)$", self.path)
        if m:
            rest = m.group(2)
            if rest.endswith("/InRelease"):
                self.answer(404, b"", head)
                return True
            if rest.endswith("/Release") and m.group(1) != "200":
                self.answer(int(m.group(1)), b"", head)
                return True
            self.path = rest
        m = re.match(r"^/(gpg|gpgbody)-(\d{3})(/.*)$", self.path)
        if m:
            rest = m.group(3)
            if rest.endswith("/InRelease"):
                self.answer(404, b"", head)
                return True
            if rest.endswith("/Release.gpg"):
                self.answer(int(m.group(2)), BODY if m.group(1) == "gpgbody" else b"", head)
                return True
            self.path = rest
        return False

    def do_GET(self):
        if not self.answer_status(False):
            super().do_GET()

    def do_HEAD(self):
        if not self.answer_status(True):
            super().do_HEAD()

    def log_message(self, fmt, *args):
        with (ROOT / "requests.log").open("a", encoding="utf-8") as out:
            out.write("%s %s\n" % (self.command, fmt % args))


http.server.ThreadingHTTPServer(("127.0.0.1", PORT), Handler).serve_forever()
