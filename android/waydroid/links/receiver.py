#!/usr/bin/env python3
"""Opens on the ztOS side the web links Android apps hand to "Open in ztOS".
Run as the desktop session user."""
import argparse
import hmac
from http.server import BaseHTTPRequestHandler, HTTPServer
import json
from pathlib import Path
import subprocess
import time
from urllib.parse import urlsplit

MAX_BODY = 8192


def link(data):
    if not isinstance(data, dict):
        raise ValueError("expected object")
    url = data.get("url")
    if not isinstance(url, str) or not 0 < len(url) <= 4096:
        raise ValueError("invalid url")
    if any(ord(c) < 0x21 or ord(c) == 0x7f for c in url):
        raise ValueError("control or space in url")
    parts = urlsplit(url)
    if parts.scheme.lower() not in ("http", "https") or not parts.hostname:
        raise ValueError("not a web link")
    return url


def forward(url):
    # argv only, and the url starts with http: no shell, no option parsing.
    subprocess.Popen(["xdg-open", url], stdin=subprocess.DEVNULL,
                     stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                     start_new_session=True)


class Handler(BaseHTTPRequestHandler):
    def setup(self):
        super().setup()
        self.connection.settimeout(5)

    def log_message(self, *_):
        pass  # links and credentials stay out of logs

    def do_POST(self):
        if self.path != "/open":
            self.send_error(404)
            return
        supplied = self.headers.get("Authorization", "")
        if not hmac.compare_digest(supplied, "Bearer " + self.server.token):
            self.send_error(403)
            return
        try:
            length = int(self.headers.get("Content-Length", "0"))
            if not 0 < length <= MAX_BODY or self.headers.get("Transfer-Encoding"):
                raise ValueError("invalid length")
            raw = self.rfile.read(length)
            if len(raw) != length:
                raise ValueError("short body")
            url = link(json.loads(raw))
        except (ValueError, UnicodeError):
            self.send_error(400)
            return
        now = time.monotonic()
        # one tap can start the same link several times in a row
        if url == self.server.last[0] and now - self.server.last[1] < 2:
            self.send_response(204)
            self.end_headers()
            return
        self.server.last = (url, now)
        try:
            forward(url)
        except OSError:
            self.send_error(503)
            return
        self.send_response(204)
        self.end_headers()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bind", default="192.168.240.1")
    parser.add_argument("--port", type=int, default=17893)
    parser.add_argument("--token-file", type=Path, required=True)
    args = parser.parse_args()
    if args.token_file.stat().st_mode & 0o077:
        parser.error("token file must be private (chmod 600)")
    token = args.token_file.read_text().strip()
    if len(token) < 32 or not token.isascii():
        parser.error("token needs at least 32 ASCII characters")
    server = HTTPServer((args.bind, args.port), Handler)
    server.token = token
    server.last = ("", 0.0)
    while True:
        server.handle_request()


if __name__ == "__main__":
    main()
