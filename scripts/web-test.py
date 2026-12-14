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

import datetime
import gzip
import http.server
import os
import shutil
import ssl
import struct
import subprocess
import sys
import threading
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


def program(name, creator):
    # CODE 1: moveq #0,d0; rts
    rsrc = resource_fork([(b"CODE", 1, b"\x70\x00\x4e\x75"), (b"vers", 1, b"\x01\x00\x80\x00")])
    return binhex(name, b"APPL", creator, b"", rsrc)


PAGE = """<!DOCTYPE html><html><head><title>Test Garden</title></head><body>
<h1>Test Garden</h1>
<p><a id=prog href="/files/Web%20Test.hqx">Web Test (BinHex)</a></p>
<p><a id=gz href="/files/Web%20Gz.hqx.gz">Web Gz (BinHex, gzipped)</a></p>
<p><a id=pdf href="/files/Manual.pdf">Manual (PDF)</a></p>
</body></html>"""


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
    seen = {"check": [], "ports": [], "aia": []}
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

        def do_GET(self):
            path = urllib.parse.unquote(urllib.parse.urlparse(self.path).path)
            if path == "/":
                return self.send(PAGE.encode(), "text/html; charset=utf-8")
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
