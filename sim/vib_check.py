"""The pump-vibration calibration on simulator recordings: the level is chosen from some recordings and
judged on others it never saw.

python sim/vib_check.py [--fit 1 2 3 4] [--check 5 6 7 8] [--rates 10 80]
"""
import argparse, os, subprocess, sys, tempfile
from pathlib import Path
SIM = Path(__file__).resolve().parent
sys.path.insert(0, str(SIM))
import simtest

ap = argparse.ArgumentParser()
ap.add_argument("--fit", type=int, nargs="+", default=[1, 2, 3, 4])
ap.add_argument("--check", type=int, nargs="+", default=[5, 6, 7, 8])
ap.add_argument("--rates", type=int, nargs="+", default=[10, 80])
ap.add_argument("--work", default=os.environ.get("SIM_WORK", str(SIM / ".build")))
a = ap.parse_args()
exe = simtest.build("new", Path(a.work), False)[0]
out = Path(tempfile.mkdtemp(prefix="vib-"))
for sps in a.rates:
    for seed in a.fit + a.check:
        d, fs = out / f"{sps}-{seed}", out / f"fs-{sps}-{seed}"
        d.mkdir(); fs.mkdir()
        env = dict(os.environ, VIB_OUT=str(d), SIM_FS=str(fs))
        subprocess.run([exe, "vibration_traces", "--sps", str(sps), "--seed", str(seed)], env=env, check=True,
                       stdout=subprocess.DEVNULL)
args = [str(out), ",".join(map(str, a.rates)), ",".join(map(str, a.fit)), ",".join(map(str, a.check))]
sys.exit(subprocess.run(["node", str(SIM / "physics_test.js"), *args]).returncode)
