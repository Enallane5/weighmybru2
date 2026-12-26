#!/usr/bin/env python3
"""Build the firmware for the PC and run the simulator tests.

    python sim/simtest.py                    # current tree, development seeds
    python sim/simtest.py --variant stock    # the original upstream firmware, pinned below
    python sim/simtest.py --variant audited  # the fork as it was audited, to show the regression tests catch it
    python sim/simtest.py --holdout          # seeds the thresholds were never tuned on
    python sim/simtest.py --only flow_step --trace
    python sim/simtest.py --sanitize         # undefined behaviour traps instead of passing silently

Needs a C++17 compiler: g++/clang++ on PATH, or `pip install ziglang`.
"""
import argparse, hashlib, json, os, re, shutil, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SIM = ROOT / "sim"
# The upstream commit this fork started from. Never a branch name: branches move.
STOCK = "f1f3ab78156534528a8625b7e6510d96633f7a36"
# The fork as it stood when it was audited, with the jitter work committed on top.
AUDITED = "07274b138cb94aadc7fe11c26919bdc83e556866"
PINNED = {"stock": STOCK, "audited": AUDITED}
SKIP = {"WebServer.cpp", "BluetoothScale.cpp"}
SEEDS = [1, 2, 3]
HOLDOUT = [101, 102, 103, 104, 105]
RATES = [10, 80]
WARN = ["-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-missing-field-initializers"]
QUIET = ["-Wno-date-time", "-Wno-inconsistent-missing-override"]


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


def git(*args):
    return subprocess.run(["git", "-C", str(ROOT), *args], capture_output=True, text=True).stdout.strip()


def describe(variant):
    if variant in PINNED:
        return PINNED[variant]
    dirty = git("status", "--porcelain", "--", "src", "include", "sim", "data")
    return git("rev-parse", "HEAD") + ("+uncommitted" if dirty else "")


def sources(variant, work):
    if variant in PINNED:
        sha = PINNED[variant]
        tree = work / variant
        stamp = tree / ".sha"
        if stamp.exists() and stamp.read_text() == sha:
            return tree
        shutil.rmtree(tree, ignore_errors=True)
        tree.mkdir(parents=True)
        tar = subprocess.run(["git", "-C", str(ROOT), "archive", sha, "src", "include"],
                             check=True, capture_output=True).stdout
        subprocess.run(["tar", "-x", "-C", str(tree)], input=tar, check=True)
        stamp.write_text(sha)
        return tree
    return ROOT


def build(variant, work, sanitize):
    tree = sources(variant, work)
    gfx = gfx_dir()
    tag = variant + ("_san" if sanitize else "")
    exe = work / f"wmbsim_{tag}.exe"
    # Headers are copied so the Bluetooth stub replaces the NimBLE one, even for includes from include/.
    hdr = work / f"include_{variant}"
    shutil.rmtree(hdr, ignore_errors=True)
    shutil.copytree(tree / "include", hdr)
    shutil.copy(SIM / "stubs" / "BluetoothScale.h", hdr / "BluetoothScale.h")
    skip = SKIP if variant == "stock" else SKIP - {"WebServer.cpp"}
    firmware = [p for p in sorted((tree / "src").glob("*.cpp")) if p.name not in skip]
    bench = [SIM / "world.cpp", SIM / "run.cpp", SIM / "wifi_model.cpp", SIM / f"adapter_{variant}.cpp"]
    if variant != "stock":
        bench += [SIM / "web.cpp"]
    if variant == "new":
        bench += sorted((SIM / "bench").glob("*.cpp"))
    inc = [SIM / "hal", hdr, gfx, SIM]
    base = compiler() + ["-std=gnu++17", "-O2", "-g0", "-Wno-nullability-completeness", *QUIET, "-DARDUINO=10819",
                         "-DBOARD_SUPERMINI", "-DSIM", "-DWEIGHMYBRU_BUILD_NUMBER=1",
                         '-DWEIGHMYBRU_COMMIT_HASH="sim"'] + [f"-I{p}" for p in inc]
    if sanitize:
        base += ["-fsanitize=undefined", "-fsanitize-trap=undefined", "-fno-sanitize=vptr"]
    objdir = work / f"obj_{tag}"
    objdir.mkdir(parents=True, exist_ok=True)
    headers = b"".join(p.read_bytes() for d in (hdr, SIM / "hal", SIM, SIM / "bench") if d.exists()
                       for p in sorted(d.glob("*.h")))
    hdr_hash = hashlib.sha1(headers).hexdigest()

    def one(src, warn):
        flags = base + (WARN if warn else ["-w"])
        key = hashlib.sha1(src.read_bytes() + hdr_hash.encode() + " ".join(flags).encode()).hexdigest()[:16]
        obj = objdir / f"{src.stem}_{key}.o"
        log = obj.with_suffix(".log")
        if obj.exists():
            return obj, log.read_text() if log.exists() else ""
        r = subprocess.run(flags + ["-c", str(src), "-o", str(obj)], capture_output=True, text=True)
        if r.returncode:
            sys.exit(f"build failed for {variant} in {src.name}:\n{r.stderr[-6000:]}")
        log.write_text(r.stderr)
        return obj, r.stderr

    jobs = [(s, True) for s in firmware] + [(s, False) for s in bench] + [(gfx / "Adafruit_GFX.cpp", False)]
    with ThreadPoolExecutor(os.cpu_count() or 4) as pool:
        done = list(pool.map(lambda j: one(*j), jobs))
    warnings = []
    for (src, warn), (_, err) in zip(jobs, done):
        if warn:
            own = (str(tree / "src"), str(hdr))
            warnings += [ln.strip() for ln in err.splitlines()
                         if "warning:" in ln and ln.replace("/", "\\").startswith(tuple(o.replace("/", "\\") for o in own))]
    r = subprocess.run(base + [str(o) for o, _ in done] + ["-o", str(exe)], capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"link failed for {variant}:\n{r.stderr[-6000:]}")
    return exe, sorted(set(warnings))


def run_one(exe, test, sps, seed, work, trace=False, frames=None):
    fsdir = Path(tempfile.mkdtemp(dir=work, prefix="fs_"))
    args = [str(exe), test, "--sps", str(sps), "--seed", str(seed)]
    if trace:
        args += ["--trace", str(work / f"trace_{exe.stem}_{test}_{sps}_{seed}.csv")]
    if frames:
        args += ["--frames", str(frames)]
    try:
        r = subprocess.run(args, capture_output=True, text=True, env={**os.environ, "SIM_FS": str(fsdir)}, timeout=900)
        code, out, err = r.returncode, r.stdout, r.stderr
    except subprocess.TimeoutExpired:
        code, out, err = -1, "", "timed out"
    shutil.rmtree(fsdir, ignore_errors=True)
    line = (out.strip().splitlines() or ["{}"])[-1]
    try:
        res = json.loads(line)
    except json.JSONDecodeError:
        return {"test": test, "sps": sps, "seed": seed, "pass": False,
                "notes": f"exit {code}, no result: {(err or out)[-300:]}"}
    # A result line that disagrees with the exit code means the run went wrong after reporting.
    if bool(res.get("pass")) != (code == 0):
        res["pass"] = False
        res["notes"] = res.get("notes", "") + f"exit code {code} disagrees with the result; "
    return res


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--variant", default="new", choices=["new", "audited", "stock"])
    ap.add_argument("--only", nargs="*")
    ap.add_argument("--seeds", nargs="*", type=int)
    ap.add_argument("--holdout", action="store_true", help="the holdout seeds instead of the development ones")
    ap.add_argument("--rates", nargs="*", type=int)
    ap.add_argument("--sanitize", action="store_true")
    ap.add_argument("--trace", action="store_true")
    ap.add_argument("--frames")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    ap.add_argument("--work", default=os.environ.get("SIM_WORK", str(SIM / ".build")))
    ap.add_argument("--json")
    a = ap.parse_args()
    work = Path(a.work)
    work.mkdir(parents=True, exist_ok=True)
    exe, warnings = build(a.variant, work, a.sanitize)
    listed = subprocess.run([str(exe), "list"], capture_output=True, text=True)
    if listed.returncode:
        sys.exit(f"the test binary would not list its tests (exit {listed.returncode})")
    names = listed.stdout.split()
    if a.only:
        unknown = sorted(set(a.only) - set(names))
        if unknown:
            print("not in this build: " + " ".join(unknown))
        names = [n for n in names if n in a.only]
    if not names:
        sys.exit("no tests selected")
    seeds = a.seeds or (HOLDOUT if a.holdout else SEEDS)
    rates = a.rates or RATES
    runs = [(n, sps, seed) for n in names for sps in rates for seed in seeds]
    with ThreadPoolExecutor(a.jobs) as pool:
        results = list(pool.map(lambda r: run_one(exe, *r, work, a.trace, a.frames), runs))
    for res in results:
        mark = "ok  " if res.get("pass") else "FAIL"
        extra = {k: v for k, v in res.items() if k not in ("test", "sps", "seed", "pass", "notes")}
        print(f"{mark} {res['test']:20} {res['sps']:>2}/s seed {res['seed']:<3} {res.get('notes','')}{json.dumps(extra)}")
    failed = [r for r in results if not r.get("pass")]
    failed_tests = sorted({r["test"] for r in failed})
    print(f"\nfirmware: {a.variant} at {describe(a.variant)}")
    print(f"seeds {seeds}, rates {rates}{', sanitizer on' if a.sanitize else ''}")
    print(f"{len(names)} scenarios, {len(results)} runs: {len(results) - len(failed)} runs passed, "
          f"{len(names) - len(failed_tests)}/{len(names)} scenarios passed in every run")
    if failed_tests:
        print("failing scenarios: " + " ".join(failed_tests))
    print(f"compiler warnings in firmware sources: {len(warnings)}")
    for w in warnings:
        print("  " + re.sub(r"^.*[\\/](src[\\/])", r"\1", w))
    if a.json:
        Path(a.json).write_text(json.dumps({"variant": a.variant, "commit": describe(a.variant), "seeds": seeds,
                                            "warnings": warnings, "results": results}, indent=1))
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
