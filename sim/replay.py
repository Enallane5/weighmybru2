"""Recorded traces: play one through the firmware, write one out as CSV, or make one from a CSV.

python sim/replay.py trace.bin              the firmware's shot from the recording, beside what was recorded
python sim/replay.py trace.bin --csv out.csv
python sim/replay.py --import in.csv --sps 10 --cal 4195.7 out.bin
    in.csv: seconds and grams, or seconds and raw counts with --raw; a recording from anything else
"""
import argparse, csv, json, os, struct, subprocess, sys, tempfile
from pathlib import Path
SIM = Path(__file__).resolve().parent
sys.path.insert(0, str(SIM))

HEADER = struct.Struct("<IHHIIIIffifHBBffhHBBHi16s")
SAMPLE = struct.Struct("<IihhHBB")
EVENT = struct.Struct("<BBBxif")
FIELDS = ("magic version header_bytes time samples gaps lost sps cal offset threshold stability_ms median average "
          "dose target grind10 recipe machine n_events shot_flags shot_start_ms firmware").split()
EVENTS = ["", "timer start", "pump on", "first drop", "first gram", "stop cue", "pump off", "timer stop", "flow end",
          "settled", "cup removed", "cup back", "tare", "disturbance", "overload", "abort", "sensor gap", "max time"]
SOURCES = ["none", "timer", "marked", "inferred", "machine"]
assert HEADER.size == 80 and SAMPLE.size == 16 and EVENT.size == 12


def read(path):
    b = Path(path).read_bytes()
    h = dict(zip(FIELDS, HEADER.unpack_from(b)))
    if h["magic"] != 0x54424D57:
        sys.exit(f"{path} is not a WeighMyBru trace")
    n = h["samples"] or (len(b) - HEADER.size) // SAMPLE.size
    samples = [SAMPLE.unpack_from(b, HEADER.size + i * SAMPLE.size) for i in range(n)]
    at = HEADER.size + n * SAMPLE.size
    events = [EVENT.unpack_from(b, at + i * EVENT.size) for i in range(h["n_events"] if h["samples"] else 0)]
    return h, samples, events


def write(path, h, samples, events=()):
    vals = [h.get(k, 0) for k in FIELDS]
    vals[FIELDS.index("firmware")] = h.get("firmware", b"imported")
    out = HEADER.pack(*vals) + b"".join(SAMPLE.pack(*s) for s in samples) + b"".join(EVENT.pack(*e) for e in events)
    Path(path).write_bytes(out)


ap = argparse.ArgumentParser()
ap.add_argument("trace", nargs="?")
ap.add_argument("--csv")
ap.add_argument("--import", dest="source")
ap.add_argument("--raw", action="store_true")
ap.add_argument("--sps", type=float, default=10)
ap.add_argument("--cal", type=float, default=4195.7)
ap.add_argument("out", nargs="?")
a = ap.parse_args()

if a.source:
    rows = [r for r in csv.reader(open(a.source)) if r and r[0].replace(".", "", 1).lstrip("-").isdigit()]
    offset = 84213
    samples = [(round(float(s) * 1000), int(float(v)) if a.raw else round(offset + float(v) * a.cal), 0, 0, 0, 0, 0)
               for s, v, *_ in rows]
    h = dict(magic=0x54424D57, version=1, header_bytes=80, samples=len(samples), sps=a.sps, cal=a.cal,
             offset=samples[0][1] if a.raw else offset, threshold=0.15, stability_ms=2000, median=3, average=2,
             grind10=-1, shot_start_ms=-1)
    write(a.out or a.trace, h, samples)
    print(f"wrote {len(samples)} readings to {a.out or a.trace}; with no events in it the timer is never started,"
          " so only an automatic start makes a shot")
    sys.exit(0)

if not a.trace:
    ap.error("name a trace")
h, samples, events = read(a.trace)
if a.csv:
    with open(a.csv, "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["seconds", "raw", "grams_from_raw", "weight_g", "flow_gps", "jitter_g", "phase", "shot"])
        for ms, raw, w100, q100, j, ph, fl in samples:
            w.writerow([ms / 1000, raw, round((raw - h["offset"]) / h["cal"], 3), w100 / 100, q100 / 100, j / 1000, ph, fl])
    print(f"{len(samples)} readings to {a.csv}")
    sys.exit(0)

print(f"{len(samples)} readings at {h['sps']:.1f}/s, firmware {h['firmware'].rstrip(b'\0').decode()}, "
      f"{h['lost']} lost, {h['gaps']} late")
t0 = h["shot_start_ms"] / 1000
for typ, src, q, ms, v in events:
    print(f"  {t0 + ms / 1000:7.2f} s  {EVENTS[typ] if typ < len(EVENTS) else typ:12} {SOURCES[src] if src < 5 else src:9} {v:.2f}")
import simtest
exe = simtest.build("new", Path(os.environ.get("SIM_WORK", str(SIM / ".build"))), False)[0]
fs = tempfile.mkdtemp(prefix="replay-")
p = subprocess.run([str(exe), "replay"], env=dict(os.environ, SIM_REPLAY=str(Path(a.trace).resolve()), SIM_FS=fs),
                   capture_output=True, text=True)
res = json.loads(p.stdout.strip().splitlines()[-1])
fd = res.get('first_drop')
fd = 'none' if fd is None or fd < -900 else fd
print(f"replayed: yield {res.get('yield')} g, first drop {fd} s"
      f" (recorded {res.get('recorded_first_drop')}), flags {res.get('flags')}")
sys.exit(0 if res.get("pass") else 1)
