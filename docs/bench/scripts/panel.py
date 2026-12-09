"""Question-driven chart panel: tests/bench/results/*.csv -> tests/bench/charts/q*_*.png|svg.
One chart per question (see RESULTS.md chart index). Shares style and palette with plot.py (validated reference
palette, light surface, text in text inks, direct labels, no dual axes); the table view of every chart is the CSV
it reads. Charts whose data is not collected yet are skipped with a note.
usage: python3 panel.py"""
import csv, math, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from plot import (plt, load, save, title, plain_log, INK, INK2, GRID, BASE, SURF, S1, S2, S3, NEUTRAL, CLIPS, LOGOS,
                  INTER, INTRA, SHORT, group_color, GROUP_LEGEND, BEST)

BETTER, WORSE = "#257de0", "#ec4647"           # diverging poles (blue = logos_pack smaller / faster, red = larger / slower)
GOOD, CRIT, MID = "#0aac23", "#dc3c3d", "#efefef"  # status: never alone, always with a glyph + word
FRAMES = 120
CHAIN = ["v0.6", "v0.7c", "v0.8c", "v0.9", "v0.9+hist17", "v0.10-dev+hist17", "v0.10-dev+h17+S1", "v0.10+h17+S1"]
CHAIN_LBL = ["v0.6", "v0.7", "v0.8", "v0.9", "+history", "v0.10 (PC)", "1 slice", "v0.10\nfinal"]


def short(c):
    if c in SHORT: return SHORT[c]
    return c.replace("v0.10-dev", "LP v0.10-dev").replace("v0.10+", "LP v0.10+").replace("v0.9", "LP v0.9").replace("v0.8", "LP v0.8").replace("v0.7", "LP v0.7") \
            .replace("v0.6", "LP v0.6").replace("+hist17", " h17").replace("+h17", " h17")


def gmean(v):
    v = [x for x in v if x and x > 0]
    return math.exp(sum(math.log(x) for x in v) / len(v)) if v else float("nan")


def table(name):
    return {(r["config"], r["clip"]): r for r in load(name)}


M = table("matrix.csv")
X = table("extra.csv")
SKIP = {"jpegls", "v0.10-dev+h17+vmap", "v0.10-dev+h17+hc"}  # pre-mapped clip (map not counted) / pre-fix build
for k in list(M):
    if k[0] in SKIP: del M[k]
COMP_T = [c for c in INTER + INTRA if any((c, k) in M for k in CLIPS) and c != "jpegls"]


def f(r, k):
    try: return float(r[k])
    except (KeyError, TypeError, ValueError): return None


def ok(r): return r is not None and r.get("exact") == "PASS"


# ---------------------------------------------------------------- Q1: are we winning on balance? (quadrant)
def q1_quadrant():
    fig, axes = plt.subplots(1, 2, figsize=(11, 4.6), sharey=True)
    pts = []
    for k in CLIPS:
        me = M.get((BEST, k))
        rivals = [M[(c, k)] for c in COMP_T if ok(M.get((c, k)))]
        if not ok(me) or not rivals: continue
        rv = max(rivals, key=lambda r: f(r, "ratio"))
        pts.append((k, rv, me))
    if not pts: return print("skip q1 (no matrix)")
    for ax, key, lab in ((axes[0], "enc_fps", "encode"), (axes[1], "dec_fps", "decode")):
        xs, placed = [], []
        for k, rv, me in sorted(pts, key=lambda p: -(int(p[1]["bytes"]) / int(p[2]["bytes"]))):
            x = f(me, key) / f(rv, key)
            y = (int(rv["bytes"]) / int(me["bytes"]) - 1) * 100
            xs.append(x)
            ax.scatter([x], [y], s=46, color=S1, edgecolor=SURF, linewidth=2, zorder=3)
            used = {ps for px, py, ps in placed if abs(math.log(x / px)) < 0.5 and abs(y - py) < 4}
            side = next(sl for sl in (0, 1, 2, 3) if sl not in used or sl == 3)  # right-up, right-down, left, left-down
            placed.append((x, y, side))
            ox, oy = ((6, 3), (6, -4), (-6, 3), (-6, -4))[side]
            ax.annotate(f"{k}  vs {short(rv['config'])}", (x, y), xytext=(ox, oy), textcoords="offset points", fontsize=7.5,
                        color=INK, ha="left" if ox > 0 else "right", va="bottom" if oy > 0 else "top")
        ax.set_xscale("log"); plain_log(ax, "x")
        lo, hi = min(xs + [1]) / 1.6, max(xs) * 2.2
        ax.set_xlim(lo, hi)
        ax.axvline(1, color=BASE, lw=1, zorder=1); ax.axhline(0, color=BASE, lw=1, zorder=1)
        ax.set_xlabel(f"{lab} speed vs that rival (× faster, log scale)")
        ax.text(0.98, 0.97, "faster and smaller", transform=ax.transAxes, ha="right", va="top", fontsize=8, color=INK2)
        ax.text(0.98, 0.03, "faster but larger", transform=ax.transAxes, ha="right", va="bottom", fontsize=8, color=INK2)
        ax.set_title(lab.capitalize(), loc="left", fontsize=10, color=INK)
    axes[0].set_ylabel("rival's size vs logos_pack (% larger)")
    ys = [(int(rv["bytes"]) / int(me["bytes"]) - 1) * 100 for _, rv, me in pts]
    pad = max(4, (max(ys) - min(ys)) * 0.12)
    axes[0].set_ylim(min(ys + [0]) - pad, max(ys + [0]) + pad)
    title(fig, "logos_pack vs the best-compressing rival on each clip",
          f"{BEST}, 1 thread; rival = the timed reference codec with the highest ratio on that clip (lossless verified)")
    fig.tight_layout(); save(fig, "q1_quadrant")


# ---------------------------------------------------------------- Q2: win / loss per clip (diverging bars)
def q2_diverging():
    rows = []
    for k in CLIPS:
        me = M.get((BEST, k))
        if not ok(me): continue
        others = [r for (c, kk), r in list(M.items()) + list(X.items()) if kk == k and c not in LOGOS and c != "jpegls" and ok(r)]
        if not others: continue
        b = min(others, key=lambda r: int(r["bytes"]))
        rows.append((k, (int(me["bytes"]) / int(b["bytes"]) - 1) * 100, short(b["config"])))
    if not rows: return print("skip q2")
    rows.sort(key=lambda r: r[1])
    fig, ax = plt.subplots(figsize=(8, 0.42 * len(rows) + 1.2))
    for i, (k, d, who) in enumerate(rows):
        ax.barh(i, d, height=0.62, color=BETTER if d < 0 else WORSE, linewidth=0)
        ax.text(d + (-0.4 if d < 0 else 0.4), i, f"{d:+.1f}%", va="center", ha="right" if d < 0 else "left", fontsize=8, color=INK)
        ax.text(0.4 if d < 0 else -0.4, i, f"best other: {who}", va="center", ha="left" if d < 0 else "right", fontsize=7.5, color=INK2)
    ax.set_yticks(range(len(rows))); ax.set_yticklabels([r[0] for r in rows])
    ax.axvline(0, color=INK2, lw=1); ax.grid(axis="y", visible=False)
    m = max(abs(r[1]) for r in rows) * 1.45
    ax.set_xlim(-m, m)
    ax.set_xlabel("logos_pack size vs the smallest other codec (%; negative = logos_pack smaller)")
    title(fig, "Size per clip against the best of 16 other lossless codecs",
          f"{BEST}, 1 thread; slow codecs (AV1, JPEG XL, WebP, PNG, LCL) included by size; AV1's failed sc cell excluded")
    fig.tight_layout(); save(fig, "q2_size_vs_best")


# ---------------------------------------------------------------- Q3: trade-off frontier per clip (small multiples)
def pareto(points):  # maximise both x (speed) and y (ratio)
    fr, best_y = [], -1
    for x, y, c in sorted(points, key=lambda p: (-p[0], -p[1])):
        if y > best_y: fr.append((x, y, c)); best_y = y
    return fr


def q3_frontier(key="enc_fps", name="q3_frontier_encode", lab="encode"):
    fig, axes = plt.subplots(2, 5, figsize=(15, 6.4))
    any_ = False
    for ax, k in zip(axes.flat, CLIPS):
        pts = [(f(r, key), f(r, "ratio"), c) for (c, kk), r in M.items() if kk == k and ok(r) and f(r, key) and c != "jpegls"]
        if not pts: ax.set_visible(False); continue
        any_ = True
        fr = pareto(pts); frs = {p[2] for p in fr}
        for x, y, c in pts:
            on = c in frs
            ax.scatter([x], [y], s=26 if on else 14, color=group_color(c) if on else "#cfcfcf",
                       edgecolor=SURF, linewidth=1, zorder=3 if on else 2)
        ax.plot([p[0] for p in fr], [p[1] for p in fr], color=INK2, lw=1, ls=(0, (3, 2)), zorder=1)
        lp = [p for p in fr if p[2] in LOGOS]
        keep = {max(lp, key=lambda p: p[1])[2], max(lp, key=lambda p: p[0])[2]} if lp else set()
        named = [p for p in fr if p[2] not in LOGOS or p[2] in keep]
        lastxy = None
        for x, y, c in sorted(named, key=lambda p: -p[1]):
            dy = 2
            if lastxy and abs(math.log(y / lastxy[1])) < 0.06 and abs(math.log(x / lastxy[0])) < 0.5: dy = lastxy[2] - 9
            ax.annotate(short(c), (x, y), xytext=(4, dy), textcoords="offset points", fontsize=6.5, color=INK)
            lastxy = (x, y, dy)
        ax.set_xscale("log"); ax.set_yscale("log"); plain_log(ax)
        ax.set_title(k, loc="left", fontsize=10, color=INK)
    if not any_: plt.close(fig); return print("skip", name)
    for ax in axes[1]: ax.set_xlabel(f"{lab} frames/s (log)")
    for ax in axes[:, 0]: ax.set_ylabel("compression ratio (log)")
    h = [plt.Line2D([], [], marker="o", ls="", color=c, label=l) for l, c in GROUP_LEGEND] + \
        [plt.Line2D([], [], marker="o", ls="", color="#cfcfcf", label="beaten on both axes"),
         plt.Line2D([], [], color=INK2, lw=1, ls=(0, (3, 2)), label="frontier (no one is faster and smaller)")]
    fig.legend(handles=h, loc="lower center", ncol=5, bbox_to_anchor=(0.5, -0.04), fontsize=8)
    title(fig, f"Speed vs size frontier per clip ({lab})", "1 thread, every logos_pack iteration and every timed reference codec; frontier points named")
    fig.tight_layout(); save(fig, name)



# ---------------------------------------------------------------- Q10: closest to the origin wins (time vs size, both minimised)
def q10_origin(key="dec_fps", name="q10_origin_decode", lab="decode"):
    """Per clip: x = package size, y = time, both relative to logos_pack v0.10 (= 1, 1). Distance from the origin ranks;
    the arc through (1, 1) bounds the region of codecs that are closer to the origin than logos_pack."""
    LIM = 3.0
    fig, axes = plt.subplots(2, 5, figsize=(15, 6.8), sharex=True, sharey=True)
    any_ = False
    rr = math.sqrt(2)
    th = [i * math.pi / 2 / 60 for i in range(61)]
    for ax, k in zip(axes.flat, CLIPS):
        me = M.get((BEST, k))
        if not ok(me) or not f(me, key): ax.set_visible(False); continue
        b0, t0 = f(me, "bytes"), 1 / f(me, key)
        pts = []
        for src in (M, X):
            for (c, kk), r in src.items():
                if kk != k or not ok(r) or not f(r, key) or c in SKIP or (c in LOGOS and c != BEST): continue
                if any(p[2] == c for p in pts): continue
                pts.append((f(r, "bytes") / b0, (1 / f(r, key)) / t0, c))
        any_ = True
        ax.fill([0] + [rr * math.cos(a) for a in th] + [0], [0] + [rr * math.sin(a) for a in th] + [0], color=S1, alpha=0.06, lw=0, zorder=0)
        ax.plot([rr * math.cos(a) for a in th], [rr * math.sin(a) for a in th], color=S1, lw=0.8, ls=(0, (3, 2)), zorder=1)
        rivals = [p for p in pts if p[2] != BEST]
        near = min(rivals, key=lambda p: math.hypot(p[0], p[1])) if rivals else None
        for x, y, c in sorted(pts, key=lambda p: -math.hypot(p[0], p[1])):
            out = x > LIM or y > LIM
            xc, yc = min(x, LIM * 0.985), min(y, LIM * 0.985)
            ax.scatter([xc], [yc], s=50 if c == BEST else 22, marker="^" if out else "o",
                       color=S1 if c == BEST else group_color(c), edgecolor=SURF, linewidth=1, zorder=4 if c == BEST else 3)
            if near and c == near[2]:
                d = math.hypot(x, y) / rr
                txt = f"{short(c)}  ({x:.2f}, {y:.2f})" + ("" if not out else "")
                rgt = xc > LIM * 0.65
                dn = yc > LIM * 0.85 or abs(yc - 1) < 0.25
                ax.annotate(txt, (xc, yc), xytext=(-4 if rgt else 4, -11 if dn else 4), ha="right" if rgt else "left",
                            textcoords="offset points", fontsize=6.8, color=INK)
        d = math.hypot(near[0], near[1]) / rr if near else float("inf")
        verdict = "✓ logos_pack closest" if d > 1 else "✕ " + short(near[2]) + " closer"
        ax.set_title(f"{k}   {verdict}", loc="left", fontsize=9, color=INK)
        ax.annotate("LP v0.10", (1, 1), xytext=(4, -10), textcoords="offset points", fontsize=6.8, color=INK, fontweight="bold")
        ax.set_xlim(0, LIM); ax.set_ylim(0, LIM); ax.set_xticks([0, 1, 2, 3]); ax.set_yticks([0, 1, 2, 3])
    if not any_: plt.close(fig); return print("skip", name)
    for ax in axes[1]: ax.set_xlabel("package size (logos_pack = 1)")
    for ax in axes[:, 0]: ax.set_ylabel(f"{lab} time (logos_pack = 1)")
    h = [plt.Line2D([], [], marker="o", ls="", color=S1, label="logos_pack v0.10")] + \
        [plt.Line2D([], [], marker="o", ls="", color=c, label=l) for l, c in GROUP_LEGEND if "logos" not in l.lower()] + \
        [plt.Line2D([], [], color=S1, lw=0.8, ls=(0, (3, 2)), label="arc through logos_pack: inside = closer to the origin"),
         plt.Line2D([], [], marker="^", ls="", color=INK2, label=f"beyond {LIM:g}x on an axis (pinned to the edge)")]
    fig.legend(handles=h, loc="lower center", ncol=5, bbox_to_anchor=(0.5, -0.045), fontsize=8)
    title(fig, f"Closest to the origin wins: {lab} time vs package size, per clip",
          "1 thread; both axes relative to logos_pack v0.10 on that clip (linear, 0 = free); the nearest rival is named with its (size, time)")
    fig.tight_layout(); fig.subplots_adjust(wspace=0.12); save(fig, name)

# ---------------------------------------------------------------- Q4: did each version help? (slope, indexed)
def q4_versions():
    fig, axes = plt.subplots(1, 2, figsize=(11, 4.4))
    for ax, key, lab in ((axes[0], "ratio", "compression ratio"), (axes[1], "dec_fps", "decode speed")):
        allv = []
        for k in CLIPS:
            base = M.get((CHAIN[0], k))
            if not ok(base): continue
            ys = [f(M.get((c, k)) or {}, key) for c in CHAIN]
            if None in ys: continue
            ys = [y / ys[0] for y in ys]; allv.append(ys)
            ax.plot(range(len(CHAIN)), ys, color="#cfcfcf", lw=1, zorder=1)
            ax.text(len(CHAIN) - 1 + 0.08, ys[-1], k, fontsize=6.5, color=INK2, va="center")
        if not allv: plt.close(fig); return print("skip q4")
        g = [gmean([v[i] for v in allv]) for i in range(len(CHAIN))]
        ax.plot(range(len(CHAIN)), g, color=S1, lw=2.5, marker="o", ms=5, zorder=3)
        for i, v in enumerate(g):
            ax.annotate(f"×{v:.2f}", (i, v), xytext=(0, 7), textcoords="offset points", ha="center", fontsize=7.5, color=INK)
        ax.axhline(1, color=BASE, lw=1)
        ax.set_xticks(range(len(CHAIN))); ax.set_xticklabels(CHAIN_LBL, fontsize=8)
        ax.set_xlim(-0.3, len(CHAIN) - 0.4)
        ax.set_title(f"{lab}, relative to v0.6", loc="left", fontsize=10)
    axes[0].text(0.02, 0.96, "blue: geometric mean of 10 clips; gray: each clip", transform=axes[0].transAxes, fontsize=7.5, color=INK2, va="top")
    title(fig, "What each iteration bought, and what it cost the decoder", "1 thread, indexed to v0.6 = 1 per clip (two panels, two measures: no shared axis)")
    fig.tight_layout(); save(fig, "q4_versions")


# ---------------------------------------------------------------- Q5: which feature buys what (waterfall)
STEPS = [("v0.9", "v0.9+hist17", "+ tile history (2^17)"), ("v0.9+hist17", "v0.10-dev+noPC", "+ v0.10 coding changes"),
         ("v0.10-dev+noPC", "v0.10-dev+hist17", "+ phase correlation"), ("v0.10-dev+hist17", "v0.10-dev+h17+S1", "+ 1 slice (no parallel slices)"),
         ("v0.10-dev+h17+S1", "v0.10+h17+S1", "+ quarter-pel, value map, LUT/16-bit rANS, gate 6")]


def q5_waterfall():
    fig, axes = plt.subplots(1, 2, figsize=(11, 3.8), sharey=True)
    for ax, key, lab, good_up in ((axes[0], "ratio", "compression ratio", True), (axes[1], "enc_fps", "encode time", False)):
        cum, labels = 0.0, []
        for i, (a, b, l) in enumerate(STEPS):
            ch = []
            for k in CLIPS:
                ra, rb = M.get((a, k)), M.get((b, k))
                if ok(ra) and ok(rb):
                    va, vb = f(ra, key), f(rb, key)
                    ch.append(vb / va if good_up else va / vb)  # encode time = 1/fps
            if not ch: continue
            d = (gmean(ch) - 1) * 100
            better = d > 0 if good_up else d < 0
            ax.barh(i, d, left=cum, height=0.6, color=BETTER if better else WORSE, linewidth=0)
            ax.text(cum + d + (0.3 if d >= 0 else -0.3), i, f"{d:+.1f}%", va="center", ha="left" if d >= 0 else "right", fontsize=8, color=INK)
            if i: ax.plot([cum, cum], [i - 1.3, i - 0.3], color=BASE, lw=1)
            cum += d; labels.append(l)
        ax.axvline(0, color=INK2, lw=1); ax.grid(axis="y", visible=False)
        ax.set_yticks(range(len(STEPS))); ax.set_yticklabels([s[2] for s in STEPS], fontsize=8.5); ax.invert_yaxis()
        ax.set_xlabel("cumulative change from v0.9 (%)")
        ax.set_title(lab.capitalize() + (" (blue = higher)" if good_up else " (red = slower)"), loc="left", fontsize=10)
        lo, hi = ax.get_xlim(); ax.set_xlim(lo - abs(hi - lo) * 0.15, hi + abs(hi - lo) * 0.25)
    title(fig, "Feature attribution: what each step adds to ratio and to encode time", "1 thread; each step is a measured configuration (geometric mean of 10 clips), not an estimate")
    fig.tight_layout(); save(fig, "q5_waterfall")


# ---------------------------------------------------------------- Q6: can the timings be trusted? (repeats + canary)
def q6_reliability():
    raw = os.environ.get("RAW")
    reps = {}
    if raw and os.path.exists(os.path.join(raw, "timing_1t.txt")):
        for ln in open(os.path.join(raw, "timing_1t.txt")):
            q = ln.split()
            if len(q) >= 8 and q[1] in LOGOS: reps.setdefault((q[1], q[2]), {})[q[0]] = float(q[5])
    can = load("canary.csv")
    bad = {(r["campaign"], r["rep"], r["clip_block"]) for r in load("interference_blocks.csv")}
    if not can: return print("skip q6")
    order = ["1t", "1tlp", "mt", "mtlp", "sweep", "slow"]
    can.sort(key=lambda r: (order.index(r["campaign"]) if r["campaign"] in order else 9, int(r["rep"]), CLIPS.index(r["clip_block"]) if r["clip_block"] in CLIPS else 99))
    fig, axes = plt.subplots(1, 2, figsize=(12, 4), gridspec_kw={"width_ratios": [1, 2.2]})
    ax = axes[0]
    if reps:
        import random
        random.seed(1)
        for j, rp in enumerate("123"):
            v = []
            for d in reps.values():
                if len(d) == 3 and rp in d: v.append(d[rp] / min(d.values()))
            xs = [j + random.uniform(-0.22, 0.22) for _ in v]
            ax.scatter(xs, v, s=7, color=S1, alpha=0.55, linewidth=0)
            med = sorted(v)[len(v) // 2] if v else 1
            ax.plot([j - 0.3, j + 0.3], [med, med], color=INK, lw=2)
            ax.text(j + 0.32, med, f"median ×{med:.3f}", fontsize=7, color=INK, va="center")
        ax.set_xticks(range(3)); ax.set_xticklabels(["rep 1\n6/10 clips\noverlapped", "rep 2\n10/10\noverlapped", "rep 3\n3/10\noverlapped"], fontsize=8)
        ax.set_ylabel("encode time / best of the 3 repeats")
        ax.set_title("Repeats of each logos_pack cell", loc="left", fontsize=10)
    else:
        ax.text(0.5, 0.5, "set RAW=<raw dir> for the repeat view", ha="center", transform=ax.transAxes, color=INK2); ax.axis("off")
    ax = axes[1]
    xs = list(range(len(can)))
    ys = [float(r["enc_s"]) for r in can]
    base = sorted(ys)[len(ys) // 4]
    for i, r in enumerate(can):
        if (r["campaign"], r["rep"], r["clip_block"]) in bad:
            ax.axvspan(i - 0.5, i + 0.5, color="#fde3cf", lw=0, zorder=0)
    ax.plot(xs, ys, color=NEUTRAL, lw=1, zorder=1)
    ax.scatter(xs, ys, s=12, color=[WORSE if y > base * 1.25 else S1 for y in ys], zorder=2, linewidth=0)
    ax.axhline(base * 1.25, color=BASE, lw=1, ls=(0, (3, 2)))
    ax.text(len(xs) - 1, base * 1.25, "+25% over the quiet level", ha="right", va="bottom", fontsize=7, color=INK2)
    last = None
    for i, r in enumerate(can):
        if r["campaign"] != last:
            ax.text(i, max(ys) * 1.02, r["campaign"], fontsize=7, color=INK2); last = r["campaign"]
    ax.set_xlabel("canary run before each clip block, in campaign order (shaded: my side work overlapped the block)")
    ax.set_ylabel("canary encode time (s)")
    ax.set_title("Drift check: one fixed job before every block", loc="left", fontsize=10)
    title(fig, "Timing reliability", "best-of-N per cell absorbs host noise; side work that overlapped blocks is shaded and listed in results/interference.csv")
    fig.tight_layout(); save(fig, "q6_reliability")


# ---------------------------------------------------------------- Q7: thread scaling
def q7_threads():
    T = table("threads.csv")
    pairs = sorted({c[:-3] for c, k in T if c.endswith("-1T") and (c[:-3] + "-4T", k) in T}, key=lambda p: (not p.startswith("S"), int(p[1:]) if p[1:].isdigit() else 0, p))
    if not pairs: return print("skip q7")
    fig, ax = plt.subplots(figsize=(9, 0.5 * len(pairs) + 1.6))
    for i, p in enumerate(pairs):
        for j, (key, off, col, lab) in enumerate((("enc_fps", -0.17, S1, "encode"), ("dec_fps", 0.17, S2, "decode"))):
            sp = gmean([f(T[(p + "-4T", k)], key) / f(T[(p + "-1T", k)], key) for k in CLIPS
                        if ok(T.get((p + "-4T", k))) and ok(T.get((p + "-1T", k))) and f(T[(p + "-1T", k)], key)])
            if math.isnan(sp): continue
            ax.barh(i + off, sp, height=0.3, color=col, linewidth=0, label=lab if i == 0 else None)
            ax.text(sp + 0.04, i + off, f"×{sp:.2f}", va="center", fontsize=7.5, color=INK)
    ax.axvline(4, color=INK2, lw=1, ls=(0, (3, 2))); ax.text(4, -0.7, "ideal ×4", fontsize=7.5, color=INK2, ha="center")
    ax.axvline(1, color=BASE, lw=1)
    ax.set_yticks(range(len(pairs))); ax.set_yticklabels([f"logos_pack, {p[1:]} slice" + ("s" if p[1:] != "1" else "") if p.startswith("S") else short(p) for p in pairs])
    ax.invert_yaxis(); ax.grid(axis="y", visible=False); ax.legend(loc="lower right", fontsize=8)
    ax.set_xlabel("speedup 4 threads vs 1 (geometric mean of clips)")
    title(fig, "Thread scaling on 4 cores", "same configuration at 1 and 4 threads (history 17); logos_pack parallelises over slices, and with history on its batch calls are serial, so 1 slice cannot scale")
    fig.tight_layout(); save(fig, "q7_threads")


# ---------------------------------------------------------------- Q8: where is the sweet spot? (sweeps)
FAM = [("tile history size", [("hist0", 0), ("hist10", 10), ("hist12", 12), ("hist14", 14), ("hist16", 16), ("hist17", 17), ("hist18", 18), ("hist20", 20)], "store 2^k tiles (0 = off)"),
       ("PC FFT side", [("pcside128", 128), ("pcside256", 256), ("hist17", 512)], "pixels"),
       ("PC peaks", [("pcpeaks1", 1), ("pcpeaks2", 2), ("hist17", 4), ("pcpeaks8", 8)], "peaks refined"),
       ("PC sample", [("pcsmp128", 128), ("hist17", 384), ("pcsmp1024", 1024)], "tiles scored"),
       ("PC window sample", [("pcwin32", 32), ("hist17", 96), ("pcwin384", 384)], "tiles per offset")]


def q8_sweeps():
    S = table("sweep.csv")
    alt = {"hist0": "v0.10-dev", "hist17": "v0.10-dev+hist17"}
    def get(c, k): return S.get((c, k)) or M.get((alt.get(c, c), k))
    fams = [fm for fm in FAM if sum(1 for c, _ in fm[1] if any(ok(get(c, k)) for k in CLIPS)) >= 2]
    if not fams: return print("skip q8")
    fig, axes = plt.subplots(2, len(fams), figsize=(3.2 * len(fams), 5.4), squeeze=False)
    for j, (name, pts, xl) in enumerate(fams):
        clips = [k for k in CLIPS if all(ok(get(c, k)) for c, _ in pts)]
        if not clips: continue
        ref = "hist17"
        for i, (key, lab, inv) in enumerate((("ratio", "ratio vs default (%)", False), ("enc_fps", "encode time vs default (%)", True))):
            ax = axes[i][j]
            xs, ys = [], []
            for c, x in pts:
                r = gmean([(f(get(ref, k), key) / f(get(c, k), key)) if inv else (f(get(c, k), key) / f(get(ref, k), key)) for k in clips])
                xs.append(x); ys.append((r - 1) * 100)
            ax.plot(xs, ys, color=S1, marker="o", ms=4)
            span = 1.0 if i == 0 else 15.0  # minimum visible span: smaller swings are within rounding / timing noise
            lo_, hi_ = min(ys + [0]), max(ys + [0])
            if hi_ - lo_ < span: c0 = (hi_ + lo_) / 2; ax.set_ylim(c0 - span / 2, c0 + span / 2)
            if i == 1: ax.axhspan(-7, 7, color="#f1f1f1", lw=0, zorder=0)
            ax.axhline(0, color=BASE, lw=1)
            dx = [x for (c, x) in pts if c == ref]
            if dx: ax.axvline(dx[0], color=INK2, lw=1, ls=(0, (3, 2)))
            if name != "tile history size": ax.set_xscale("log", base=2)
            tx = [x for x in xs if not (name == "tile history size" and x in (16, 18))]
            ax.set_xticks(tx); ax.set_xticklabels([str(x) for x in tx], fontsize=7)
            if i == 0: ax.set_title(name, loc="left", fontsize=9.5)
            if j == 0: ax.set_ylabel(lab, fontsize=8)
            if i == 1: ax.set_xlabel(xl + f"  ({len(clips)} clips)", fontsize=7.5)
    title(fig, "Sizing sweeps: where extra effort stops paying", "1 thread; dashed = current default; geometric mean over the clips each sweep covers; gray band = ±7% median timing spread (noise)")
    fig.tight_layout(); save(fig, "q8_sweeps")


# ---------------------------------------------------------------- Q9: is it safe for archives? (status matrix)
def q9_status():
    st = load("stress.csv")
    cells = {}
    for (c, k), r in list(M.items()) + list(X.items()):
        if c in LOGOS or c == "jpegls": continue
        cells[(c, k)] = r.get("exact")
    for r in st:
        if r["config"] in LOGOS or r["config"] == "jpegls": continue
        cells[(r["config"], r["clip"])] = r.get("exact")
    for (c, k), r in M.items():
        if c == BEST: cells[("logos_pack (all iterations)", k)] = r.get("exact")
    for r in st:
        if r["config"] in LOGOS: cells[("logos_pack (all iterations)", r["clip"])] = "PASS" if cells.get(("logos_pack (all iterations)", r["clip"]), "PASS") == "PASS" and r["exact"] == "PASS" else "FAIL"
    if not cells: return print("skip q9")
    stress_clips = sorted({r["clip"] for r in st})
    cols = CLIPS + stress_clips
    rows = ["logos_pack (all iterations)"] + [c for c in INTER + INTRA if any((c, k) in cells for k in cols) and c != "jpegls"]
    fig, ax = plt.subplots(figsize=(0.26 * len(cols) + 2.6, 0.34 * len(rows) + 1.8))
    ax.grid(False)
    for i, c in enumerate(rows):
        for j, k in enumerate(cols):
            v = cells.get((c, k))
            if v is None: ax.text(j, i, "·", ha="center", va="center", color="#bdbdbd", fontsize=7); continue
            if v == "PASS":
                ax.add_patch(plt.Rectangle((j - .45, i - .4), .9, .8, color="#f1f8f2", lw=0))
                ax.text(j, i, "✓", ha="center", va="center", color=GOOD, fontsize=7)
            else:
                ax.add_patch(plt.Rectangle((j - .45, i - .4), .9, .8, color=CRIT, lw=0))
                ax.text(j, i, "✕", ha="center", va="center", color=SURF, fontsize=8, fontweight="bold")
    ax.axvline(len(CLIPS) - 0.5, color=INK2, lw=1)
    ax.set_xticks(range(len(cols))); ax.set_xticklabels(cols, rotation=90, fontsize=7)
    ax.set_yticks(range(len(rows))); ax.set_yticklabels([short(r) if r in SHORT else r for r in rows], fontsize=8)
    ax.set_xlim(-0.6, len(cols) - 0.4); ax.set_ylim(len(rows) - 0.5, -0.5)
    ax.text(len(CLIPS) / 2 - 0.5, -1.1, "10 real clips", ha="center", fontsize=8, color=INK2)
    ax.text(len(CLIPS) + len(stress_clips) / 2 - 0.5, -1.1, "24 stress clips", ha="center", fontsize=8, color=INK2)
    nf = sum(1 for v in cells.values() if v and v != "PASS")
    title(fig, "Losslessness check: every decoded frame compared with the input",
          f"✓ = bit-exact (md5 / memcmp), ✕ = FAIL (decoded output differs), · = not run; {nf} failing cell(s), all in AV1 (libaom 3.8.2 lossless=1)")
    fig.tight_layout(); save(fig, "q9_lossless_status")


if __name__ == "__main__":
    q1_quadrant(); q2_diverging(); q3_frontier(); q3_frontier("dec_fps", "q3_frontier_decode", "decode")
    q10_origin(); q10_origin("enc_fps", "q10_origin_encode", "encode")
    q4_versions(); q5_waterfall(); q6_reliability(); q7_threads(); q8_sweeps(); q9_status()
