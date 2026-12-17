#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""APEX map server: serves locally rendered offline map packs to T-Decks on the LAN.

  GET /manifest.json                      the packs: parts (bbox + zooms), tile counts, bytes, checksum
  GET /tiles/<pack>/<z>/<x>/<y>.png       one tile of a pack (what the T-Deck auto-sync downloads)
  GET /<z>/<x>/<y>.png | .jpg             any pack's tile, for the map's on-demand fetch (JPEG re-encoded)
  GET /packs/<pack>-sd-pack.zip           the whole pack for copying to an SD card from a PC
  GET /catalog.txt                        0.4 regions: id|level|name|w,s,e,n|zmin|zmax|tiles|bytes|built
  GET /packs/<id>.pmtiles                 0.4 region file (HTTP Range: downloads resume)
  GET /                                   a short help page

Read-only, no upstream fetching: a tile that is not in a pack is a 404.
  python3 map_server.py --packs ~/apex-maps/packs --regions ~/apex-maps/packs-v4 --port 8097
"""
import argparse, hashlib, html, io, json, os, re, sys, threading
from http.server import ThreadingHTTPServer, BaseHTTPRequestHandler

try:
    from PIL import Image
except ImportError:  # JPEG re-encoding is optional
    Image = None

TILE_RE = re.compile(r"^/tiles/([a-z0-9-]+)/(\d{1,2})/(\d{1,7})/(\d{1,7})\.png$")
ANY_RE = re.compile(r"^/(?:opentopo/)?(\d{1,2})/(\d{1,7})/(\d{1,7})\.(png|jpg)$")
ZIP_RE = re.compile(r"^/packs/([a-z0-9-]+)-sd-pack\.zip$")
PMT_RE = re.compile(r"^/packs/([a-z0-9][a-z0-9-]{0,38})\.pmtiles$")
RANGE_RE = re.compile(r"^bytes=(\d*)-(\d*)$")


def catalog_rank(level):
    """Order of a level in catalog.txt (see Regions.catalog)."""
    return {"overview": 0, "country": 0, "state": 1, "county": 2, "city": 3}.get(level, 4)


def reorder_catalog(text):
    """The same lines in catalog order: '# ' header lines, regions by catalog_rank then name, then
    the #sha256 lines in that same region order. Nothing added or removed."""
    lines = [l for l in text.splitlines() if l.strip()]
    head = [l for l in lines if l.startswith("#") and not l.startswith("#sha256|")]
    regs = [l for l in lines if not l.startswith("#")]
    sums = {l.split("|")[1]: l for l in lines if l.startswith("#sha256|")}
    regs.sort(key=lambda l: (catalog_rank(l.split("|")[1]), l.split("|")[2]))
    tail = [sums.pop(l.split("|")[0]) for l in regs if l.split("|")[0] in sums] + sorted(sums.values())
    return "\n".join(head + regs + tail) + "\n"


if __name__ == "__main__" and len(sys.argv) == 3 and sys.argv[1] == "--reorder":
    sys.stdout.write(reorder_catalog(open(sys.argv[2], encoding="utf-8").read()))
    sys.exit(0)


class Regions:
    """0.4: one PMTiles file per region (<id>.pmtiles + <id>.json from render_catalog.py)."""

    def __init__(self, root):
        self.root = root

    def list(self):
        out = []
        if not self.root or not os.path.isdir(self.root):
            return out
        for f in sorted(os.listdir(self.root)):
            if not f.endswith(".json") or f == "index.json":
                continue
            try:
                m = json.load(open(os.path.join(self.root, f)))
            except (OSError, ValueError):
                continue
            pm = os.path.join(self.root, m.get("file", ""))
            if not m.get("file") or not os.path.isfile(pm) or os.path.getsize(pm) != m.get("bytes"):
                continue  # still rendering, or stale metadata
            out.append(m)
        order = {"city": 0, "county": 1, "state": 2, "country": 3}
        out.sort(key=lambda m: (order.get(m["level"], 9), m["name"]))
        return out

    def sha256(self, m):
        """SHA-256 of a region file, cached in <id>.sha256 ("<hex> <size> <mtime_ns>")."""
        pm = os.path.join(self.root, m["file"])
        st = os.stat(pm)
        cache = os.path.join(self.root, m["id"] + ".sha256")
        try:
            hx, size, mt = open(cache).read().split()
            if int(size) == st.st_size and int(mt) == st.st_mtime_ns and len(hx) == 64:
                return hx
        except (OSError, ValueError):
            pass
        h = hashlib.sha256()
        with open(pm, "rb") as f:
            for b in iter(lambda: f.read(1 << 20), b""):
                h.update(b)
        hx = h.hexdigest()
        with open(cache + ".tmp", "w") as f:
            f.write("%s %d %d\n" % (hx, st.st_size, st.st_mtime_ns))
        os.replace(cache + ".tmp", cache)
        return hx

    def catalog(self):
        # Region lines, then one "#sha256|<id>|<hex>" line per region. The '#' keeps them invisible to
        # 0.4.x firmware (it skips comment lines and needs exactly 9 fields per region line); the web
        # installer and newer firmware read them to verify a file.
        lines = ["# APEX Mesh OS regions: id|level|name|w,s,e,n|zmin|zmax|tiles|bytes|built"]
        sums = []
        # 0.4.8: overview and states first, then counties, then cities. 0.4.7 keeps only the first 128
        # regions it reads (and reads at most ~15 s), so the widest areas must come first.
        for m in sorted(self.list(), key=lambda m: (catalog_rank(m["level"]), m["name"])):
            w, s_, e, n = m["bbox"]
            name = m["name"].replace("|", "/")[:43]
            lines.append("%s|%s|%s|%.3f,%.3f,%.3f,%.3f|%d|%d|%d|%d|%s" % (
                m["id"], m["level"], name, w, s_, e, n, m["zmin"], m["zmax"], m["tiles"], m["bytes"], m["built"][:10]))
            sums.append("#sha256|%s|%s" % (m["id"], self.sha256(m)))
        return ("\n".join(lines + sums) + "\n").encode()

    def path(self, rid):
        p = os.path.join(self.root or "", rid + ".pmtiles")
        return p if self.root and os.path.isfile(p) else None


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
    regions = None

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

    def send_file_range(self, p, name):
        """A whole file, or one byte range of it (206), so an interrupted download resumes."""
        if not p:
            return self.send(404, b"no such region\n", "text/plain")
        size = os.path.getsize(p)
        start, end, code = 0, size - 1, 200
        rh = self.headers.get("Range")
        if rh:
            r = RANGE_RE.match(rh.strip())
            if not r or (not r.group(1) and not r.group(2)):
                return self.send(416, b"bad range\n", "text/plain", {"Content-Range": "bytes */%d" % size})
            if r.group(1):
                start = int(r.group(1))
                end = min(int(r.group(2)), size - 1) if r.group(2) else size - 1
            else:  # suffix: the last N bytes
                start = max(0, size - int(r.group(2)))
            if start >= size or start > end:
                return self.send(416, b"range not satisfiable\n", "text/plain", {"Content-Range": "bytes */%d" % size})
            code = 206
        self.send_response(code)
        self.send_header("Content-Type", "application/vnd.pmtiles")
        self.send_header("Content-Length", str(end - start + 1))
        self.send_header("Accept-Ranges", "bytes")
        self.send_header("Content-Disposition", "attachment; filename=%s" % name)
        if code == 206:
            self.send_header("Content-Range", "bytes %d-%d/%d" % (start, end, size))
        self.end_headers()
        if self.command == "HEAD":
            return
        left = end - start + 1
        try:
            with open(p, "rb") as f:
                f.seek(start)
                while left > 0:
                    chunk = f.read(min(left, 1 << 20))
                    if not chunk:
                        break
                    self.wfile.write(chunk)
                    left -= len(chunk)
        except (BrokenPipeError, ConnectionResetError):
            pass  # the device went away; it resumes with a Range next time

    def do_HEAD(self):
        self.do_GET()

    def do_GET(self):
        path = self.path.split("?", 1)[0]
        if path == "/catalog.txt":
            return self.send(200, self.regions.catalog(), "text/plain; charset=utf-8")
        m = PMT_RE.match(path)
        if m:
            return self.send_file_range(self.regions.path(m.group(1)), m.group(1) + ".pmtiles")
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
            regs = "".join(
                "<tr><td>%s</td><td>%s</td><td>z%d-%d</td><td>%d</td><td><a href=\"/packs/%s\">%.0f MB</a></td></tr>" % (
                    html.escape(r["level"]), html.escape(r["name"]), r["zmin"], r["zmax"], r["tiles"],
                    html.escape(r["file"]), r["bytes"] / 1e6) for r in self.regions.list())
            body = body.replace(b"<p>Map data", (
                "<h3>Regions (0.4)</h3><p>On the T-Deck: Settings &gt; APEX &gt; Offline maps. From a PC: copy "
                "<code>&lt;id&gt;.pmtiles</code> to <code>MAPS/&lt;id&gt;/&lt;id&gt;.pmtiles</code> on the card.</p>"
                "<table><tr><th>level</th><th>region</th><th>zoom</th><th>tiles</th><th>file</th></tr>%s</table>"
                "<p>Map data" % regs).encode(), 1)
            return self.send(200, body, "text/html; charset=utf-8")
        self.send(404, b"not found\n", "text/plain")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--packs", default=os.path.expanduser("~/apex-maps/packs"))
    ap.add_argument("--regions", default=os.path.expanduser("~/apex-maps/packs-v4"))
    ap.add_argument("--bind", default="0.0.0.0")
    ap.add_argument("--port", type=int, default=8097)
    a = ap.parse_args()
    H.packs = Packs(a.packs)
    H.regions = Regions(a.regions)
    srv = ThreadingHTTPServer((a.bind, a.port), H)
    srv.daemon_threads = True
    print("apex map server on %s:%d, packs in %s" % (a.bind, a.port, a.packs), flush=True)
    srv.serve_forever()


if __name__ == "__main__":
    main()
