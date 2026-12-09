"""Tuning matrix (benchmark panel): every encoder tuning variant against a baseline, on any clip set, split into the
clips the constants were tuned on and held-out clips. Sizes are deterministic, so jobs run on parallel lanes; every
cell is a verified round trip (lp_mx compares each decoded frame). Throughput is NOT measured here (contended lanes):
time a chosen variant with run_timing.sh.

usage: python3 tune_matrix.py [--src FILE] [--variants FILE] [--bin DIR] [--out DIR] [--lanes N] [--frames N]
                              [--only a,b] [--slices N] CLIPDIR [CLIPDIR...]
  CLIPDIR   raw rgb24 clips (*.rgb). Sizes from CLIPDIR/manifest.csv (name,W,H,frames[,...]) if present, else
            from the file name (name_1920x1080.rgb or name_1920x1080_60.rgb), else the built-in table of the 10 tuning
            clips. Frames: the whole file (or the manifest), capped by --frames (default 120; 0 = no cap).
  variants  one per line: NAME [-DMACRO=value ...] [ENV=value ...]; the first line is the baseline.
            -D flags build a separate lp_mx binary from --src; ENV tokens (e.g. LP_PANEL=-1, LP_MEM=2048) are passed to
            lp_mx; HIST=n sets the history-store size argument (default 17).
  group     "tuned" = the 10 clips every constant was chosen on (and their _cm variants); everything else "held-out".
Writes OUT/tune_cells.csv (one row per variant x clip) and OUT/tune_summary.csv (geometric-mean size ratio per variant
and group), and prints the summary. A variant that wins on "tuned" but loses on "held-out" is flagged OVERFIT."""
import argparse, csv, math, os, re, subprocess, sys
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", "..", ".."))
TUNED = {"bbb": (1920, 1080), "clip": (1920, 1080), "csgo": (1920, 1080), "ducks": (1280, 720), "hgame": (1920, 1080),
         "hui": (1920, 1080), "mc3": (1920, 1080), "pan": (1280, 720), "sc": (1280, 720), "scroll": (1920, 1080)}

ap = argparse.ArgumentParser()
ap.add_argument("clipdirs", nargs="+")
ap.add_argument("--src", default=os.path.join(ROOT, "src", "logos_pack.c"))
ap.add_argument("--variants", default=os.path.join(HERE, "tune_variants.txt"))
ap.add_argument("--bin", default=os.path.join(os.environ.get("TMPDIR", "/tmp"), "lp_tune_bin"))
ap.add_argument("--out", default=os.path.join(HERE, "..", "results"))
ap.add_argument("--lanes", type=int, default=os.cpu_count() or 1)
ap.add_argument("--frames", type=int, default=120, help="cap per clip (0 = whole file)")
ap.add_argument("--only", default="", help="comma-separated clip names")
ap.add_argument("--slices", default="1", help="slices per frame passed to lp_mx (1 = default; 0 = the codec's automatic count)")
ap.add_argument("--cflags", default="-O3 -DNDEBUG -std=c11 -march=native -D_GNU_SOURCE -DLP_THREADS=1")
a = ap.parse_args()


def clips_in(d):
    man, out = os.path.join(d, "manifest.csv"), []
    mrows = {r["name"]: r for r in csv.DictReader(open(man))} if os.path.exists(man) else {}
    for f in sorted(os.listdir(d)):
        if not f.endswith(".rgb"):
            continue
        name = f[:-4]
        if name in mrows:
            r = mrows[name]; W, H, N = int(r["W"]), int(r["H"]), int(r["frames"])
        else:
            m = re.search(r"_(\d+)x(\d+)(?:_(\d+))?$", name)
            base = re.sub(r"_cm$", "", name)
            if m:
                W, H = int(m.group(1)), int(m.group(2)); N = int(m.group(3) or 0)
            elif base in TUNED:
                (W, H), N = TUNED[base], 0
            else:
                print(f"skip {f}: no size (add manifest.csv or name it name_WxH.rgb)", file=sys.stderr); continue
            N = N or os.path.getsize(os.path.join(d, f)) // (W * H * 3)
        if a.frames:
            N = min(N, a.frames)
        grp = "tuned" if re.sub(r"_cm$", "", name) in TUNED and d not in a.manifest_dirs else "held-out"
        out.append((name, os.path.join(d, f), W, H, N, grp))
    return out


a.manifest_dirs = {d for d in a.clipdirs if os.path.exists(os.path.join(d, "manifest.csv"))}  # synthetic sets
clips = [c for d in a.clipdirs for c in clips_in(d)]
if a.only:
    keep = set(a.only.split(","))
    clips = [c for c in clips if c[0] in keep]

variants = []
for ln in open(a.variants):
    q = ln.split("#")[0].split()
    if q:
        variants.append((q[0], [t for t in q[1:] if t.startswith("-D")], dict(t.split("=", 1) for t in q[1:] if not t.startswith("-D"))))
os.makedirs(a.bin, exist_ok=True)
built, todo = {}, []
for name, defs, _ in variants:
    key = " ".join(sorted(defs))
    if key in built:
        continue
    exe = os.path.join(a.bin, "lp_mx_" + re.sub(r"[^A-Za-z0-9]+", "_", key or "base"))
    want = f"{a.cflags} {key} {os.path.getmtime(a.src)} {os.path.getmtime(os.path.join(HERE, 'lp_mx.c'))}"
    built[key] = exe
    if not (os.path.exists(exe) and os.path.exists(exe + ".src") and open(exe + ".src").read() == want):
        todo.append((exe, defs, want))


def build(t):  # builds are slow (-O3 of one large file): run them on the lanes too
    exe, defs, want = t
    subprocess.run(["cc", *a.cflags.split(), *defs, "-I" + os.path.join(ROOT, "include"), a.src,
                    os.path.join(HERE, "lp_mx.c"), "-o", exe, "-lm", "-lpthread"], check=True)
    open(exe + ".src", "w").write(want)


if todo:
    print(f"building {len(todo)} binaries", flush=True)
    with ThreadPoolExecutor(a.lanes) as ex:
        list(ex.map(build, todo))

jobs = [(v, c) for v in variants for c in clips]
jobs.sort(key=lambda j: -j[1][2] * j[1][3] * j[1][4])


def run(j):
    (vn, defs, env), (cn, path, W, H, N, grp) = j
    e = dict(os.environ, **env)
    hist = e.pop("HIST", "17")
    r = subprocess.run([built[" ".join(sorted(defs))], path, str(W), str(H), str(N), hist, a.slices, "1", "0"],
                       stdin=subprocess.DEVNULL, capture_output=True, text=True, env=e)
    f = r.stdout.split()
    row = dict(variant=vn, clip=cn, group=grp, W=W, H=H, frames=N, bytes=f[0] if f else "", raw=f[1] if f else "",
               enc_s=f[2] if f else "", dec_s=f[3] if len(f) > 3 else "",
               status=f[4] if len(f) > 4 else (f"KILLED{-r.returncode}" if r.returncode < 0 else "ERROR ") + r.stderr.strip()[:80],
               enc_rss_mb=f[5] if len(f) > 5 else "", dec_rss_mb=f[6] if len(f) > 6 else "",
               dec_mib=f[7] if len(f) > 7 else "", key_hist=f[8] if len(f) > 8 else "", key_panel=f[9] if len(f) > 9 else "")
    print(f"{vn:16s} {cn:18s} {row['bytes']:>12s} {row['status']}", flush=True)
    return row


print(f"{len(variants)} variants x {len(clips)} clips = {len(jobs)} jobs on {a.lanes} lanes", flush=True)
with ThreadPoolExecutor(a.lanes) as ex:
    rows = list(ex.map(run, jobs))

base = {r["clip"]: int(r["bytes"]) for r in rows if r["variant"] == variants[0][0] and r["bytes"]}
for r in rows:
    r["vs_base_pct"] = f"{(int(r['bytes']) / base[r['clip']] - 1) * 100:+.3f}" if r["bytes"] and r["clip"] in base else ""
os.makedirs(a.out, exist_ok=True)
order = {v[0]: i for i, v in enumerate(variants)}
rows.sort(key=lambda r: (order[r["variant"]], r["group"], r["clip"]))
with open(os.path.join(a.out, "tune_cells.csv"), "w", newline="") as f:
    w = csv.DictWriter(f, fieldnames=list(rows[0])); w.writeheader(); w.writerows(rows)


def gm(rs):
    v = [int(r["bytes"]) / base[r["clip"]] for r in rs if r["bytes"] and r["clip"] in base]
    return (math.exp(sum(map(math.log, v)) / len(v)) - 1) * 100 if v else float("nan")


summ = []
for vn, _, _ in variants:
    rs = [r for r in rows if r["variant"] == vn]
    t, h = gm([r for r in rs if r["group"] == "tuned"]), gm([r for r in rs if r["group"] == "held-out"])
    flag = "OVERFIT" if t < -0.05 and h > 0.05 else ""
    fails = sum(r["status"] != "PASS" for r in rs)
    summ.append(dict(variant=vn, tuned_pct=f"{t:+.3f}", heldout_pct=f"{h:+.3f}", all_pct=f"{gm(rs):+.3f}",
                     best_clip=min(rs, key=lambda r: float(r["vs_base_pct"] or 0))["clip"],
                     worst_clip=max(rs, key=lambda r: float(r["vs_base_pct"] or 0))["clip"], fails=fails, flag=flag))
with open(os.path.join(a.out, "tune_summary.csv"), "w", newline="") as f:
    w = csv.DictWriter(f, fieldnames=list(summ[0])); w.writeheader(); w.writerows(summ)
print(f"\n{'variant':16s} {'tuned':>8s} {'held-out':>9s} {'all':>8s}  best / worst clip")
for s in summ:
    print(f"{s['variant']:16s} {s['tuned_pct']:>8s} {s['heldout_pct']:>9s} {s['all_pct']:>8s}  {s['best_clip']} / {s['worst_clip']}"
          f"{'  fails=' + str(s['fails']) if s['fails'] else ''} {s['flag']}")
