"""A web server for SDKFetch's run (scripts/sdk-samples.sh): Python's
http.server serving a folder on 127.0.0.1, plus two paths of its own:

    /redirect/NAME   302 to /NAME
    /chunked/NAME    NAME's bytes with Transfer-Encoding: chunked (HTTP/1.1)

usage: python3 -I sdk-fetch-server.py FOLDER PORTFILE
Listens on a free port and writes the port to PORTFILE.
"""

import functools
import http.server
import os
import socketserver
import sys


class Handler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, format, *args):
        sys.stderr.write("server: " + (format % args) + "\n")

    def do_GET(self):
        if self.path.startswith("/redirect/"):
            self.send_response(302)
            self.send_header("Location", "/" + self.path[len("/redirect/"):])
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        if self.path.startswith("/chunked/"):
            name = os.path.basename(self.path[len("/chunked/"):])
            with open(os.path.join(self.directory, name), "rb") as f:
                data = f.read()
            self.protocol_version = "HTTP/1.1"
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Transfer-Encoding", "chunked")
            self.send_header("Connection", "close")
            self.end_headers()
            size, at = 1, 0
            while at < len(data):  # chunks of growing sizes
                piece = data[at:at + size]
                self.wfile.write(b"%x\r\n%s\r\n" % (len(piece), piece))
                at += len(piece)
                size = size * 3 + 7
            self.wfile.write(b"0\r\n\r\n")
            self.close_connection = True
            return
        super().do_GET()


class Server(http.server.ThreadingHTTPServer):
    # Without http.server's look-up of the host's own name, which can take
    # long seconds.
    def server_bind(self):
        socketserver.TCPServer.server_bind(self)
        self.server_name, self.server_port = "127.0.0.1", self.server_address[1]


def main():
    folder, portfile = sys.argv[1], sys.argv[2]
    handler = functools.partial(Handler, directory=folder)
    server = Server(("127.0.0.1", 0), handler)
    with open(portfile, "w") as f:
        f.write(str(server.server_address[1]))
    server.serve_forever()


main()
