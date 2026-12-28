#!/usr/bin/env python3
"""Opens on the ztOS side the web links Android apps hand to "Open in ztOS",
and keeps in Downloads what they share to "Save to ztOS" (/save).
Run as the desktop session user."""
import argparse
import hmac
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import shutil
import subprocess
import threading
import time
from urllib.parse import parse_qs, urlsplit

MAX_BODY = 8192
MAX_FILE = 1024 * 1024 * 1024
KEEP_FREE = 256 * 1024 * 1024  # (what saving leaves on the disk, at least)
names_lock = threading.Lock()


def file_name(raw):
    """A name of the sender's, as one plain file name: never a path, a hidden
    file or one with control characters."""
    name = os.path.basename(raw.replace("\\", "/")).strip()
    name = "".join(c for c in name if ord(c) >= 0x20 and ord(c) != 0x7f)
    name = name.lstrip(".").strip() or "Shared file"
    while len(name.encode()) > 200:
        stem, dot, ext = name.rpartition(".")
        name = (stem[:-1] + dot + ext) if dot and len(ext) < 16 and stem else name[:-1]
    return name


def unique(folder, name):
    """"photo.jpg", or "photo (2).jpg" when that is taken"""
    stem, dot, ext = name.rpartition(".")
    if not dot or not stem:
        stem, dot, ext = name, "", ""
    for n in range(1, 1000):
        candidate = folder / (name if n == 1 else "%s (%d)%s%s" % (stem, n, dot, ext))
        if not os.path.lexists(candidate):
            return candidate
    raise OSError("no free name")


def notify(name, text, path=None):
    """Files' notice: tapping it opens the file in its app (the shell's
    notifyf), or Files when there is no file to open"""
    ctl = Path(os.environ.get("XDG_RUNTIME_DIR", "/run/user/%d" % os.getuid()), "ztmetro.ctl")
    title = name.replace("|", "/").replace("\n", " ")
    if path is not None and str(path).startswith("/") and not any(c in str(path) for c in "|\n"):
        line = "notifyf %s|Files|%s|%s\n" % (path, title, text)
    else:
        line = "notifyo ztfiles|Files|%s|%s\n" % (title, text)
    try:
        fd = os.open(ctl, os.O_WRONLY | os.O_NONBLOCK | os.O_NOFOLLOW | os.O_CLOEXEC)
        try:
            os.write(fd, line.encode())
        finally:
            os.close(fd)
    except OSError:
        pass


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
        target = urlsplit(self.path)
        if target.path not in ("/open", "/save"):
            self.send_error(404)
            return
        supplied = self.headers.get("Authorization", "")
        if not hmac.compare_digest(supplied, "Bearer " + self.server.token):
            self.send_error(403)
            return
        if target.path == "/save":
            self.save(parse_qs(target.query).get("name", [""])[0])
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


    def save(self, raw_name):
        try:
            length = int(self.headers.get("Content-Length", "-1"))
        except ValueError:
            length = -1
        if not 0 <= length <= MAX_FILE or self.headers.get("Transfer-Encoding"):
            self.send_error(400)
            return
        folder = self.server.downloads
        folder.mkdir(parents=True, exist_ok=True)
        if shutil.disk_usage(folder).free < length + KEEP_FREE:
            notify(file_name(raw_name), "Not saved: there is not enough space.")
            self.send_error(507)
            return
        name = file_name(raw_name)
        part = folder / (".%s.%d.part" % (name[:80], threading.get_ident()))
        try:
            with open(part, "xb") as out:
                left = length
                while left:
                    chunk = self.rfile.read(min(left, 1 << 20))
                    if not chunk:
                        raise OSError("short body")
                    out.write(chunk)
                    left -= len(chunk)
            with names_lock:
                final = unique(folder, name)
                os.link(part, final)  # (never over a file that is there)
            os.unlink(part)
        except OSError:
            try:
                part.unlink()
            except OSError:
                pass
            self.send_error(500)
            return
        notify(final.name, "Saved to Downloads.", final)
        self.send_response(204)
        self.end_headers()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bind", default="192.168.240.1")
    parser.add_argument("--port", type=int, default=17893)
    parser.add_argument("--token-file", type=Path, required=True)
    parser.add_argument("--downloads", type=Path, default=Path.home() / "Downloads")
    args = parser.parse_args()
    if args.token_file.stat().st_mode & 0o077:
        parser.error("token file must be private (chmod 600)")
    token = args.token_file.read_text().strip()
    if len(token) < 32 or not token.isascii():
        parser.error("token needs at least 32 ASCII characters")
    server = ThreadingHTTPServer((args.bind, args.port), Handler)
    server.daemon_threads = True
    server.token = token
    server.last = ("", 0.0)
    server.downloads = args.downloads
    server.serve_forever()


if __name__ == "__main__":
    main()
