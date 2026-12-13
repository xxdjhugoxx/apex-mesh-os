#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""APEX map server: serves locally rendered offline map packs to T-Decks on the LAN.

  GET /manifest.json                      the packs: parts (bbox + zooms), tile counts, bytes, checksum
  GET /tiles/<pack>/<z>/<x>/<y>.png       one tile of a pack (what the T-Deck auto-sync downloads)
  GET /<z>/<x>/<y>.png | .jpg             any pack's tile, for the map's on-demand fetch (JPEG re-encoded)
  GET /packs/<pack>-sd-pack.zip           the whole pack for copying to an SD card from a PC
  GET /                                   a short help page

Read-only, no upstream fetching: a tile that is not in a pack is a 404.
  python3 map_server.py --packs ~/apex-maps/packs --port 8097
"""
import argparse, html, io, json, os, re, threading
from http.server import ThreadingHTTPServer, BaseHTTPRequestHandler

try:
    from PIL import Image
except ImportError:  # JPEG re-encoding is optional
    Image = None

TILE_RE = re.compile(r"^/tiles/([a-z0-9-]+)/(\d{1,2})/(\d{1,7})/(\d{1,7})\.png$")
ANY_RE = re.compile(r"^/(?:opentopo/)?(\d{1,2})/(\d{1,7})/(\d{1,7})\.(png|jpg)$")
ZIP_RE = re.compile(r"^/packs/([a-z0-9-]+)-sd-pack\.zip$")


class Packs:
    def __init__(self, root):
        self.root = root
        self.lock = threading.Lock()
        self.cache = None
        self.mtime = 0

    def manifest(self):
        with self.lock:
            packs = []
            for d in sorted(os.listdir(self.root)) if os.path.isdir(self.root) else []:
                p = os.path.join(self.root, d, "MAPS", "osm", "apex-pack.json")
                if os.path.exists(p):
                    m = json.load(open(p))
                    m["zip"] = "/packs/%s-sd-pack.zip" % d if os.path.exists(os.path.join(self.root, d + "-sd-pack.zip")) else None
                    if m["zip"]:
                        m["zip_bytes"] = os.path.getsize(os.path.join(self.root, d + "-sd-pack.zip"))
                    packs.append(m)
            return {"server": "apex-map-server/1", "tile_url": "/tiles/{pack}/{z}/{x}/{y}.png", "packs": packs}

    def tile(self, pack, z, x, y):
        p = os.path.join(self.root, pack, "MAPS", "osm", str(z), str(x), "%d.png" % y)
        return p if os.path.exists(p) else None

    def any_tile(self, z, x, y):
        for d in sorted(os.listdir(self.root)):
            p = self.tile(d, z, x, y)
            if p:
                return p
        return None


class H(BaseHTTPRequestHandler):
    server_version = "apex-map-server/1"
    packs = None

    def log_message(self, fmt, *args):
        if os.environ.get("APEX_MAPS_LOG"):
            super().log_message(fmt, *args)

    def send(self, code, body, ctype="application/octet-stream", extra=None):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "max-age=86400" if code == 200 and ctype.startswith("image/") else "no-store")
        for k, v in (extra or {}).items():
            self.send_header(k, v)
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(body)

    def do_HEAD(self):
        self.do_GET()

    def do_GET(self):
        path = self.path.split("?", 1)[0]
        if path == "/manifest.json":
            return self.send(200, json.dumps(self.packs.manifest(), indent=1).encode(), "application/json")
        m = TILE_RE.match(path)
        if m:
            p = self.packs.tile(m.group(1), int(m.group(2)), int(m.group(3)), int(m.group(4)))
            return self.send(200, open(p, "rb").read(), "image/png") if p else self.send(404, b"no such tile\n", "text/plain")
        m = ANY_RE.match(path)
        if m:
            p = self.packs.any_tile(int(m.group(1)), int(m.group(2)), int(m.group(3)))
            if not p:
                return self.send(404, b"no such tile\n", "text/plain")
            data = open(p, "rb").read()
            if m.group(4) == "png":
                return self.send(200, data, "image/png")
            if Image is None:
                return self.send(404, b"no jpeg encoder\n", "text/plain")
            b = io.BytesIO()
            Image.open(io.BytesIO(data)).convert("RGB").save(b, "JPEG", quality=82)
            return self.send(200, b.getvalue(), "image/jpeg")
        m = ZIP_RE.match(path)
        if m:
            zp = os.path.join(self.packs.root, m.group(1) + "-sd-pack.zip")
            if not os.path.exists(zp):
                return self.send(404, b"no zip for this pack\n", "text/plain")
            size = os.path.getsize(zp)
            self.send_response(200)
            self.send_header("Content-Type", "application/zip")
            self.send_header("Content-Length", str(size))
            self.send_header("Content-Disposition", "attachment; filename=%s-sd-pack.zip" % m.group(1))
            self.end_headers()
            if self.command != "HEAD":
                with open(zp, "rb") as f:
                    while True:
                        chunk = f.read(1 << 20)
                        if not chunk:
                            break
                        self.wfile.write(chunk)
            return
        if path in ("/", "/index.html"):
            man = self.packs.manifest()
            rows = "".join(
                "<tr><td>%s</td><td>%s</td><td>%d</td><td>%.0f MB</td><td>%s</td></tr>" % (
                    html.escape(p["id"]), html.escape(p["name"]), p["tiles"], p["bytes"] / 1e6,
                    '<a href="%s">zip (%.0f MB)</a>' % (p["zip"], p.get("zip_bytes", 0) / 1e6) if p.get("zip") else "-")
                for p in man["packs"])
            body = ("<!doctype html><meta charset=utf-8><title>APEX map server</title>"
                    "<style>body{font:15px sans-serif;margin:2em;background:#03070d;color:#dfe8f0}"
                    "td,th{padding:4px 10px;border-bottom:1px solid #234}a{color:#22d3ee}</style>"
                    "<h2>APEX map server</h2><p>Offline map packs for APEX Mesh OS. On the T-Deck: Settings &gt; Device &gt; "
                    "Maps (offline). From a PC: unzip a pack to the root of the microSD card (FAT32), so it has "
                    "<code>MAPS/osm/{z}/{x}/{y}.png</code>.</p><table><tr><th>pack</th><th>name</th><th>tiles</th>"
                    "<th>size</th><th>SD copy</th></tr>%s</table><p>Map data &copy; OpenStreetMap contributors (ODbL). "
                    "Style &copy; OpenMapTiles.</p>" % rows).encode()
            return self.send(200, body, "text/html; charset=utf-8")
        self.send(404, b"not found\n", "text/plain")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--packs", default=os.path.expanduser("~/apex-maps/packs"))
    ap.add_argument("--bind", default="0.0.0.0")
    ap.add_argument("--port", type=int, default=8097)
    a = ap.parse_args()
    H.packs = Packs(a.packs)
    srv = ThreadingHTTPServer((a.bind, a.port), H)
    srv.daemon_threads = True
    print("apex map server on %s:%d, packs in %s" % (a.bind, a.port, a.packs), flush=True)
    srv.serve_forever()


if __name__ == "__main__":
    main()
