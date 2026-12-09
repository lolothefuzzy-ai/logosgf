"""Bytes-only phase (sizes are deterministic, so jobs may share the machine): runs every job of a list on N parallel
lanes, longest first, and writes run_timing.sh-format lines. Times in these logs are contended: never use them for
throughput (timing comes from run_timing.sh, one job at a time).
usage: python3 bytes_phase.py <bin dir> <out file> <lanes> <jobs file> <clip dir> [clips...]
  clip dir with manifest.csv (name,W,H,frames,...): sizes from it; else the 10 real clips (120 frames).
  jobs file: run_timing.sh format (L/C lines; the thread column is honoured, 1 = one thread)."""
import csv, os, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

B, OUT, LANES, JOBS, V = sys.argv[1], sys.argv[2], int(sys.argv[3]), sys.argv[4], sys.argv[5]
HERE = os.path.dirname(os.path.abspath(__file__))
REAL = {"ducks": (1280, 720), "sc": (1280, 720), "pan": (1280, 720)}
man = os.path.join(V, "manifest.csv")
if os.path.exists(man):
    sizes = {r["name"]: (int(r["W"]), int(r["H"]), int(r["frames"])) for r in csv.DictReader(open(man))}
else:
    sizes = {c: REAL.get(c, (1920, 1080)) + (120,) for c in "bbb clip csgo ducks hgame hui mc3 pan sc scroll".split()}
clips = sys.argv[6:] or list(sizes)
SLOW = {"aom": 40, "aom6": 30, "jxl": 30, "webp": 25, "x265": 20, "vp9": 15, "png": 12, "zmbv": 12, "x264": 10, "lcl": 6}
jobs = []
for ln in open(JOBS):
    q = ln.split()
    if not q or q[0].startswith("#"):
        continue
    for c in clips:
        W, H, N = sizes[c]
        if q[0] == "L":
            label, ver, hist, sl, nopc, th = q[1:7]
            f = os.path.join(V, c + (q[7] if len(q) > 7 else "") + ".rgb")
            if not os.path.exists(f):
                continue
            cmd = [os.path.join(B, "lp_mx_" + ver), f, str(W), str(H), str(N), hist, sl, th, nopc]
            cost = 3
        else:
            label, codec, th = q[1:4]
            cmd = ["sh", os.path.join(HERE, "comp_one.sh"), codec, th, str(W), str(H), os.path.join(V, c + ".rgb"), None, str(N)]
            cost = SLOW.get(codec, 2)
        jobs.append((cost * W * H * N, label, c, cmd))
jobs.sort(key=lambda j: -j[0])

def run(j):
    _, label, c, cmd = j
    with tempfile.TemporaryDirectory(dir=os.environ.get("TMPDIR")) as t:
        cmd = [t if x is None else x for x in cmd]
        r = subprocess.run(cmd, stdin=subprocess.DEVNULL, capture_output=True, text=True)
    line = f"1 {label} {c} {r.stdout.strip()}"
    with open(OUT, "a") as f:
        f.write(line + "\n")
    print(line, flush=True)

print(f"{len(jobs)} jobs on {LANES} lanes", flush=True)
with ThreadPoolExecutor(LANES) as ex:
    list(ex.map(run, jobs))
print("bytes phase done", flush=True)
