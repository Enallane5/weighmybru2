#!/usr/bin/env python3
"""Build the firmware for the PC and run the simulator tests.

    python sim/simtest.py                 # current tree
    python sim/simtest.py --variant stock # original firmware from the master branch
    python sim/simtest.py --only flow_step --trace

Needs a C++17 compiler: g++/clang++ on PATH, or `pip install ziglang`.
"""
import argparse, json, os, shutil, subprocess, sys, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SIM = ROOT / "sim"
SKIP = {"WebServer.cpp", "BluetoothScale.cpp", "WiFiManager.cpp"}
SEEDS = [1, 2, 3]
RATES = [10, 80]


def compiler():
    for c in ("g++", "clang++"):
        if shutil.which(c):
            return [c]
    try:
        import ziglang  # noqa: F401
        return [sys.executable, "-m", "ziglang", "c++"]
    except ImportError:
        sys.exit("no C++ compiler: install g++ or run `pip install ziglang`")


def gfx_dir():
    for p in [os.environ.get("GFX_DIR"), *ROOT.glob(".pio/libdeps/*/Adafruit GFX Library"), SIM / ".gfx"]:
        if p and Path(p, "Adafruit_GFX.cpp").exists():
            return Path(p)
    subprocess.run(["git", "clone", "-q", "--depth", "1", "--branch", "1.11.9",
                    "https://github.com/adafruit/Adafruit-GFX-Library", str(SIM / ".gfx")], check=True)
    return SIM / ".gfx"


def sources(variant, work):
    if variant == "stock":
        tree = work / "stock"
        if tree.exists():
            shutil.rmtree(tree)
        tree.mkdir(parents=True)
        tar = subprocess.run(["git", "-C", str(ROOT), "archive", "master", "src", "include"],
                             check=True, capture_output=True).stdout
        subprocess.run(["tar", "-x", "-C", str(tree)], input=tar, check=True)
        return tree
    return ROOT


def build(variant, work):
    tree = sources(variant, work)
    gfx = gfx_dir()
    exe = work / f"wmbsim_{variant}.exe"
    # Headers are copied so the Bluetooth stub replaces the NimBLE one, even for includes from include/.
    hdr = work / f"include_{variant}"
    shutil.rmtree(hdr, ignore_errors=True)
    shutil.copytree(tree / "include", hdr)
    shutil.copy(SIM / "stubs" / "BluetoothScale.h", hdr / "BluetoothScale.h")
    skip = SKIP if variant == "stock" else SKIP - {"WebServer.cpp"}
    srcs = [p for p in (tree / "src").glob("*.cpp") if p.name not in skip]
    if variant != "stock":
        srcs.append(SIM / "web.cpp")
    srcs += [SIM / "world.cpp", SIM / "run.cpp", SIM / f"adapter_{variant}.cpp",
             SIM / "stubs" / "wifi_stubs.cpp", gfx / "Adafruit_GFX.cpp"]
    inc = [SIM / "hal", hdr, gfx, SIM]
    cmd = compiler() + ["-std=gnu++17", "-O2", "-w", "-Wno-nullability-completeness", "-DARDUINO=10819",
                        "-DBOARD_SUPERMINI", "-DSIM", "-DWEIGHMYBRU_BUILD_NUMBER=1", '-DWEIGHMYBRU_COMMIT_HASH="sim"']
    cmd += [f"-I{p}" for p in inc] + [str(s) for s in srcs] + ["-o", str(exe)]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"build failed for {variant}:\n{r.stderr[-6000:]}")
    return exe


def run_one(exe, test, sps, seed, work, trace=False, frames=None):
    fsdir = Path(tempfile.mkdtemp(dir=work, prefix="fs_"))
    args = [str(exe), test, "--sps", str(sps), "--seed", str(seed)]
    if trace:
        args += ["--trace", str(work / f"trace_{exe.stem}_{test}_{sps}_{seed}.csv")]
    if frames:
        args += ["--frames", str(frames)]
    r = subprocess.run(args, capture_output=True, text=True, env={**os.environ, "SIM_FS": str(fsdir)}, timeout=900)
    shutil.rmtree(fsdir, ignore_errors=True)
    line = (r.stdout.strip().splitlines() or ["{}"])[-1]
    try:
        return json.loads(line)
    except json.JSONDecodeError:
        return {"test": test, "sps": sps, "seed": seed, "pass": False, "notes": (r.stderr or r.stdout)[-300:]}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--variant", default="new", choices=["new", "stock"])
    ap.add_argument("--only", nargs="*")
    ap.add_argument("--trace", action="store_true")
    ap.add_argument("--frames")
    ap.add_argument("--work", default=os.environ.get("SIM_WORK", str(SIM / ".build")))
    ap.add_argument("--json")
    a = ap.parse_args()
    work = Path(a.work)
    work.mkdir(parents=True, exist_ok=True)
    exe = build(a.variant, work)
    names = subprocess.run([str(exe), "list"], capture_output=True, text=True).stdout.split()
    if a.only:
        names = [n for n in names if n in a.only]
    results = []
    for n in names:
        for sps in RATES:
            for seed in SEEDS:
                res = run_one(exe, n, sps, seed, work, a.trace, a.frames)
                results.append(res)
                mark = "ok  " if res.get("pass") else "FAIL"
                extra = {k: v for k, v in res.items() if k not in ("test", "sps", "seed", "pass", "notes")}
                print(f"{mark} {n:16} {sps:>2}/s seed {seed}  {res.get('notes','')}{json.dumps(extra)}")
    failed = [r for r in results if not r.get("pass")]
    print(f"\n{len(results) - len(failed)}/{len(results)} passed ({a.variant})")
    if a.json:
        Path(a.json).write_text(json.dumps(results, indent=1))
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
