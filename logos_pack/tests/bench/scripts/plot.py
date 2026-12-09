"""Charts from tests/bench/results/*.csv -> tests/bench/charts/*.png (+ .svg).
Light surface; categorical slots 1-3 of the validated reference palette (all-pairs CVD dE >= 12.6), one-hue blue
ramp for magnitudes, text in text inks only. Every chart has its numbers in results/*.csv (table view)."""
import csv, math, os
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.colors import LinearSegmentedColormap

HERE = os.path.dirname(os.path.abspath(__file__))
RES, OUT = os.path.join(HERE, "..", "results"), os.path.join(HERE, "..", "charts")
os.makedirs(OUT, exist_ok=True)
INK, INK2, GRID, BASE, SURF = "#191919", "#666666", "#e7e7e7", "#c2c2c2", "#ffffff"
S1, S2, S3, NEUTRAL = "#257de0", "#f47230", "#00b894", "#8a8a8a"
RAMP = ["#cce3fd", "#b6d5f8", "#9dc8f7", "#84b9f3", "#6aabf1", "#519ced", "#338ced", "#257de0", "#2370cd", "#1b64be", "#1757ac", "#0f4a96", "#0e3d7e"]
BLUES = LinearSegmentedColormap.from_list("blue_seq", RAMP)
CLIPS = ["bbb", "clip", "csgo", "ducks", "hgame", "hui", "mc3", "pan", "sc", "scroll"]
LOGOS = ["v0.6", "v0.7a", "v0.7b", "v0.7c", "v0.8a", "v0.8b", "v0.8c", "v0.9", "v0.9+hist17", "v0.10-dev+noPC", "v0.10-dev+h17+hc",
         "v0.10-dev", "v0.10-dev+hist17", "v0.10-dev+h17+S1", "v0.10-dev+h17+vmap",
         "v0.10+h17+S1", "v0.10+h17+S1+fast1", "v0.10+h17-4T"]
INTER = ["x264-veryslow", "x265-slow", "vp9-lossless", "aom-lossless-c6", "zmbv", "qtrle"]
INTRA = ["FFV1-L3", "jxl-e7", "webp-lossless", "png", "jpegls", "lcl-zlib9", "tiff-deflate", "qoi", "utvideo", "magicyuv", "ffvhuff"]
COMP = INTER + INTRA
ORDER = LOGOS + COMP
SHORT = {"x264-veryslow": "x264", "x265-slow": "x265", "vp9-lossless": "VP9", "aom-lossless-c6": "AV1 (aom)", "zmbv": "ZMBV",
         "qtrle": "QT RLE", "FFV1-L3": "FFV1", "jxl-e7": "JPEG XL", "webp-lossless": "WebP", "png": "PNG", "jpegls": "JPEG-LS",
         "lcl-zlib9": "LCL zlib", "tiff-deflate": "TIFF", "qoi": "QOI", "utvideo": "UT Video", "magicyuv": "MagicYUV", "ffvhuff": "FFVHuff"}
def group_color(c):  # 3 validated slots by group; identity comes from direct labels
    return S2 if c in INTER else S3 if c in INTRA else S1
GROUP_LEGEND = [("logos_pack", S1), ("inter-frame codec", S2), ("intra-only codec", S3)]
BEST = "v0.10+h17+S1"

plt.rcParams.update({"font.family": "sans-serif", "font.size": 9, "text.color": INK, "axes.labelcolor": INK2,
                     "axes.edgecolor": BASE, "xtick.color": INK2, "ytick.color": INK2, "axes.grid": True,
                     "grid.color": GRID, "grid.linewidth": 0.8, "grid.linestyle": "-", "axes.axisbelow": True,
                     "axes.spines.top": False, "axes.spines.right": False, "figure.facecolor": SURF,
                     "axes.facecolor": SURF, "legend.frameon": False, "lines.linewidth": 2,
                     "lines.solid_capstyle": "round", "lines.solid_joinstyle": "round"})

from matplotlib.ticker import FuncFormatter, NullFormatter, LogLocator
def plain_log(ax, which="both"):
    f = FuncFormatter(lambda v, _: f"{v:,.0f}" if v >= 1 else f"{v:g}")
    for a in ([ax.xaxis, ax.yaxis] if which == "both" else [ax.yaxis if which == "y" else ax.xaxis]):
        a.set_major_locator(LogLocator(base=10, subs=(1.0, 2.0, 5.0)))
        a.set_major_formatter(f); a.set_minor_formatter(NullFormatter())

def load(name):
    p = os.path.join(RES, name)
    return list(csv.DictReader(open(p))) if os.path.exists(p) else []

def save(fig, name):
    fig.savefig(os.path.join(OUT, name + ".png"), dpi=200, bbox_inches="tight")
    fig.savefig(os.path.join(OUT, name + ".svg"), bbox_inches="tight")
    plt.close(fig)
    print("chart", name)

def title(fig, t, sub):
    from matplotlib.transforms import offset_copy
    fig.text(0.01, 1.0, t, ha="left", va="bottom", fontsize=12, fontweight="bold", color=INK,
             transform=offset_copy(fig.transFigure, fig=fig, y=20, units="points"))
    fig.text(0.01, 1.0, sub, ha="left", va="bottom", fontsize=9, color=INK2,
             transform=offset_copy(fig.transFigure, fig=fig, y=5, units="points"))

def heat(rows, key, fname, t, sub, rel_best=True, fmt="{:.1f}", log=False):
    cfgs = [c for c in ORDER if any(r["config"] == c for r in rows)]
    cell = {(r["config"], r["clip"]): float(r[key]) for r in rows}
    M = [[cell.get((c, k)) for k in CLIPS] for c in cfgs]
    fig, ax = plt.subplots(figsize=(10, 0.36 * len(cfgs) + 1.4))
    ax.grid(False)
    for j, k in enumerate(CLIPS):
        col = [v for v in (M[i][j] for i in range(len(cfgs))) if v]
        hi, lo = max(col), min(col)
        for i in range(len(cfgs)):
            v = M[i][j]
            if v is None:
                ax.add_patch(plt.Rectangle((j - .5, i - .5), 1, 1, color="#f4f4f4")); ax.text(j, i, "–", ha="center", va="center", color=INK2); continue
            if v <= 0: v = lo
            if log: f = (math.log(v) - math.log(lo)) / max(1e-9, math.log(hi) - math.log(lo))
            else: f = v / hi if rel_best else (v - lo) / max(1e-9, hi - lo)
            colr = BLUES(0.05 + 0.95 * max(0, min(1, f)))
            ax.add_patch(plt.Rectangle((j - .5 + .02, i - .5 + .02), .96, .96, color=colr, lw=0))
            lum = 0.2126 * colr[0] + 0.7152 * colr[1] + 0.0722 * colr[2]
            ax.text(j, i, fmt.format(v), ha="center", va="center", fontsize=8, color="#ffffff" if lum < 0.5 else "#0b0b0b",
                    fontweight="bold" if v == hi else "normal")
    ax.set_xlim(-.5, len(CLIPS) - .5); ax.set_ylim(len(cfgs) - .5, -.5)
    ax.set_xticks(range(len(CLIPS))); ax.set_xticklabels(CLIPS); ax.xaxis.tick_top()
    ax.set_yticks(range(len(cfgs))); ax.set_yticklabels(cfgs)
    for sp in ax.spines.values(): sp.set_visible(False)
    ax.tick_params(length=0)
    ci = [i for i, c in enumerate(cfgs) if c in COMP]
    if ci: ax.axhline(min(ci) - .5, color=INK2, lw=1)
    title(fig, t, sub)
    save(fig, fname)

def evolution(summ):
    line = ["v0.6", "v0.7a", "v0.7b", "v0.7c", "v0.8a", "v0.8b", "v0.8c", "v0.9", "v0.9+hist17", "v0.10-dev+hist17", "v0.10-dev+h17+S1", BEST]
    by = {r["config"]: r for r in summ if int(r["clips"]) == len(CLIPS)}
    xs = [c for c in line if c in by]
    if len(xs) < 2: return
    fig, axs = plt.subplots(3, 1, figsize=(9, 7), sharex=True)
    for ax, key, lab in zip(axs, ["geomean_ratio", "enc_MBps", "dec_MBps"], ["ratio (geometric mean, 10 clips)", "encode MB/s, 1 thread", "decode MB/s, 1 thread"]):
        ys = [float(by[c][key]) for c in xs]
        ax.plot(range(len(xs)), ys, color=S1)
        ax.scatter(range(len(xs)), ys, s=36, color=S1, edgecolor=SURF, linewidth=2, zorder=3)
        ax.set_ylabel(lab)
        ax.set_ylim(0, max(ys) * 1.18)
        for i in (0, len(xs) - 1, ys.index(max(ys))):
            ax.annotate(f"{ys[i]:.1f}", (i, ys[i]), textcoords="offset points", xytext=(0, 8), ha="center", color=INK, fontsize=8)
        for comp in ("x264-veryslow", "x265-slow", "vp9-lossless", "FFV1-L3"):
            if comp in {r["config"] for r in summ}:
                v = float(next(r for r in summ if r["config"] == comp)[key])
                ax.axhline(v, color=BASE, lw=1)
                ax.text(len(xs) - 0.5, v, f" {SHORT.get(comp, comp)} {v:.1f}", va="center", ha="left", color=INK2, fontsize=7.5)
    axs[-1].set_xticks(range(len(xs))); axs[-1].set_xticklabels(xs, rotation=30, ha="right")
    title(fig, "logos_pack across iterations", "Same 10 clips, 120 frames each, single thread. Gray lines: reference codecs on the same clips.")
    save(fig, "evolution")

def tradeoff(rows, key, fname, lab):
    show = [BEST, "x264-veryslow", "x265-slow", "vp9-lossless", "zmbv", "FFV1-L3", "qoi", "utvideo"]
    cell = {(r["config"], r["clip"]): r for r in rows}
    fig, axs = plt.subplots(2, 5, figsize=(14, 6.2))
    for ax, k in zip(axs.flat, CLIPS):
        for cfg in show:
            r = cell.get((cfg, k))
            if not r or not r[key]: continue
            x, y = float(r[key]), float(r["ratio"])
            ax.scatter([x], [y], s=46, color=group_color(cfg), edgecolor=SURF, linewidth=1.5, zorder=3)
            ax.annotate("LOGOS" if cfg == BEST else SHORT.get(cfg, cfg), (x, y), textcoords="offset points", xytext=(5, 3), fontsize=7, color=INK)
        ax.set_xscale("log"); ax.set_yscale("log"); plain_log(ax); ax.set_title(k, loc="left", fontsize=10, color=INK)
        ax.margins(0.3)
    for ax in axs[1]: ax.set_xlabel(lab)
    for ax in axs[:, 0]: ax.set_ylabel("compression ratio")
    from matplotlib.lines import Line2D
    fig.legend([Line2D([], [], marker="o", ls="", color=c) for _, c in GROUP_LEGEND], [n for n, _ in GROUP_LEGEND], loc="lower right", ncol=3, bbox_to_anchor=(0.99, 1.0))
    title(fig, f"Compression vs {lab.split(',')[0]}", f"Up and right is better. Log scales. 120 frames, single thread. LOGOS = {BEST}.")
    fig.tight_layout()
    save(fig, fname)

def sweep_hist(rows):
    hs = [r for r in rows if r["config"].startswith("hist")]
    if not hs: return
    clips = [k for k in CLIPS if any(r["clip"] == k for r in hs)]
    fig, axs = plt.subplots(2, len(clips), figsize=(2.1 * len(clips), 4.6), sharex=True)
    for j, k in enumerate(clips):
        rs = sorted([r for r in hs if r["clip"] == k], key=lambda r: int(r["config"][4:]))
        base = next(r for r in rs if r["config"] == "hist0")
        x = [int(r["config"][4:]) for r in rs]
        db = [100 * (int(r["bytes"]) / int(base["bytes"]) - 1) for r in rs]
        dd = [float(r["dec_MBps"]) for r in rs]
        for ax, y, f in ((axs[0][j], db, "{:+.1f}%"), (axs[1][j], dd, "{:.0f}")):
            ax.plot(x, y, color=S1); ax.scatter(x, y, s=20, color=S1, edgecolor=SURF, linewidth=1.5, zorder=3)
            i = y.index(min(y)) if ax is axs[0][j] else len(y) - 1
            ax.annotate(f.format(y[i]), (x[i], y[i]), textcoords="offset points", xytext=(0, -12 if ax is axs[0][j] else 6), ha="center", fontsize=7.5)
        axs[0][j].set_title(k, loc="left", fontsize=10)
        axs[1][j].set_xlabel("store 2^k tiles")
        axs[1][j].set_ylim(0, max(dd) * 1.2)
    axs[0][0].set_ylabel("bytes vs no store"); axs[1][0].set_ylabel("decode MB/s")
    title(fig, "Tile-history store size", "k = 0 is off; each slot is 768 B (k = 17 is 96 MiB). v0.10-dev, 120 frames, 1 thread.")
    fig.tight_layout(); save(fig, "sweep_hist")

def sweep_pc(rows):
    ps = [r for r in rows if r["config"].startswith("pc")] + [dict(r, config="default (side 512, 4 peaks, 384 tiles)") for r in rows if r["config"] == "hist17"]
    if len(ps) < 2: return
    clips = sorted({r["clip"] for r in ps if r["config"].startswith("pc")})
    cfgs = list(dict.fromkeys(r["config"] for r in ps))
    def agg(cfg):
        rs = [r for r in ps if r["config"] == cfg and r["clip"] in clips]
        return sum(int(r["bytes"]) for r in rs), sum(int(r["raw_bytes"]) for r in rs) / sum(int(r["raw_bytes"]) / (float(r["enc_MBps"]) * 1e6) for r in rs) / 1e6
    d = [(c,) + agg(c) for c in cfgs]
    b0 = next(x for x in d if x[0].startswith("default"))
    fig, axs = plt.subplots(1, 2, figsize=(10, 0.38 * len(d) + 1.3), sharey=True)
    ys = range(len(d))
    for ax, vals, lab, f in ((axs[0], [100 * (x[1] / b0[1] - 1) for x in d], "total bytes vs default", "{:+.2f}%"), (axs[1], [x[2] for x in d], "encode MB/s", "{:.0f}")):
        ax.barh(list(ys), vals, height=0.5, color=S1)
        for y, v in zip(ys, vals): ax.annotate(f.format(v), (v, y), textcoords="offset points", xytext=(4 if v >= 0 else -4, 0), ha="left" if v >= 0 else "right", va="center", fontsize=7.5)
        ax.set_xlabel(lab); ax.axvline(0, color=BASE, lw=1); ax.margins(x=0.25); ax.grid(axis="y", visible=False)
    axs[0].set_yticks(list(ys)); axs[0].set_yticklabels([x[0] for x in d]); axs[0].invert_yaxis()
    title(fig, "Phase-correlation parameters", f"Clips: {', '.join(clips)}. History 2^17, 120 frames, 1 thread.")
    fig.tight_layout(); save(fig, "sweep_pc")

def slices(rows):
    if not rows: return
    sl = [1, 2, 4, 9, 16]
    def agg(lab, key):
        rs = [r for r in rows if r["config"] == lab]
        if not rs: return None
        if key == "bytes": return sum(int(r["bytes"]) for r in rs)
        return sum(int(r["raw_bytes"]) for r in rs) / sum(int(r["raw_bytes"]) / (float(r[key]) * 1e6) for r in rs) / 1e6
    xs = [n for n in sl if agg(f"S{n}-1T", "bytes")]
    if len(xs) < 2: return
    fig, axs = plt.subplots(1, 2, figsize=(10, 3.6))
    b = [agg(f"S{n}-1T", "bytes") for n in xs]
    db = [100 * (v / b[0] - 1) for v in b]
    axs[0].plot(xs, db, color=S1); axs[0].scatter(xs, db, s=30, color=S1, edgecolor=SURF, linewidth=2, zorder=3)
    for x, v in zip(xs, db): axs[0].annotate(f"{v:+.2f}%", (x, v), textcoords="offset points", xytext=(0, 7), ha="center", fontsize=7.5)
    axs[0].set_xscale("log", base=2); axs[0].set_xticks(xs); axs[0].set_xticklabels(xs); axs[0].set_xlabel("slices per frame (9 = default for 1080p)"); axs[0].set_ylabel("total bytes vs 1 slice")
    for th, col in (("4T", S1), ("1T", S2)):
        for key, ls, nm in (("dec_MBps", "-", "decode"), ("enc_MBps", "--", "encode")):
            pts = [(n, agg(f"S{n}-{th}", key)) for n in xs]
            pts = [(n, v) for n, v in pts if v]
            if not pts: continue
            axs[1].plot([p[0] for p in pts], [p[1] for p in pts], color=col, linestyle=ls, label=f"{nm}, {th[0]} thread{'s' if th == '4T' else ''}")
            axs[1].annotate(f"{pts[-1][1]:.0f}", pts[-1], textcoords="offset points", xytext=(6, 0), va="center", fontsize=7.5)
    axs[1].set_xscale("log", base=2); axs[1].set_xticks(xs); axs[1].set_xticklabels(xs); axs[1].set_xlabel("slices"); axs[1].set_ylabel("MB/s, all 10 clips"); axs[1].set_ylim(bottom=0)
    axs[1].legend(loc="upper left", fontsize=8)
    title(fig, "Slices: ratio cost vs parallel throughput", "v0.10-dev, history 2^17, 10 clips, 120 frames. Each run had the machine to itself.")
    fig.tight_layout(); save(fig, "sweep_slices")

def tiers(summ):
    if not summ: return
    by = {r["config"]: r for r in summ}
    sets = [("LOGOS", S1, "S1-1T", "S9-4T"), ("x264", S2, "x264-1T", "x264-4T"), ("x265", S3, "x265-1T", "x265-4T"), ("FFV1", NEUTRAL, "FFV1-1T", "FFV1-4T")]
    fig, axs = plt.subplots(1, 2, figsize=(11, 4))
    for ax, key, lab in ((axs[0], "dec_MBps", "decode MB/s (all 10 clips)"), (axs[1], "enc_MBps", "encode MB/s (all 10 clips)")):
        for name, col, a, b in sets:
            if a not in by or b not in by: continue
            p = [(float(by[c][key]), float(by[c]["geomean_ratio"])) for c in (a, b)]
            ax.annotate("", xy=p[1], xytext=p[0], arrowprops=dict(arrowstyle="->", color=col, lw=1.5))
            ax.scatter([p[0][0]], [p[0][1]], s=60, color=col, edgecolor=SURF, linewidth=2, zorder=3, label=name if ax is axs[0] else None)
            ax.scatter([p[1][0]], [p[1][1]], s=60, facecolor=SURF, edgecolor=col, linewidth=2, zorder=3)
            ax.annotate(f"{name} 1T", p[0], textcoords="offset points", xytext=(6, -10), fontsize=7.5)
            ax.annotate(f"{name} 4T", p[1], textcoords="offset points", xytext=(6, 4), fontsize=7.5)
        ax.set_xscale("log"); ax.set_yscale("log"); plain_log(ax); ax.set_xlabel(lab); ax.margins(0.2)
    axs[0].set_ylabel("compression ratio (geometric mean)")
    h, l = axs[0].get_legend_handles_labels()
    fig.legend(h, l, loc="lower right", ncol=4, bbox_to_anchor=(0.99, 1.0))
    title(fig, "1 thread vs 4 threads", "Filled = 1 thread, hollow = 4 threads (each codec alone on the machine). LOGOS 4T = 9 slices. Up and right is better.")
    fig.tight_layout(); save(fig, "threads_tiers")

def section(rows):
    if not rows: return
    secs = ["16x16", "32x32", "64x64", "128x128", "frame"]
    clips = [k for k in CLIPS if any(r["clip"] == k for r in rows)]
    fig, axs = plt.subplots(2, 5, figsize=(13, 5.2), sharex=True)
    for ax in list(axs.flat)[len(clips):]: ax.set_visible(False)
    for ax, k in zip(axs.flat, clips):
        for v, col in (("cap", S1), ("single", S2), ("mask", S3)):
            ys = [next(float(r["net_pct"]) for r in rows if r["clip"] == k and r["variant"] == v and r["section"] == s) for s in secs]
            ax.plot(range(len(secs)), ys, color=col, label={"cap": "cap (max symbol)", "single": "one absent symbol", "mask": "all absent symbols"}[v])
        ax.axhline(0, color=BASE, lw=1); ax.set_title(k, loc="left", fontsize=10)
    for ax in axs[1]: ax.set_xticks(range(len(secs))); ax.set_xticklabels(["16", "32", "64", "128", "frame"]); ax.set_xlabel("section (px)")
    for ax in axs[:, 0]: ax.set_ylabel("net size saving, % of file")
    h, l = axs.flat[0].get_legend_handles_labels()
    fig.legend(h, l, loc="lower right", ncol=3, bbox_to_anchor=(0.99, 1.0))
    title(fig, "Section absent-state collapse, exact in-codec accounting", "Saving on the real rANS symbols and tables minus adaptively coded side info. Positive = smaller file.")
    fig.tight_layout(); save(fig, "section_collapse")

def memory(rows):
    rs = [r for r in rows if r.get("enc_mem_MB")]
    if not rs: return
    cfgs = [c for c in ORDER if any(r["config"] == c for r in rs)] + sorted({r["config"] for r in rs} - set(ORDER))
    fig, axs = plt.subplots(1, 2, figsize=(11, 0.34 * len(cfgs) + 1.4), sharey=True)
    for ax, key, lab in ((axs[0], "enc_mem_MB", "encoder working set, MB (peak over clips)"), (axs[1], "dec_mem_MB", "decoder working set, MB (peak over clips)")):
        vals = [max(float(r[key]) for r in rs if r["config"] == c) for c in cfgs]
        cols = [group_color(c) for c in cfgs]
        ax.barh(range(len(cfgs)), vals, height=0.55, color=cols)
        for y, v in enumerate(vals): ax.annotate(f"{v:,.0f}", (v, y), textcoords="offset points", xytext=(4, 0), va="center", fontsize=7.5)
        ax.set_xlabel(lab); ax.margins(x=0.18); ax.grid(axis="y", visible=False)
    axs[0].set_yticks(range(len(cfgs))); axs[0].set_yticklabels(cfgs); axs[0].invert_yaxis()
    from matplotlib.patches import Patch
    fig.legend([Patch(color=c) for _, c in GROUP_LEGEND], [n for n, _ in GROUP_LEGEND], loc="lower right", ncol=3, bbox_to_anchor=(0.99, 1.0))
    title(fig, "Memory", "Growth of peak RSS while coding 120 frames (input frames and output buffers excluded). ffmpeg rows: whole process peak.")
    fig.tight_layout(); save(fig, "memory")

def frontier(summ, fname="frontier", key="dec_MBps", lab="decode MB/s, 1 thread (all clips)"):
    pts = [(r["config"], float(r[key]), float(r["geomean_ratio"])) for r in summ if int(r["clips"]) == len(CLIPS) and r[key]]
    if len(pts) < 3: return
    pareto = [p for p in pts if not any(q[1] >= p[1] and q[2] >= p[2] and q != p for q in pts)]
    fig, ax = plt.subplots(figsize=(9.5, 6))
    for c, x, y in pts:
        on = (c, x, y) in pareto
        col = group_color(c)
        ax.scatter([x], [y], s=55, color=col if on else SURF, edgecolor=col, linewidth=2, zorder=3)
        if on or c in COMP or c in (BEST, "v0.6", "v0.9"):
            ax.annotate(SHORT.get(c, c), (x, y), textcoords="offset points", xytext=(6, 3), fontsize=7.5, color=INK if on else INK2)
    pf = sorted(pareto, key=lambda p: p[1])
    ax.plot([p[1] for p in pf], [p[2] for p in pf], color=BASE, lw=1, zorder=1)
    ax.set_xscale("log"); ax.set_yscale("log"); plain_log(ax); ax.set_xlabel(lab); ax.set_ylabel("compression ratio (geometric mean)"); ax.margins(0.15)
    from matplotlib.lines import Line2D
    ax.legend([Line2D([], [], marker="o", ls="", color=c) for _, c in GROUP_LEGEND] + [Line2D([], [], marker="o", ls="", mfc=SURF, mec=INK2)],
              [n for n, _ in GROUP_LEGEND] + ["hollow = not on the frontier"], loc="lower left", fontsize=8)
    title(fig, "Ratio vs " + lab.split(",")[0] + ": the frontier", "Filled: nothing else is both faster and smaller. Each configuration alone on its CPU, best of repeats. Unlabelled hollow points: older logos_pack iterations.")
    fig.tight_layout(); save(fig, fname)

def flaw(rows, fname="stress_matrix"):
    if not rows: return
    clips = list(dict.fromkeys(r["clip"] for r in rows))
    cfgs = [c for c in ORDER if any(r["config"] == c for r in rows)] + [c for c in dict.fromkeys(r["config"] for r in rows) if c not in ORDER]
    cell = {(r["config"], r["clip"]): int(r["bytes"]) for r in rows if r["exact"] == "PASS"}
    failed = {(r["config"], r["clip"]) for r in rows if r["exact"] != "PASS"}
    fig, ax = plt.subplots(figsize=(0.95 * len(cfgs) + 2.6, 0.34 * len(clips) + 1.6))
    ax.grid(False)
    for i, k in enumerate(clips):
        best = min(v for (c, kk), v in cell.items() if kk == k)
        for j, c in enumerate(cfgs):
            v = cell.get((c, k))
            if (c, k) in failed:
                ax.add_patch(plt.Rectangle((j - .5 + .02, i - .5 + .02), .96, .96, facecolor=SURF, edgecolor=INK, hatch="////", lw=0.8))
                ax.text(j, i, "FAIL", ha="center", va="center", fontsize=7, fontweight="bold", color=INK, bbox=dict(boxstyle="square,pad=0.1", fc=SURF, ec="none")); continue
            if v is None:
                ax.add_patch(plt.Rectangle((j - .5, i - .5), 1, 1, color="#f4f4f4")); ax.text(j, i, "–", ha="center", va="center", color=INK2); continue
            rel = v / best
            f = min(1, math.log(rel) / math.log(8))
            colr = BLUES(0.05 + 0.95 * f)
            ax.add_patch(plt.Rectangle((j - .5 + .02, i - .5 + .02), .96, .96, color=colr, lw=0))
            lum = 0.2126 * colr[0] + 0.7152 * colr[1] + 0.0722 * colr[2]
            ax.text(j, i, "best" if v == best else (f"×{rel:.2f}" if rel < 10 else f"×{rel:.0f}"), ha="center", va="center", fontsize=7.5,
                    color="#ffffff" if lum < 0.5 else "#0b0b0b", fontweight="bold" if v == best else "normal")
    ax.set_xlim(-.5, len(cfgs) - .5); ax.set_ylim(len(clips) - .5, -.5)
    ax.set_xticks(range(len(cfgs))); ax.set_xticklabels([SHORT.get(c, c) for c in cfgs], rotation=40, ha="left"); ax.xaxis.tick_top()
    ax.set_yticks(range(len(clips))); ax.set_yticklabels(clips)
    for sp in ax.spines.values(): sp.set_visible(False)
    ax.tick_params(length=0)
    for j in range(1, len(cfgs)):  # group separators: logos_pack | inter-frame | intra-only
        if group_color(cfgs[j]) != group_color(cfgs[j - 1]): ax.axvline(j - .5, color=INK, lw=1.2)
    title(fig, "Stress clips: size relative to the best codec on each clip", "One synthetic mechanism per row; darker = further from the best (log shade, ×8 = darkest). FAIL = decoded output not identical to the input (md5/memcmp).")
    save(fig, fname)



def flaw_rank(rows, fname="stress_gaps", ours=None):
    """per stress clip: logos_pack's best current configuration vs the best other codec (diverging, log scale)"""
    if not rows: return
    ours = ours or ["v0.10-dev+hist17", "v0.10-dev+h17+S1"]
    ok = [r for r in rows if r["exact"] == "PASS"]
    clips = list(dict.fromkeys(r["clip"] for r in rows))
    data = []
    for k in clips:
        lg = [r for r in ok if r["clip"] == k and r["config"] in ours]
        cm = [r for r in ok if r["clip"] == k and r["config"] in COMP]
        if not lg or not cm: continue
        a = min(lg, key=lambda r: int(r["bytes"])); b = min(cm, key=lambda r: int(r["bytes"]))
        data.append((k, int(a["bytes"]) / int(b["bytes"]), SHORT.get(b["config"], b["config"])))
    data.sort(key=lambda d: -d[1])
    fig, ax = plt.subplots(figsize=(9, 0.3 * len(data) + 1.4))
    ys = range(len(data))
    for y, (k, v, who) in zip(ys, data):
        col = S2 if v > 1 else S1
        ax.barh([y], [math.log2(v)], height=0.6, color=col)
        ax.annotate(f"×{v:.2f} vs {who}", (max(0, math.log2(v)), y), textcoords="offset points", xytext=(5, 0), ha="left", va="center", fontsize=7.5)
    ax.axvline(0, color=INK2, lw=1)
    ax.set_yticks(list(ys)); ax.set_yticklabels([d[0] for d in data]); ax.invert_yaxis()
    lo, hi = min(math.log2(d[1]) for d in data), max(math.log2(d[1]) for d in data)
    ticks = [t for t in (-3, -2, -1, 0, 1, 2, 3, 4) if lo - 1 <= t <= hi + 1]
    ax.set_xticks(ticks); ax.set_xticklabels([f"×{2 ** t:g}" for t in ticks]); ax.set_xlim(min(lo, 0) - 0.4, hi + 1.9)
    ax.set_xlabel("logos_pack size / best other codec's size (log scale)"); ax.grid(axis="y", visible=False)
    from matplotlib.patches import Patch
    ax.legend([Patch(color=S2), Patch(color=S1)], ["logos_pack larger (loses)", "logos_pack smaller (wins)"], loc="lower right", fontsize=8)
    title(fig, "Where logos_pack loses and wins, by mechanism", "Stress clips. logos_pack = smaller of v0.10-dev hist 17 (9 slices / 1 slice); other = smallest exact reference codec.")
    fig.tight_layout(); save(fig, fname)

m = load("matrix.csv")
if m:
    heat(m, "ratio", "matrix_ratio", "Compression ratio by iteration and clip", "Cell shade relative to the best in each column; bold = best. 120 frames.", fmt="{:.1f}", log=True)
    heat(m, "enc_MBps", "matrix_encode", "Encode throughput, MB/s, 1 thread", "Shade on a log scale per column; bold = fastest.", fmt="{:.0f}", log=True)
    heat(m, "dec_MBps", "matrix_decode", "Decode throughput, MB/s, 1 thread", "Shade on a log scale per column; bold = fastest.", fmt="{:.0f}", log=True)
    tradeoff(m, "dec_MBps", "tradeoff_decode", "decode MB/s, 1 thread")
    tradeoff(m, "enc_MBps", "tradeoff_encode", "encode MB/s, 1 thread")
    memory(m)
ms = load("matrix_summary.csv")
frontier(ms); frontier(ms, "frontier_encode", "enc_MBps", "encode MB/s, 1 thread (all clips)")
st_rows = load("stress.csv"); flaw(st_rows); flaw_rank(st_rows)
evolution(load("matrix_summary.csv"))
sw = load("sweep.csv"); sweep_hist(sw); sweep_pc(sw)
slices(load("threads.csv"))
tiers(load("threads_summary.csv"))
section(load("section_collapse.csv"))
