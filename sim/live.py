"""Run the firmware live and drive it from a browser.

    python sim/live.py            then open http://localhost:8800
    python sim/live.py --stock    the original firmware from the master branch
"""
import argparse, json, os, queue, shutil, subprocess, sys, threading
from http.server import ThreadingHTTPServer, BaseHTTPRequestHandler
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
import simtest

PAGE = Path(__file__).parent / "live.html"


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

    def send(self, cmd):
        if self.last.get("asleep"):
            # The timer pad wakes the scale from deep sleep, which is a fresh boot.
            if cmd.split()[:2] in (["tap", "3"], ["down", "3"]):
                self.start()
            return
        with self.lock:
            if self.proc and self.proc.poll() is None:
                self.proc.stdin.write(cmd + "\n")
                self.proc.stdin.flush()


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
            self.sim.start(o.get("sps"), o.get("smb"))
        self.send_response(204)
        self.end_headers()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--stock", action="store_true")
    ap.add_argument("--port", type=int, default=8800)
    ap.add_argument("--work", default=os.environ.get("SIM_WORK", str(simtest.SIM / ".build")))
    a = ap.parse_args()
    work = Path(a.work)
    work.mkdir(parents=True, exist_ok=True)
    variant = "stock" if a.stock else "new"
    live = work / f"live_{variant}"
    live.mkdir(parents=True, exist_ok=True)
    # Run a copy so the tests can rebuild while the live scale is open.
    exe = Path(shutil.copy(simtest.build(variant, work), live / "wmbsim_live.exe"))
    sim = Sim(exe, live)
    sim.start()
    Handler.sim = sim
    srv = ThreadingHTTPServer(("127.0.0.1", a.port), Handler)
    srv.daemon_threads = True
    print(f"virtual scale ({variant} firmware) on http://localhost:{a.port}")
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        sim.stop()


if __name__ == "__main__":
    main()
