"""Collect raw timing logs into CSV tables (tests/bench/results).
usage: python3 collect.py <raw dir>
raw dir: timing_1t.txt, timing_sweep.txt, timing_mt.txt, timing_stress.txt (lines: rep label clip bytes raw enc_s dec_s exact [enc_MB dec_MB]),
         sect/out_<clip>.txt (section-collapse accounting).
Per cell (label, clip): bytes must be identical in every repeat (determinism check); times are the best repeat
(the least-disturbed run), spread = (worst - best) / best."""
import csv, glob, math, os, re, sys

RAW = sys.argv[1]
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "results")
os.makedirs(OUT, exist_ok=True)
FRAMES = 120
NOISE = 0.03

def cells(name):
    p = os.path.join(RAW, name)
    acc = {}
    if not os.path.exists(p):
        return acc
    for ln in open(p):
        q = ln.split()
        if len(q) not in (8, 10) or not q[3].isdigit():
            continue
        rep, label, clip, b, raw, te, td, ex = q[:8]
        a = acc.setdefault((label, clip), dict(bytes=set(), raw=int(raw), te=[], td=[], ex=set(), me=[], md=[]))
        a["bytes"].add(int(b)); a["te"].append(float(te)); a["td"].append(float(td)); a["ex"].add(ex)
        if len(q) == 10:
            a["me"].append(float(q[8])); a["md"].append(float(q[9]))
    return acc

def row(label, clip, a, config=None):
    b = min(a["bytes"]); te, td = min(a["te"]), min(a["td"])
    return dict(config=config or label, clip=clip, bytes=b, raw_bytes=a["raw"], ratio=round(a["raw"] / b, 3),
                enc_fps=round(FRAMES / te, 2), dec_fps=round(FRAMES / td, 2),
                enc_MBps=round(a["raw"] / te / 1e6, 1), dec_MBps=round(a["raw"] / td / 1e6, 1),
                enc_spread_pct=round(100 * (max(a["te"]) / te - 1), 1), dec_spread_pct=round(100 * (max(a["td"]) / td - 1), 1),
                enc_mem_MB=max(a["me"]) if a["me"] else "", dec_mem_MB=max(a["md"]) if a["md"] else "",
                repeats=len(a["te"]), deterministic="yes" if len(a["bytes"]) == 1 else "NO",
                exact="PASS" if a["ex"] == {"PASS"} else "FAIL")

def write(name, rows):
    if not rows:
        return
    with open(os.path.join(OUT, name), "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=list(rows[0].keys()))
        w.writeheader(); w.writerows(rows)
    print(f"{name}: {len(rows)} rows")

def summary(rows):
    out = []
    for cfg in dict.fromkeys(r["config"] for r in rows):
        rs = [r for r in rows if r["config"] == cfg]
        raw = sum(r["raw_bytes"] for r in rs)
        te = sum(r["raw_bytes"] / (r["enc_MBps"] * 1e6) for r in rs); td = sum(r["raw_bytes"] / (r["dec_MBps"] * 1e6) for r in rs)
        out.append(dict(config=cfg, clips=len(rs), geomean_ratio=round(math.exp(sum(math.log(r["ratio"]) for r in rs) / len(rs)), 3),
                        total_bytes=sum(r["bytes"] for r in rs), enc_MBps=round(raw / te / 1e6, 1), dec_MBps=round(raw / td / 1e6, 1),
                        all_exact="PASS" if all(r["exact"] == "PASS" for r in rs) else "FAIL",
                        all_deterministic="yes" if all(r["deterministic"] == "yes" for r in rs) else "NO"))
    return out

FILES = ("timing_1t.txt", "timing_sweep.txt", "timing_mt.txt", "timing_stress.txt", "timing_v10.txt")
can = []
for name in FILES:
    p = os.path.join(RAW, name)
    if os.path.exists(p):
        for ln in open(p):
            q = ln.split()
            if len(q) >= 8 and q[1] == "canary":
                can.append(dict(campaign=name[7:-4], rep=int(q[0]), clip_block=q[2], enc_s=float(q[5]), dec_s=float(q[6])))
write("canary.csv", can)
if can:
    drift = []
    for camp in dict.fromkeys(c["campaign"] for c in can):
        cs = [c for c in can if c["campaign"] == camp]
        e, d = [c["enc_s"] for c in cs], [c["dec_s"] for c in cs]
        drift.append(dict(campaign=camp, runs=len(cs), enc_min_s=min(e), enc_max_s=max(e), enc_drift_pct=round(100 * (max(e) / min(e) - 1), 1),
                          dec_min_s=min(d), dec_max_s=max(d), dec_drift_pct=round(100 * (max(d) / min(d) - 1), 1)))
    write("canary_summary.csv", drift)

def nocanary(acc):
    return {k: v for k, v in acc.items() if k[0] != "canary"}
t1, sw, mt = nocanary(cells("timing_1t.txt")), nocanary(cells("timing_sweep.txt")), nocanary(cells("timing_mt.txt"))
# v0.10 release-candidate session (timing_v10.txt): 1-thread rows join the matrix, -4T rows the thread tiers. Its anchor
# (v0.10-dev+h17+S1 re-timed in the same session) is kept out of the matrix and only measures session-to-campaign drift
V10_ANCHOR = "v0.10-dev+h17+S1"
v10 = nocanary(cells("timing_v10.txt"))
anchor = {k: v for k, v in v10.items() if k[0] == V10_ANCHOR}
t1.update({k: v for k, v in v10.items() if k[0] != V10_ANCHOR and not k[0].endswith("-4T")})
mt.update({k: v for k, v in v10.items() if k[0].endswith("-4T")})
# bytes phase (parallel lanes: sizes exact, times contended -> blanked)
def bytes_rows(name):
    out = []
    for (l, c), a in cells(name).items():
        r = row(l, c, a)
        for k in ("enc_fps", "dec_fps", "enc_MBps", "dec_MBps", "enc_spread_pct", "dec_spread_pct"):
            r[k] = ""
        out.append(r)
    return out
stress = bytes_rows("bytes_stress.txt")
write("stress.csv", stress)
if stress:  # per configuration: geometric mean of size / best exact size over the stress clips, worst clip, wins
    ok = [r for r in stress if r["exact"] == "PASS"]
    best = {}
    for r in ok: best[r["clip"]] = min(best.get(r["clip"], 1 << 62), r["bytes"])
    summ = []
    for cfg in dict.fromkeys(r["config"] for r in stress):
        xs = [(r["clip"], r["bytes"] / best[r["clip"]]) for r in ok if r["config"] == cfg]
        fails = [r["clip"] for r in stress if r["config"] == cfg and r["exact"] != "PASS"]
        w = max(xs, key=lambda t: t[1])
        summ.append(dict(config=cfg, clips=len(xs), geomean_vs_best=round(math.exp(sum(math.log(x) for _, x in xs) / len(xs)), 3),
                         best_on=sum(1 for _, x in xs if x <= 1.0), worst_clip=w[0], worst_vs_best=round(w[1], 2), failed=" ".join(fails)))
    write("stress_summary.csv", sorted(summ, key=lambda d: d["geomean_vs_best"]))
extra = bytes_rows("bytes_extra.txt")
slow = {(l, c): a for (l, c), a in nocanary(cells("timing_slow.txt")).items()}
for r in extra:  # isolated throughput where measured (mc3, pan)
    a = slow.get((r["config"], r["clip"]))
    if a:
        t = row(r["config"], r["clip"], a)
        for k in ("enc_fps", "dec_fps", "enc_MBps", "dec_MBps", "enc_spread_pct", "dec_spread_pct"):
            r[k] = t[k]
write("extra.csv", extra)
matrix = [row(l, c, a) for (l, c), a in t1.items()]
write("matrix.csv", matrix)
if anchor:  # same build, same clips: campaign timing vs v0.10 session timing
    dr = []
    for (l, c), a in anchor.items():
        n, o = row(l, c, a), next((r for r in matrix if r["config"] == l and r["clip"] == c), None)
        if o and n["enc_fps"] and o["enc_fps"]:
            dr.append(dict(clip=c, enc_session_vs_campaign=round(n["enc_fps"] / o["enc_fps"], 3), dec_session_vs_campaign=round(n["dec_fps"] / o["dec_fps"], 3),
                           bytes_equal="yes" if n["bytes"] == o["bytes"] else "NO"))
    write("v10_session_drift.csv", dr)
write("matrix_summary.csv", summary(matrix))

sweep = [row(l, c, a) for (l, c), a in sw.items()]
sclips = {c for (_, c) in sw}
for src, dst in (("v0.10-dev", "hist0"), ("v0.10-dev+hist17", "hist17")):
    sweep += [row(l, c, a, dst) for (l, c), a in t1.items() if l == src and c in sclips]
write("sweep.csv", sweep)

mtr = [row(l, c, a) for (l, c), a in mt.items()]
for src, dst in (("v0.10-dev+h17+S1", "S1-1T"), ("v0.10-dev+hist17", "S9-1T"),
                 ("x264-veryslow", "x264-1T"), ("x265-slow", "x265-1T"), ("FFV1-L3", "FFV1-1T")):
    mtr += [row(l, c, a, dst) for (l, c), a in t1.items() if l == src]
write("threads.csv", mtr)
write("threads_summary.csv", summary(mtr))

noisy = [r for r in matrix + sweep + mtr if r["repeats"] >= 2 and max(r["enc_spread_pct"], r["dec_spread_pct"]) > 100 * NOISE]
write("noisy_cells.csv", [dict(config=r["config"], clip=r["clip"], enc_spread_pct=r["enc_spread_pct"], dec_spread_pct=r["dec_spread_pct"]) for r in noisy])

sect = []
for f in sorted(glob.glob(os.path.join(RAW, "sect", "out_*.txt"))):
    clip = re.search(r"out_(\w+)\.txt", f).group(1)
    for ln in open(f):
        m = re.match(r"IX (\S+) (\S+) save_bits (\d+) side_bits (\d+) net_pct_of_file ([-+\d.]+)", ln)
        if m:
            sect.append(dict(clip=clip, section=m.group(1), variant=m.group(2), save_bits=int(m.group(3)),
                             side_bits=int(m.group(4)), net_pct=float(m.group(5))))
write("section_collapse.csv", sect)
