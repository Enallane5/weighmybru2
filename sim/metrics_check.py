"""Shot measurements from the firmware's saved shots against the same measurements of the true pour.

python sim/metrics_check.py [--seeds 1 2 3] [--rates 10 80]
"""
import argparse, json, os, subprocess, sys, tempfile
from pathlib import Path
SIM = Path(__file__).resolve().parent
sys.path.insert(0, str(SIM))
import simtest

ap = argparse.ArgumentParser()
ap.add_argument("--seeds", type=int, nargs="+", default=[1, 2, 3])
ap.add_argument("--rates", type=int, nargs="+", default=[10, 80])
ap.add_argument("--work", default=os.environ.get("SIM_WORK", str(SIM / ".build")))
a = ap.parse_args()
exe = simtest.build("new", Path(a.work), False)[0]
out = Path(tempfile.mkdtemp(prefix="metrics-"))
for sps in a.rates:
    for seed in a.seeds:
        d = out / f"{sps}-{seed}"
        fs = out / f"fs-{sps}-{seed}"
        d.mkdir(); fs.mkdir()
        env = dict(os.environ, METRICS_OUT=str(d), SIM_FS=str(fs))
        subprocess.run([exe, "metrics_export", "--sps", str(sps), "--seed", str(seed)], env=env, check=True,
                       stdout=subprocess.DEVNULL)
sys.exit(subprocess.run(["node", str(SIM / "metrics_truth.js"), str(out)]).returncode)
