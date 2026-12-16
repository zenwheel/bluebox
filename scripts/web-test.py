#!/usr/bin/env python3
"""Get Software (bluebox web) tried end to end against a web server of its
own on 127.0.0.1: nothing reaches the network.

    python3 -I scripts/web-test.py BLUEBOX SCRATCH

BLUEBOX is the built program; SCRATCH a folder for the run (its HOME is
SCRATCH/home, made afresh).  The server serves a page of download links to
synthetic files made here (no Apple or third-party software): a 68k
program in BinHex, the same program in BinHex gzipped, and a PDF-ish file
sent as an attachment; /login sets a lasting cookie and /check records
whether the browser sent it back.

Two runs of `bluebox web` with BLUEBOX_WEB_DRIVE's steps (WebGet.swift):
the first signs in, clicks the program's link (imported, as the person's
click; its row closed), has the page's own script start the gzipped one
(asked about first, then allowed), and clicks the PDF (offered to the
Downloads folder, saved, its row gone); the second, a new process, loads
/check.  Then: both programs in the library, the PDF in ~/Downloads,
nothing left in the staging folder, and the cookie sent in the second run.

On Linux, where WebKitGTK doesn't fetch a missing intermediate certificate
itself (gtkweb.c does), HTTPS servers that send only their leaf, whose
Authority Information Access names an intermediate this server serves:
made here (openssl), a test root -> intermediate -> leaf for 127.0.0.1,
the root trusted for these runs alone (SSL_CERT_FILE).  The page loads
(the intermediate fetched once, then kept for a new process); a leaf whose
intermediate comes from a root nobody trusts, an expired leaf and a leaf
for another host never load.

On Linux, run inside the container with a display (Xvfb) and
WEBKIT_DISABLE_SANDBOX_THIS_IS_DANGEROUS=1 (bubblewrap has no namespaces
there); scripts/linux/web-test.sh does that.
"""

import base64
import datetime
import gzip
import hashlib
import http.server
import json
import os
import random
import shutil
import socket
import ssl
import struct
import subprocess
import sys
import threading
import time
import urllib.parse


def resource_fork(resources):
    """A resource fork holding (type, id, data) resources, one of each type."""
    data = b""
    offsets = []
    for _, _, body in resources:
        offsets.append(len(data))
        data += struct.pack(">I", len(body)) + body
    types = []
    for t, _, _ in resources:
        if t not in types:
            types.append(t)
    type_list = struct.pack(">H", len(types) - 1)
    refs = b""
    ref_base = 2 + 8 * len(types)
    for t in types:
        mine = [(i, r) for i, r in enumerate(resources) if r[0] == t]
        type_list += t + struct.pack(">HH", len(mine) - 1, ref_base + len(refs))
        for i, (_, rid, _) in mine:
            refs += struct.pack(">hHI", rid, 0xFFFF, offsets[i] & 0xFFFFFF) + b"\0\0\0\0"
    map_body = type_list + refs
    map_len = 28 + len(map_body)
    header = struct.pack(">IIII", 256, 256 + len(data), len(data), map_len)
    rmap = header + b"\0" * 4 + b"\0\0" + b"\0\0" + struct.pack(">HH", 28, map_len) + map_body
    return header + b"\0" * (256 - 16) + data + rmap


def binhex(name, ftype, creator, data, rsrc):
    """BinHex 4.0, as BinHex and StuffIt wrote it."""

    def crc(b):
        c = 0
        for x in b:
            c ^= x << 8
            for _ in range(8):
                c = ((c << 1) ^ 0x1021) & 0xFFFF if c & 0x8000 else (c << 1) & 0xFFFF
        return struct.pack(">H", c)

    n = name.encode("mac_roman")
    header = bytes([len(n)]) + n + b"\0" + ftype + creator + b"\0\0" + struct.pack(">II", len(data), len(rsrc))
    plain = header + crc(header) + data + crc(data) + rsrc + crc(rsrc)
    escaped = b"".join(b"\x90\x00" if x == 0x90 else bytes([x]) for x in plain)
    alphabet = "!\"#$%&'()*+,-012345689@ABCDEFGHIJKLMNPQRSTUVXYZ[`abcdefhijklmpqr"
    out, acc, bits = [":"], 0, 0
    for x in escaped:
        acc = (acc << 8) | x
        bits += 8
        while bits >= 6:
            bits -= 6
            out.append(alphabet[(acc >> bits) & 63])
        acc &= (1 << bits) - 1
    if bits:
        out.append(alphabet[(acc << (6 - bits)) & 63])
    out.append(":")
    text = "".join(out)
    lines = [text[i:i + 64] for i in range(0, len(text), 64)]
    return ("(This file must be converted with BinHex 4.0)\n\n" + "\n".join(lines) + "\n").encode()


def program(name, creator, padding=0):
    # CODE 1: moveq #0,d0; rts (and padding bytes of data, for a big file)
    resources = [(b"CODE", 1, b"\x70\x00\x4e\x75"), (b"vers", 1, b"\x01\x00\x80\x00")]
    if padding:
        resources.append((b"DATA", 128, random.Random(name).randbytes(padding)))
    rsrc = resource_fork(resources)
    return binhex(name, b"APPL", creator, b"", rsrc)


PAGE = """<!DOCTYPE html><html><head><title>Test Garden</title></head><body>
<h1>Test Garden</h1>
<p><a id=prog href="/files/Web%20Test.hqx">Web Test (BinHex)</a></p>
<p><a id=gz href="/files/Web%20Gz.hqx.gz">Web Gz (BinHex, gzipped)</a></p>
<p><a id=pdf href="/files/Manual.pdf">Manual (PDF)</a></p>
<p><a id=big href="/files/Big.hqx">Big (broken off half way; the server takes ranges)</a></p>
<p><a id=plain href="/files/Plain.hqx">Plain (broken off half way; no ranges)</a></p>
<p><a id=slow href="/files/Slow.hqx">Slow (comes slowly, to be cancelled)</a></p>
<p><a id=away href="/files/Away.hqx">Away (comes slowly, its window closed)</a></p>
<p><a id=second href="/second">The second page</a></p>
</body></html>"""

SECOND = """<!DOCTYPE html><html><head><title>Second Page</title></head><body>
<h1>Second Page</h1><p><input id=field value="some words to move in"></p>
</body></html>"""

MEMBERS = """<!DOCTYPE html><html><head><title>Members</title></head><body>
<h1>Members</h1><p><a id=secret href="/private/Secret.hqx">Secret (BinHex, signed in)</a></p>
</body></html>"""

# The sign-ins: realm -> (user, password).
REALMS = {"/private/": ("Test Area", "mac", "classic"), "/other/": ("Other Area", "mac", "classic")}


def main():
    if len(sys.argv) != 3:
        print(__doc__.strip().split("\n\n")[1], file=sys.stderr)
        return 2
    bluebox, scratch = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
    home = os.path.join(scratch, "home")
    shutil.rmtree(home, ignore_errors=True)
    os.makedirs(home)
    files = {
        "Web Test.hqx": (program("Web Test", b"BBw1"), "application/mac-binhex40", None),
        "Web Gz.hqx.gz": (gzip.compress(program("Web Gz", b"BBw2")), "application/gzip", None),
        "Manual.pdf": (b"%PDF-1.4\n% not a classic file\n", "application/pdf", "attachment; filename=\"Manual.pdf\""),
    }
    big = {name: program(name, creator, 600_000) for name, creator in
           (("Big", b"BBw3"), ("Plain", b"BBw4"), ("Slow", b"BBw5"), ("Away", b"BBw7"))}
    seen = {"check": [], "ports": [], "aia": [], "ranges": [], "auth": [], "gets": [], "left": []}
    aia = {}

    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, fmt, *args):
            sys.stderr.write("server: " + (fmt % args) + "\n")

        def send(self, body, ctype, extra=()):
            self.send_response(200)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(body)))
            for k, v in extra:
                self.send_header(k, v)
            self.end_headers()
            self.wfile.write(body)

        def signed_in(self, path):
            """Whether a protected path's request carries its sign-in (a 401 sent if not)."""
            for prefix, (realm, user, password) in REALMS.items():
                if not path.startswith(prefix):
                    continue
                given = self.headers.get("Authorization") or ""
                good = "Basic " + base64.b64encode(f"{user}:{password}".encode()).decode()
                seen["auth"].append((path, given == good))
                if given == good:
                    return True
                body = b"<html><head><title>Unauthorized</title></head><body>No.</body></html>"
                self.send_response(401)
                self.send_header("WWW-Authenticate", f'Basic realm="{realm}"')
                self.send_header("Content-Type", "text/html")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return False
            return True

        def broken(self, name, ranges, slow=False):
            """A big file: the first time cut off half way (or sent slowly),
            then whole, or with ranges its rest."""
            body = big[name]
            etag = '"' + hashlib.sha256(body).hexdigest()[:16] + '"'
            wanted = self.headers.get("Range")
            seen["gets"].append((name, wanted, self.headers.get("If-Range")))
            if ranges and wanted and wanted.startswith("bytes=") and wanted.endswith("-"):
                start = int(wanted[6:-1])
                seen["ranges"].append((name, start, self.headers.get("If-Range")))
                if_range = self.headers.get("If-Range")
                if 0 < start < len(body) and (if_range is None or if_range == etag):
                    self.send_response(206)
                    self.send_header("Content-Type", "application/mac-binhex40")
                    self.send_header("Content-Range", f"bytes {start}-{len(body) - 1}/{len(body)}")
                    self.send_header("Content-Length", str(len(body) - start))
                    self.send_header("ETag", etag)
                    self.send_header("Accept-Ranges", "bytes")
                    self.end_headers()
                    self.wfile.write(body[start:])
                    return
            first = sum(1 for g in seen["gets"] if g[0] == name) == 1
            self.send_response(200)
            self.send_header("Content-Type", "application/mac-binhex40")
            self.send_header("Content-Length", str(len(body)))
            if ranges:
                self.send_header("ETag", etag)
                self.send_header("Accept-Ranges", "bytes")
                self.send_header("Last-Modified", "Mon, 01 Dec 2026 00:00:00 GMT")
            self.end_headers()
            if not first:
                self.wfile.write(body)
                return
            try:
                if slow:
                    # 16 KB a quarter of a second: some thirteen seconds in all.
                    for i in range(0, len(body), 16384):
                        self.wfile.write(body[i:i + 16384])
                        self.wfile.flush()
                        time.sleep(0.25)
                    return
                time.sleep(1.5)
                self.wfile.write(body[:len(body) // 2])
                self.wfile.flush()
                time.sleep(1.5)
            except OSError:
                seen["left"].append(name)  # the client went (a cancel)
                return
            # The connection dropped half way.
            self.close_connection = True
            try:
                self.connection.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass

        def do_GET(self):
            path = urllib.parse.unquote(urllib.parse.urlparse(self.path).path)
            if not self.signed_in(path):
                return
            if path == "/":
                return self.send(PAGE.encode(), "text/html; charset=utf-8")
            if path == "/private/":
                return self.send(MEMBERS.encode(), "text/html; charset=utf-8")
            if path == "/private/Secret.hqx":
                return self.send(program("Secret", b"BBw6"), "application/mac-binhex40")
            if path == "/other/":
                return self.send(b"<html><head><title>Other</title></head><body>other</body></html>", "text/html")
            if path == "/files/Big.hqx":
                return self.broken("Big", True)
            if path == "/files/Plain.hqx":
                return self.broken("Plain", False)
            if path == "/files/Slow.hqx":
                return self.broken("Slow", True, slow=True)
            if path == "/files/Away.hqx":
                return self.broken("Away", True, slow=True)
            if path == "/second":
                return self.send(SECOND.encode(), "text/html; charset=utf-8")
            if path == "/login":
                return self.send(b"<html><body>signed in</body></html>", "text/html",
                                 [("Set-Cookie", "session=s3cret; Max-Age=86400; Path=/; HttpOnly")])
            if path == "/check":
                seen["check"].append(self.headers.get("Cookie") or "")
                seen["ports"].append(self.server.server_address[1])
                return self.send(b"<html><body>checked</body></html>", "text/html")
            if path.startswith("/aia/") and path[5:] in aia:
                seen["aia"].append(path[5:])
                return self.send(aia[path[5:]], "application/pkix-cert")
            if path.startswith("/files/") and path[7:] in files:
                body, ctype, disposition = files[path[7:]]
                return self.send(body, ctype, [("Content-Disposition", disposition)] if disposition else [])
            self.send_response(404)
            self.end_headers()

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    port = server.server_address[1]
    threading.Thread(target=server.serve_forever, daemon=True).start()
    base = f"http://127.0.0.1:{port}"

    # The same over HTTPS with a certificate nobody trusts (made here, if
    # openssl is there): the page must not load, nor anything be fetched.
    secure = None
    key, cert = os.path.join(scratch, "key.pem"), os.path.join(scratch, "cert.pem")
    if shutil.which("openssl") and subprocess.run(
            ["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", key, "-out", cert, "-days", "1",
             "-subj", "/CN=127.0.0.1"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0:
        secure = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(cert, key)
        secure.socket = context.wrap_socket(secure.socket, server_side=True)
        threading.Thread(target=secure.serve_forever, daemon=True).start()
        secure_base = f"https://127.0.0.1:{secure.server_address[1]}"

    def run(name, steps, extra_env=None):
        script = os.path.join(scratch, name + ".steps")
        with open(script, "w") as f:
            f.write("\n".join(steps) + "\n")
        env = dict(os.environ, HOME=home, BLUEBOX_WEB_DRIVE=script, **(extra_env or {}))
        env.pop("BLUEBOX_LIBRARY", None)
        with open(os.path.join(scratch, name + ".log"), "w") as log:
            p = subprocess.run([bluebox, "web", base + "/"], env=env, stdout=log, stderr=subprocess.STDOUT, timeout=300)
        return p.returncode

    fail = 0

    def check(what, ok):
        nonlocal fail
        print(("ok: " if ok else "FAILED: ") + what)
        if not ok:
            fail = 1

    first = run("first", [
        "loaded",
        f"go {base}/login", "loaded",
        f"go {base}/", "loaded",
        "click #prog", "expect-row Imported Web Test.hqx", f"snap {scratch}/imported.png",
        "press dismiss", "expect-rows 0",
        "script-click #gz", "expect-ask", "press download", "expect-row Imported Web Gz.hqx.gz",
        "click #pdf", "expect-row Manual.pdf is not an archive", f"snap {scratch}/rows.png",
        "press save", "expect-said Saved Manual.pdf", "expect-rows 1",
        "quit",
    ])
    check("first run's steps", first == 0)
    second = run("second", [f"go {base}/check", "loaded", "quit"])
    check("second run's steps", second == 0)

    def log(name):
        with open(os.path.join(scratch, name + ".log")) as f:
            return f.read()

    # Signing in: a wrong password asked again, the right one remembered,
    # a download behind it, and a Cancel that shows the server's refusal.
    auth = run("auth", [
        "loaded", "expect-title Test Garden",
        f"go {base}/private/", "expect-auth Test Area", f"snap {scratch}/auth.png",
        "auth mac wrong", "expect-auth not accepted",
        "auth mac classic remember", "expect-title Members",
        "click #secret", "expect-row Imported Secret.hqx", "press dismiss",
        f"go {base}/other/", "expect-auth Other Area", "auth-cancel", "expect-title Unauthorized",
        "quit",
    ])
    check("signing in: asked, refused, asked again, signed in, and a download behind it", auth == 0)
    check("the password remembered", "remembered the password for 127.0.0.1 (Test Area)" in log("auth"))
    check("the protected download sent the sign-in", ("/private/Secret.hqx", True) in seen["auth"])
    if os.environ.get("BLUEBOX_WEB_TEST_KEYRING"):
        # A new process: the password from the desktop's keyring, used by itself.
        again = run("auth-again", ["loaded", "expect-title Test Garden", f"go {base}/private/", "expect-title Members", "quit"])
        check("a new process signs in with the remembered password", again == 0
              and "used the remembered password for 127.0.0.1" in log("auth-again"))

    # Broken downloads: one whose server takes ranges goes on from where it
    # stopped, one whose server doesn't starts again, and a cancelled one
    # goes on from the history's list.
    resume = run("resume", [
        "loaded", "expect-title Test Garden",
        "click #big", "expect-row Could not download Big.hqx", f"snap {scratch}/failed.png",
        "press resume", "expect-row Imported Big.hqx", "press dismiss",
        "click #plain", "expect-row Could not download Plain.hqx",
        "press resume", "expect-row Imported Plain.hqx", "press dismiss",
        # Cancel as a person clicks it: pressed, released half a second later.
        "click #slow", "expect-row Downloading Slow.hqx", "wait 2", "press-held cancel", "expect-said Cancelled Slow.hqx",
        "history", "expect-history Cancelled", f"snap {scratch}/history.png",
        "history-press resume", "expect-row Imported Slow.hqx",
        "quit",
    ])
    check("broken downloads resumed and imported", resume == 0)
    big_ranges = [r for r in seen["ranges"] if r[0] == "Big"]
    check("the rest of a broken download asked for with a Range (and If-Range)",
          any(r[1] > 0 and r[2] for r in big_ranges))
    plain = [g for g in seen["gets"] if g[0] == "Plain"]
    check("a server without ranges: the download started again", len(plain) >= 2 and not plain[-1][1])
    check("Cancel clicked as a person does stopped it", "went while it was held" not in log("resume")
          and "no such button" not in log("resume"))
    for _ in range(20):
        if "Slow" in seen["left"]:
            break
        time.sleep(0.25)
    check("the server saw the cancelled download stop", "Slow" in seen["left"])
    check("a cancelled download resumed from the history with a Range",
          any(r[0] == "Slow" and r[1] > 0 for r in seen["ranges"]))

    # A window closed while it downloads: kept in the history as
    # interrupted, with what came, and resumed from a new run's list.
    run("close", ["loaded", "expect-title Test Garden", "click #away", "expect-row Downloading Away.hqx", "wait 3",
                  "close"])
    data_folder = os.path.join(home, "Library/Application Support/Blue Box") if sys.platform == "darwin" \
        else os.path.join(home, ".local/share/bluebox")
    entries = json.load(open(os.path.join(data_folder, "Web", "History.json")))
    away = [e for e in entries if e.get("name") == "Away.hqx"]
    check("closing the window kept the download in the history as interrupted",
          bool(away) and away[0].get("outcome") == "interrupted" and away[0].get("resume") is not None)
    for _ in range(20):  # its next write finds the connection gone
        if "Away" in seen["left"]:
            break
        time.sleep(0.25)
    check("the server saw it stop when the window closed", "Away" in seen["left"])
    reopened = run("close-resume", [
        "loaded", "expect-title Test Garden", "history", "expect-history Interrupted", f"snap {scratch}/interrupted.png",
        "history-press resume", "expect-row Imported Away.hqx", "quit",
    ])
    check("an interrupted download resumed from a new run's history with a Range", reopened == 0
          and any(r[0] == "Away" and r[1] > 0 for r in seen["ranges"]))

    # Keys: Back and Forward, not taken from a text field of the page, and
    # Get Software's key held down opens one window, not one a repeat.
    if sys.platform == "darwin":
        back, forward, more = ["cmd+left", "ctrl+left", "cmd+["], ["cmd+right", "ctrl+right", "cmd+]"], "cmd+shift+o"
    else:
        back, forward, more = ["alt+Left", "ctrl+Left"], ["alt+Right", "ctrl+Right"], "ctrl+shift+o"
    steps = ["loaded", "expect-title Test Garden", "click #second", "expect-title Second Page"]
    for b, f in zip(back, forward):
        steps += [f"key {b}", "expect-title Test Garden", f"key {f}", "expect-title Second Page"]
    if sys.platform != "darwin":  # the window has the focus only on X
        steps += ["focus #field", "key ctrl+Left", "wait 1", "expect-title Second Page", "blur"]
    steps += ["expect-windows 1", f"key hold:2:{more}", "wait 2", "expect-windows 2", "quit"]
    keys = run("keys", steps)
    check("Back and Forward by keys, the page's text field keeping its own, "
          "and a held Get Software key opening one window", keys == 0)
    # The same key from a Blue Box Browser window (macOS: never shown, its
    # views asked first as a key window's are, then the menus).
    browser = run("browser-keys", ["loaded", "expect-title Test Garden", "expect-windows 1", "browser",
                                   f"key hold:2:{more}", "wait 2", "expect-windows 2", "quit"],
                  {"BLUEBOX_BROWSER_SNAPSHOT": os.path.join(scratch, "unused.png")} if sys.platform == "darwin" else None)
    said = log("browser-keys")
    check("a held Get Software key in the Blue Box Browser opening one window", browser == 0
          and "the browser window took" not in said
          and (sys.platform == "darwin" or said.count("browser: Get Software") == 1))

    # The history in a new process: what came of each, Show, Remove, Clear.
    hist = run("history", [
        "loaded", "expect-title Test Garden", "history",
        "expect-history Imported as \u201cSlow\u201d", "expect-history Saved to", "expect-history Imported as \u201cBig\u201d",
        f"snap {scratch}/history2.png",
        "history-press show", "history-press dismiss",
        "history-clear", "expect-history-count 0",
        "quit",
    ])
    check("the history's list in a new process: shown, removed from, cleared", hist == 0)
    check("Show shows the saved file", "web: show " in log("history") and "Manual.pdf" in log("history"))
    if secure:
        before = len(seen["check"])
        run("tls", [f"go {secure_base}/check", "wait 5", "quit"])
        check("a certificate nobody trusts is not bypassed", len(seen["check"]) == before)
        secure.shutdown()

    if sys.platform.startswith("linux") and secure:
        intermediates(scratch, base, aia, seen, run, check, Handler)

    if sys.platform == "darwin":
        data = os.path.join(home, "Library/Application Support/Blue Box")
    else:
        data = os.path.join(home, ".local/share/bluebox")
    library = os.path.join(data, "Library")
    if not os.path.isdir(library):
        library = os.path.join(data, "library")
    check("the program imported (by a click)", os.path.isfile(os.path.join(library, "Web Test", "._Web Test")))
    gz = os.path.join(library, "Web Gz")
    found = [os.path.join(d, f) for d, _, fs in os.walk(gz) for f in fs if f == "._Web Gz"]
    check("the gzipped one imported (asked first)", bool(found))
    check("the PDF saved to Downloads", os.path.isfile(os.path.join(home, "Downloads", "Manual.pdf")))
    staging = os.path.join(data, "Web", "Downloads")
    left = os.listdir(staging) if os.path.isdir(staging) else []
    check("nothing left in the staging folder", not left)
    check("the cookie came back in a new run", any("session=s3cret" in c for c in seen["check"]))
    if sys.platform == "darwin":
        jar = os.path.join(data, "Web", "Cookies.json")
        check("the jar is the person's alone", os.path.isfile(jar) and (os.stat(jar).st_mode & 0o077) == 0)
    for name in ("Big", "Plain", "Slow", "Away", "Secret"):
        check(f"{name} imported whole", os.path.isfile(os.path.join(library, name, "._" + name)))
    history = os.path.join(data, "Web", "History.json")
    check("the history is the person's alone, and cleared",
          os.path.isfile(history) and (os.stat(history).st_mode & 0o077) == 0
          and json.load(open(history)) == [])
    resume_folder = os.path.join(data, "Web", "Resume")
    check("nothing kept to resume once done with",
          not (os.path.isdir(resume_folder) and os.listdir(resume_folder)))
    server.shutdown()
    return fail


def openssl(*args):
    subprocess.run(["openssl", *args], check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def https_server(handler, cert, key):
    """A server sending cert (its leaf alone) on 127.0.0.1: its address."""
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(cert, key)
    server.socket = context.wrap_socket(server.socket, server_side=True)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server


def intermediates(scratch, base, aia, seen, run, check, handler):
    """Leaves served without their intermediate (see the docstring)."""
    d = os.path.join(scratch, "pki")
    shutil.rmtree(d, ignore_errors=True)
    os.makedirs(d)

    def path(name):
        return os.path.join(d, name)

    def ca(name, issuer=None):
        """A root (issuer None) or an intermediate under issuer; its DER served at /aia/NAME.der."""
        ext = path(name + ".ext")
        with open(ext, "w") as f:
            f.write("basicConstraints=critical,CA:TRUE\nkeyUsage=critical,keyCertSign,cRLSign\n"
                    "subjectKeyIdentifier=hash\nauthorityKeyIdentifier=keyid\n")
        subj = "/CN=Blue Box Test " + name
        if issuer is None:
            openssl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", path(name + ".key"),
                    "-out", path(name + ".pem"), "-days", "2", "-subj", subj,
                    "-addext", "basicConstraints=critical,CA:TRUE", "-addext", "keyUsage=critical,keyCertSign,cRLSign")
        else:
            openssl("req", "-newkey", "rsa:2048", "-nodes", "-keyout", path(name + ".key"), "-out", path(name + ".csr"),
                    "-subj", subj)
            openssl("x509", "-req", "-in", path(name + ".csr"), "-CA", path(issuer + ".pem"), "-CAkey",
                    path(issuer + ".key"), "-set_serial", str(int.from_bytes(os.urandom(8), "big")),
                    "-out", path(name + ".pem"), "-days", "2", "-extfile", ext)
        openssl("x509", "-in", path(name + ".pem"), "-outform", "DER", "-out", path(name + ".der"))
        with open(path(name + ".der"), "rb") as f:
            aia[name + ".der"] = f.read()

    def leaf(name, issuer, san, start, end):
        """A server's certificate from issuer, naming issuer's DER as its CA Issuers."""
        conf = path(name + ".cnf")
        with open(path(name + ".index"), "w"):
            pass
        with open(path(name + ".serial"), "w") as f:
            f.write(os.urandom(8).hex() + "\n")
        with open(conf, "w") as f:
            f.write(f"""[ca]
default_ca = d
[d]
database = {path(name + ".index")}
new_certs_dir = {d}
serial = {path(name + ".serial")}
default_md = sha256
policy = p
unique_subject = no
[p]
commonName = supplied
[leaf]
basicConstraints = critical,CA:FALSE
keyUsage = critical,digitalSignature,keyEncipherment
extendedKeyUsage = serverAuth
subjectAltName = {san}
authorityInfoAccess = caIssuers;URI:{base}/aia/{issuer}.der
subjectKeyIdentifier = hash
authorityKeyIdentifier = keyid
""")
        openssl("req", "-newkey", "rsa:2048", "-nodes", "-keyout", path(name + ".key"), "-out", path(name + ".csr"),
                "-subj", "/CN=" + name)
        openssl("ca", "-batch", "-config", conf, "-cert", path(issuer + ".pem"), "-keyfile", path(issuer + ".key"),
                "-in", path(name + ".csr"), "-out", path(name + ".pem"), "-extensions", "leaf", "-notext",
                "-startdate", start, "-enddate", end)

    now = datetime.datetime.now(datetime.timezone.utc)
    stamp = "%Y%m%d%H%M%SZ"
    start = (now - datetime.timedelta(days=1)).strftime(stamp)
    end = (now + datetime.timedelta(days=2)).strftime(stamp)
    ca("Root")
    ca("Intermediate", "Root")
    ca("Stranger")  # a root nobody trusts
    ca("StrangerIntermediate", "Stranger")
    leaf("good", "Intermediate", "IP:127.0.0.1", start, end)
    leaf("stranger", "StrangerIntermediate", "IP:127.0.0.1", start, end)
    leaf("expired", "Intermediate", "IP:127.0.0.1", "20200101000000Z", "20200201000000Z")
    leaf("elsewhere", "Intermediate", "DNS:elsewhere.invalid", start, end)

    trust = {"SSL_CERT_FILE": path("Root.pem")}
    servers = {name: https_server(handler, path(name + ".pem"), path(name + ".key"))
               for name in ("good", "stranger", "expired", "elsewhere")}

    def url(name):
        return f"https://127.0.0.1:{servers[name].server_address[1]}/check"

    def loaded(name):
        return servers[name].server_address[1] in seen["ports"]

    def log(name):
        with open(os.path.join(scratch, name + ".log")) as f:
            return f.read()

    for name in ("stranger", "expired", "elsewhere"):
        run("aia-" + name, [f"go {url(name)}", "wait 6", "quit"], trust)
    run("aia-good", [f"go {url('good')}", "wait 4", "loaded", "expect-url /check", f"snap {scratch}/aia.png", "quit"],
        trust)
    check("a leaf sent without its intermediate loads once that is fetched and the chain verified",
          loaded("good") and "completed from its CA Issuers address and verified" in log("aia-good"))
    before, fetched = seen["ports"].count(servers["good"].server_address[1]), seen["aia"].count("Intermediate.der")
    run("aia-again", [f"go {url('good')}", "wait 4", "loaded", "quit"], trust)
    check("a new process uses the kept intermediate, not fetched again",
          seen["ports"].count(servers["good"].server_address[1]) > before
          and seen["aia"].count("Intermediate.der") == fetched)
    check("an intermediate from a root nobody trusts is fetched and refused",
          not loaded("stranger") and "StrangerIntermediate.der" in seen["aia"]
          and "does not verify" in log("aia-stranger"))
    check("an expired leaf is refused", not loaded("expired") and "does not verify" in log("aia-expired"))
    check("a leaf for another host is refused", not loaded("elsewhere") and "does not verify" in log("aia-elsewhere"))
    for s in servers.values():
        s.shutdown()


if __name__ == "__main__":
    sys.exit(main())
