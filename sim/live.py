"""Run the firmware live and drive it from a browser.

    python sim/live.py            then open http://localhost:8800
    python sim/live.py --stock    the original firmware from the master branch
    python sim/live.py --lan      reachable from a phone on the same WiFi, at this PC's address

The scale's own web pages are served on the next port up (8801), as the scale
would serve them over its hotspot; the firmware's web handlers answer the requests.
"""
import argparse, itertools, json, mimetypes, os, queue, shutil, subprocess, sys, threading
from urllib.parse import urlsplit
from http.server import ThreadingHTTPServer, BaseHTTPRequestHandler
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
import simtest

PAGE = Path(__file__).parent / "live.html"
DATA = Path(__file__).parent.parent / "data"
# Nothing outside the scale itself may load, as on its hotspot with no internet.
OFFLINE = "default-src 'self'; script-src 'self' 'unsafe-inline'; style-src 'self' 'unsafe-inline'; img-src 'self' data:"


class Sim:
    def __init__(self, exe, work):
        self.exe, self.work = exe, work
        self.nvs = work / "live_nvs.txt"
        self.fs = work / "live_fs"
        self.proc = None
        self.lock = threading.Lock()
        self.clients = []
        self.last = {}
        self.frame = None
        self.sps, self.smb = 10, False
        self.web = []
        self.sticky = {}
        self.replies = {}
        self.ids = itertools.count(1)

    def start(self, sps=None, smb=None):
        with self.lock:
            if sps is not None:
                self.sps = sps
            if smb is not None:
                self.smb = smb
            self.stop()
            self.fs.mkdir(parents=True, exist_ok=True)
            env = {**os.environ, "SIM_FS": str(self.fs)}
            args = [str(self.exe), "live", "--sps", str(self.sps), "--seed", "1",
                    "--nvs", str(self.nvs), "--smb", "1" if self.smb else "0"]
            self.proc = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                         text=True, bufsize=1, env=env)
            self.last = {"asleep": 0}
            threading.Thread(target=self.read, args=(self.proc,), daemon=True).start()
            # A restart is a fresh firmware boot, but the bench around it stays as it was.
            for cmd in [*self.sticky.values(), f"sse {len(self.web)}"]:
                self.proc.stdin.write(cmd + "\n")
            self.proc.stdin.flush()

    def stop(self):
        if self.proc and self.proc.poll() is None:
            try:
                self.proc.stdin.write("quit\n")
                self.proc.stdin.flush()
                self.proc.wait(2)
            except Exception:
                self.proc.kill()
        self.proc = None

    def read(self, proc):
        for line in proc.stdout:
            try:
                s = json.loads(line)
            except ValueError:
                continue
            if "sse" in s:
                for q in list(self.web):
                    q.put((s["sse"], s["data"]))
                continue
            if "http" in s:
                box = self.replies.pop(s["http"], None)
                if box:
                    box.put(s)
                continue
            if "frame" in s:
                self.frame = s["frame"]
            self.last = s
            self.publish(line.strip())
        if proc is self.proc and proc.wait() == 3:
            self.last = {"asleep": 1}
            self.publish(json.dumps(self.last))

    def publish(self, line):
        for q in list(self.clients):
            q.put(line)

    STICKY = {"machine_cfg", "barista", "battery", "ble", "router", "cup", "extra", "pour"}

    def send(self, cmd):
        word = cmd.split(" ", 1)[0]
        if word in self.STICKY:
            self.sticky[word] = cmd
        if self.last.get("asleep"):
            # The timer pad wakes the scale from deep sleep, which is a fresh boot.
            if cmd.split()[:2] in (["tap", "3"], ["down", "3"]):
                self.start()
            return
        with self.lock:
            if self.proc and self.proc.poll() is None:
                self.proc.stdin.write(cmd + "\n")
                self.proc.stdin.flush()


    def http(self, method, path, query, body):
        if self.last.get("asleep") or not self.proc:
            return None
        rid, box = next(self.ids), queue.Queue()
        self.replies[rid] = box
        q, b = (x.replace(" ", "+") or "-" for x in (query, body))
        self.send(f"http {rid} {method} {path} {q} {b}")
        try:
            return box.get(timeout=10)
        except queue.Empty:
            self.replies.pop(rid, None)
            return None

    def web_clients(self, delta, q):
        (self.web.append if delta > 0 else self.web.remove)(q)
        self.send(f"sse {len(self.web)}")


class ScaleHandler(BaseHTTPRequestHandler):
    """The scale's web server, as a phone on its hotspot sees it."""
    sim = None
    protocol_version = "HTTP/1.1"

    def log_message(self, *a):
        pass

    def reply(self, code, body=b"", ctype="text/plain", headers=()):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Content-Security-Policy", OFFLINE)
        for k, v in headers:
            self.send_header(k, v)
        self.end_headers()
        self.wfile.write(body)

    def file(self, path):
        f = (DATA / path.lstrip("/")).resolve()
        if f.is_dir():
            f = f / "index.html"
        if DATA.resolve() not in f.parents or not f.is_file():
            f = DATA / "index.html"
        ctype = mimetypes.guess_type(f.name)[0] or "application/octet-stream"
        self.reply(200, f.read_bytes(), ctype + ("; charset=utf-8" if ctype.startswith("text/") else ""))

    def handle_any(self, method):
        url = urlsplit(self.path)
        body = self.rfile.read(int(self.headers.get("Content-Length", 0) or 0)).decode() if method != "GET" else ""
        if url.path == "/events":
            return self.events()
        r = self.sim.http(method, url.path, url.query, body)
        if r is None:
            return self.reply(503, b"The virtual scale is asleep or restarting")
        if not r["handled"]:
            return self.file(url.path)
        if r["file"]:
            saved = (self.sim.fs / r["body"].lstrip("/")).resolve()   # a file the firmware wrote
            if self.sim.fs.resolve() in saved.parents and saved.is_file():
                return self.reply(200, saved.read_bytes(), "application/octet-stream",
                                  [("Content-Disposition", f"attachment; filename={saved.name}")])
            return self.file(r["body"])
        self.reply(r["code"], r["body"].encode(), r["type"] or "text/plain", r["headers"].items())

    def events(self):
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Cache-Control", "no-cache")
        self.send_header("Connection", "close")
        self.end_headers()
        q = queue.Queue()
        self.sim.web_clients(1, q)
        try:
            while True:
                try:
                    event, data = q.get(timeout=5)
                except queue.Empty:
                    continue
                self.wfile.write(f"event: {event}\ndata: {data}\n\n".encode())
                self.wfile.flush()
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
            pass
        finally:
            self.sim.web_clients(-1, q)
            self.close_connection = True

    def do_GET(self):
        self.handle_any("GET")

    def do_POST(self):
        self.handle_any("POST")

    def do_DELETE(self):
        self.handle_any("DELETE")


class Handler(BaseHTTPRequestHandler):
    sim = None

    def log_message(self, *a):
        pass

    def do_GET(self):
        if self.path == "/events":
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Cache-Control", "no-cache")
            self.end_headers()
            q = queue.Queue()
            self.sim.clients.append(q)
            try:
                first = dict(self.sim.last, frame=self.sim.frame, settings={"sps": self.sim.sps, "smb": self.sim.smb})
                self.wfile.write(f"data: {json.dumps(first)}\n\n".encode())
                while True:
                    self.wfile.write(f"data: {q.get()}\n\n".encode())
                    self.wfile.flush()
            except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
                pass
            finally:
                self.sim.clients.remove(q)
            return
        body = PAGE.read_bytes()
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_POST(self):
        data = self.rfile.read(int(self.headers.get("Content-Length", 0))).decode()
        if self.path == "/cmd":
            for line in data.splitlines():
                self.sim.send(line.strip())
        elif self.path == "/restart":
            o = json.loads(data or "{}")
            if o.get("forget"):
                self.sim.stop()
                self.sim.nvs.unlink(missing_ok=True)
                shutil.rmtree(self.sim.fs, ignore_errors=True)
            self.sim.start(o.get("sps"), o.get("smb"))
        self.send_response(204)
        self.end_headers()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--stock", action="store_true")
    ap.add_argument("--port", type=int, default=8800)
    ap.add_argument("--lan", action="store_true")
    ap.add_argument("--work", default=os.environ.get("SIM_WORK", str(simtest.SIM / ".build")))
    a = ap.parse_args()
    work = Path(a.work)
    work.mkdir(parents=True, exist_ok=True)
    variant = "stock" if a.stock else "new"
    live = work / f"live_{variant}"
    live.mkdir(parents=True, exist_ok=True)
    # Run a copy so the tests can rebuild while the live scale is open.
    exe = Path(shutil.copy(simtest.build(variant, work, False)[0], live / "wmbsim_live.exe"))
    sim = Sim(exe, live)
    sim.start()
    Handler.sim = sim
    host = "0.0.0.0" if a.lan else "127.0.0.1"
    srv = ThreadingHTTPServer((host, a.port), Handler)
    srv.daemon_threads = True
    print(f"virtual scale ({variant} firmware) on http://localhost:{a.port}")
    if not a.stock:
        ScaleHandler.sim = sim
        web = ThreadingHTTPServer((host, a.port + 1), ScaleHandler)
        web.daemon_threads = True
        threading.Thread(target=web.serve_forever, daemon=True).start()
        print(f"its web pages on http://localhost:{a.port + 1}")
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        sim.stop()


if __name__ == "__main__":
    main()
