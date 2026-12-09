"""V1 charts from tests/bench/results/v1/ -> tests/bench/charts/q11..q16 (.png + .svg). Same style as plot.py.
One question per chart:
  q11_mem_frontier  What does decoder memory buy in bytes, per resolution class? (answers the mem_limit default)
  q12_v1_ratio      How does the codec do on the unseen V1 clips (4K, 8K, tall screens, 10-bit, HDR)?
  q13_v1_version    Did header coding + the memory cap (v10split -> current) hold on unseen data?
  q14_v1_modes      What do the fast presets and the value-map modes cost on unseen data?
  q15_speed_res     How do encode / decode speed scale with resolution, at 1 and 4 threads?
  q16_mem_res       How much memory does the decoder allocate vs touch, per resolution, against the 1 GiB default?
Every number is in results/v1/*.csv (table view)."""
import csv, math, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
import matplotlib.ticker
# style: same values as plot.py (copied, so importing does not re-run plot.py's charts)
INK, INK2, GRID, BASE, SURF = "#191919", "#666666", "#e7e7e7", "#c2c2c2", "#ffffff"
S1, S2, S3, NEUTRAL = "#257de0", "#f47230", "#00b894", "#8a8a8a"
HERE0 = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE0, '..', 'charts')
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


S4 = "#f2a600"  # categorical slot 4 (yellow) of the same validated palette
HERE = os.path.dirname(os.path.abspath(__file__))
V1 = os.path.join(HERE, "..", "results", "v1")
CAT = {"crowdrun": "camera", "meridiantalk": "camera", "smithy": "camera", "sparkselevator": "camera", "neon": "camera",
       "motorcycle": "camera", "nocturne": "camera", "mosaic8k": "camera",
       "meridianshore": "camera, HDR (PQ)", "sparkswelding": "camera, HDR (PQ)",
       "appbrowsing": "screen", "photobrowsing": "screen", "maps": "screen",
       "starcraft": "game / CG / graphics", "cosmos": "game / CG / graphics", "carmixed": "game / CG / graphics"}
CATS = [("camera", S1), ("camera, HDR (PQ)", S2), ("screen", S3), ("game / CG / graphics", S4)]
CCOL = dict(CATS)


def base_name(clip):
    return clip.rsplit("_", 1)[0] if "x" in clip.rsplit("_", 1)[-1] else clip


def load(sub, f="tune_cells.csv"):
    p = os.path.join(V1, sub, f)
    return list(csv.DictReader(open(p))) if os.path.exists(p) else []


def gm(v):
    return (math.exp(sum(math.log(x) for x in v) / len(v)) - 1) * 100 if v else float("nan")


def cat_legend(ax, loc="lower right"):
    from matplotlib.patches import Patch
    ax.legend(handles=[Patch(color=c, label=n) for n, c in CATS], loc=loc, fontsize=8)


# ---------------- q11: memory frontier ----------------
PANEL_LINE = ["panel_off", "panel_4", "panel_8", "base", "panel_32", "nobud_p16"]
HIST_LINE = ["hist_off", "hist_14", "base", "hist_20"]
SHORTV = {"panel_off": "P0", "panel_4": "P4", "panel_8": "P8", "panel_32": "P32", "hist_off": "h0", "hist_14": "h14",
          "hist_20": "h20", "base": "default", "big": "h20 P32", "mem_2g": "2 GiB", "mem_4g": "4 GiB", "mem_none": "no limit",
          "nobud_1g": "no budget", "nobud_2g": "no budget, 2 GiB", "nobud_none": "no budget/limit", "nobud_p32": "no budget, P32", "nobud_p16": "P16"}


def q11():
    small = load("mem_small"); k4 = load("mem_4k") or load("hires_4k"); k8 = load("mem_8k") or load("hires_8k")
    k4s = load("hires_4kscr")
    tall = {"appbrowsing", "photobrowsing", "maps"}
    panels = [("≤ 1080p: 8 clips, 60 frames", [r for r in small if base_name(r["clip"]) not in tall]),
              ("tall screens: 3 clips, 60 frames", [r for r in small if base_name(r["clip"]) in tall]),
              ("4K camera: 4 clips, 30 frames", k4), ("4K screen mosaic: 60 frames", k4s),
              ("8K mosaic: 1 clip, 10 frames", k8)]
    panels = [p for p in panels if p[1]]
    if not panels:
        return
    fig, axs = plt.subplots(1, len(panels), figsize=(3.3 * len(panels), 4.4), sharey=True)
    axs = [axs] if len(panels) == 1 else list(axs)
    out = []
    for ax, (name, rows) in zip(axs, panels):
        base = {r["clip"]: int(r["bytes"]) for r in rows if r["variant"] == "base" and r["status"] == "PASS"}
        pt = {}
        for v in dict.fromkeys(r["variant"] for r in rows):
            rs = [r for r in rows if r["variant"] == v and r["status"] == "PASS" and r["clip"] in base]
            if not rs:
                continue
            mem = math.exp(sum(math.log(float(r["dec_mib"])) for r in rs) / len(rs))
            d = gm([int(r["bytes"]) / base[r["clip"]] for r in rs])
            hp = "/".join(sorted({f"h{r['key_hist']}P{r['key_panel']}" for r in rs}))
            pt[v] = (mem, d)
            out.append(dict(panel=name, variant=v, dec_mib_geomean=f"{mem:.1f}", size_vs_base_pct=f"{d:+.3f}",
                            used_hist_panel=hp, clips=len(rs)))
        ax.axhline(0, color=BASE, lw=1)
        ax.axvline(1024, color=NEUTRAL, lw=1, ls=(0, (3, 3)))
        ax.text(1024, 0.02, " 1 GiB", transform=ax.get_xaxis_transform(), color=INK2, fontsize=7.5)
        for line, col, lab in ((PANEL_LINE, S1, "panel frames"), (HIST_LINE, S2, "history store")):
            ps = [(v, pt[v]) for v in line if v in pt]
            if len(ps) > 1:
                ax.plot([p[1][0] for p in ps], [p[1][1] for p in ps], color=col, lw=2, marker="o", ms=6, mec=SURF, mew=1.5,
                        label=lab, zorder=3)
                for v, (x, y) in ps:
                    if v != "base":
                        ax.annotate(SHORTV[v], (x, y), xytext=(0, 7), textcoords="offset points", fontsize=7, color=INK2, ha="center")
        extra = [v for v in pt if v not in PANEL_LINE + HIST_LINE]
        if extra:
            ax.scatter([pt[v][0] for v in extra], [pt[v][1] for v in extra], s=36, marker="D", color=S3, edgecolor=SURF,
                       linewidth=1.5, zorder=4, label="limit / budget / both")
            for i, v in enumerate(sorted(extra, key=lambda v: pt[v][0])):
                ax.annotate(SHORTV.get(v, v), pt[v], xytext=(5, -11 if i % 2 else 5), textcoords="offset points", fontsize=6.5, color=INK2)
        if "base" in pt:
            ax.scatter([pt["base"][0]], [0], s=60, color=INK, zorder=5)
            ax.annotate("default", (pt["base"][0], 0), xytext=(0, -13), textcoords="offset points", fontsize=7.5,
                        fontweight="bold", color=INK, ha="center")
        ax.set_xscale("log"); plain_log(ax, "x")
        ax.set_title(name, fontsize=9, color=INK, loc="left")
        ax.set_xlabel("decoder allocation, MiB")
    axs[0].set_yscale("symlog", linthresh=0.1, linscale=1.0)
    axs[0].set_yticks([-0.1, -0.05, 0, 0.05, 0.1, 1, 5])
    axs[0].yaxis.set_major_formatter(matplotlib.ticker.FuncFormatter(lambda v, _: f"{v:+g}%" if v else "0"))
    axs[0].set_ylabel("size vs default, geomean (lower = smaller)\nsymlog: linear within ±0.1%")
    axs[0].legend(loc="upper right", fontsize=7.5)
    title(fig, "Extra decoder memory buys almost nothing; turning the panel off is what costs",
          "Each point is one setting: x = counted decoder allocation (geomean over clips), y = size change vs the shipped "
          "defaults (hist 17, panel 16, 1 GiB)")
    fig.tight_layout()
    save(fig, "q11_mem_frontier")
    with open(os.path.join(V1, "q11_mem_frontier.csv"), "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=list(out[0])); w.writeheader(); w.writerows(out)


# ---------------- q12: ratio per clip ----------------
def q12():
    rows = [r for sub in ("mem_small", "mem_4k", "mem_8k") for r in load(sub) if r["variant"] == "base" and r["status"] == "PASS"]
    if not rows:
        return
    rows.sort(key=lambda r: int(r["raw"]) / int(r["bytes"]))
    fig, ax = plt.subplots(figsize=(8, 0.32 * len(rows) + 1.2))
    y = range(len(rows))
    rat = [int(r["raw"]) / int(r["bytes"]) for r in rows]
    ax.barh(list(y), rat, height=0.7, color=[CCOL[CAT[base_name(r["clip"])]] for r in rows], edgecolor=SURF, linewidth=2)
    for i, (r, v) in enumerate(zip(rows, rat)):
        ax.text(v * 1.04, i, f"{v:.1f}:1", va="center", fontsize=8, color=INK)
    ax.set_yticks(list(y)); ax.set_yticklabels([f"{base_name(r['clip'])}  {r['W']}×{r['H']}" for r in rows], fontsize=8)
    ax.set_xscale("log"); plain_log(ax, "x"); ax.grid(axis="y", visible=False)
    ax.set_xlabel("compression ratio (raw ÷ coded), log scale")
    cat_legend(ax)
    title(fig, "V1 held-out clips: screen content compresses 10–100× more than camera footage",
          "Shipped defaults (hist 17, panel 16, 1 GiB, auto slices). 10-bit sources truncated to 8 bits; every cell verified lossless")
    save(fig, "q12_v1_ratio")


# ---------------- q13: version step ----------------
def q13():
    cur = {r["clip"]: r for sub in ("mem_small", "mem_4k") for r in load(sub) if r["variant"] == "base" and r["status"] == "PASS"}
    old = {r["clip"]: r for sub in ("ver_split_small", "ver_split_4k") for r in load(sub) if r["status"] == "PASS"}
    ks = [k for k in cur if k in old]
    if not ks:
        return
    d = {k: (int(cur[k]["bytes"]) / int(old[k]["bytes"]) - 1) * 100 for k in ks}
    ks.sort(key=lambda k: d[k])
    fig, ax = plt.subplots(figsize=(8, 0.32 * len(ks) + 1.2))
    ax.barh(range(len(ks)), [d[k] for k in ks], height=0.7, color=[CCOL[CAT[base_name(k)]] for k in ks], edgecolor=SURF, linewidth=2)
    ax.axvline(0, color=BASE, lw=1)
    for i, k in enumerate(ks):
        ax.text(d[k] + (0.02 if d[k] >= 0 else -0.02), i, f"{d[k]:+.2f}%", va="center", ha="left" if d[k] >= 0 else "right", fontsize=8, color=INK)
    ax.set_yticks(range(len(ks))); ax.set_yticklabels([base_name(k) for k in ks], fontsize=8); ax.grid(axis="y", visible=False)
    lo = min(d.values()); hi = max(d.values()); pad = 0.25 * (hi - lo + 0.1)
    ax.set_xlim(min(lo, 0) - pad, max(hi, 0) + pad)
    ax.set_xlabel("size change, current vs v10split, % (negative = smaller)")
    cat_legend(ax, "lower right")
    title(fig, f"Header coding on unseen clips: geomean {gm([1 + d[k] / 100 for k in ks]):+.2f}%",
          "v10split -> current (indexed + entropy-coded tile headers, memory cap). Same settings, same clips")
    save(fig, "q13_v1_version")
    with open(os.path.join(V1, "q13_v1_version.csv"), "w", newline="") as f:
        w = csv.writer(f); w.writerow(["clip", "v10split_bytes", "current_bytes", "change_pct"])
        for k in ks: w.writerow([k, old[k]["bytes"], cur[k]["bytes"], f"{d[k]:+.3f}"])


# ---------------- q14: modes ----------------
def q14():
    rows = load("modes_small") + load("modes_4k")
    if not rows:
        return
    base = {r["clip"]: int(r["bytes"]) for r in rows if r["variant"] == "base"}
    vs = [("fast1", S1, "o"), ("fast2", S2, "s"), ("vmap_on", S3, "D"), ("vmap_off", S4, "^")]
    clips = sorted(base, key=lambda k: CAT[base_name(k)] + k)
    fig, ax = plt.subplots(figsize=(8, 0.34 * len(clips) + 1.4))
    ax.axvline(0, color=BASE, lw=1)
    for v, col, m in vs:
        pts = [(clips.index(r["clip"]), (int(r["bytes"]) / base[r["clip"]] - 1) * 100) for r in rows
               if r["variant"] == v and r["status"] == "PASS" and r["clip"] in base]
        g = gm([1 + p[1] / 100 for p in pts])
        ax.scatter([p[1] for p in pts], [p[0] for p in pts], s=40, marker=m, color=col, edgecolor=SURF, linewidth=1.5,
                   label=f"{v} (geomean {g:+.2f}%)", zorder=3)
    ax.set_yticks(range(len(clips))); ax.set_yticklabels([base_name(k) for k in clips], fontsize=8)
    ax.set_xscale("symlog", linthresh=1); ax.set_xticks([0, 0.5, 1, 2, 5, 10]); ax.xaxis.set_major_formatter(matplotlib.ticker.FuncFormatter(lambda v, _: f"+{v:g}%" if v else "0")); ax.set_xlabel("size vs default (trial value map, full search), % — symlog")
    ax.legend(loc="lower right", fontsize=8)
    title(fig, "Encoder modes on unseen clips", "fast presets trade size for encode time; vmap 0 (trial) should never lose to on/off")
    save(fig, "q14_v1_modes")


# ---------------- q15 / q16: speed and memory vs resolution ----------------
def q15_16():
    p = os.path.join(V1, "speed_res.csv")
    if not os.path.exists(p):
        return
    rows = [r for r in csv.DictReader(open(p)) if r["status"] == "PASS"]
    fig, axs = plt.subplots(1, 2, figsize=(10, 4))
    for ax, key, lab in ((axs[0], "enc_fps", "encode"), (axs[1], "dec_fps", "decode")):
        for t, col in (("1", S1), ("4", S2)):
            rs = sorted((r for r in rows if r["threads"] == t), key=lambda r: int(r["W"]) * int(r["H"]))
            x = [int(r["W"]) * int(r["H"]) / 1e6 for r in rs]; y = [float(r[key]) for r in rs]
            ax.plot(x, y, color=col, lw=2, marker="o", ms=6, mec=SURF, mew=1.5, label=f"{t} thread{'s' if t != '1' else ''}")
            for xi, yi, r in zip(x, y, rs):
                if t == "1":
                    ax.annotate(base_name(r["clip"]), (xi, yi), xytext=(4, -10), textcoords="offset points", fontsize=6.5, color=INK2)
        ax.set_xscale("log"); ax.set_yscale("log"); plain_log(ax)
        ax.set_xlabel("frame size, megapixels"); ax.set_ylabel(f"{lab} frames / s"); ax.set_title(lab, loc="left", fontsize=9)
        ax.legend(fontsize=8)
    title(fig, "Speed falls with pixels; content moves it as much as resolution does",
          "Default config, one job at a time, best of 2, first 20 frames. Both axes log")
    fig.tight_layout(); save(fig, "q15_speed_res")

    fig, ax = plt.subplots(figsize=(7, 4))
    rs = sorted((r for r in rows if r["threads"] == "1"), key=lambda r: int(r["W"]) * int(r["H"]))
    x = [int(r["W"]) * int(r["H"]) / 1e6 for r in rs]
    ax.plot(x, [float(r["dec_mib"]) for r in rs], color=S1, lw=2, marker="o", ms=6, mec=SURF, mew=1.5, label="allocated (counted by the cap)")
    ax.plot(x, [float(r["dec_rss_mb"]) for r in rs], color=S2, lw=2, marker="s", ms=6, mec=SURF, mew=1.5, label="touched (peak RSS growth)")
    ax.axhline(1024, color=NEUTRAL, lw=1, ls=(0, (3, 3))); ax.text(x[0], 1024, " 1 GiB default limit", va="bottom", fontsize=7.5, color=INK2)
    for xi, r in zip(x, rs):
        ax.annotate(f"h{r['key_hist']}P{r['key_panel']}", (xi, float(r["dec_mib"])), xytext=(4, 4), textcoords="offset points", fontsize=7, color=INK2)
    ax.set_xscale("log"); ax.set_yscale("log"); plain_log(ax)
    ax.set_xlabel("frame size, megapixels"); ax.set_ylabel("decoder memory, MiB"); ax.legend(fontsize=8, loc="upper left")
    title(fig, "Decoder memory vs resolution at the defaults",
          "The cap counts allocation; the history store is mostly untouched on short clips, so RSS sits well below it")
    save(fig, "q16_mem_res")


if __name__ == "__main__":
    q11(); q12(); q13(); q14(); q15_16()


# ---------------- q17 / q18: tuning-matrix heat maps ----------------
def _heat(rows, fname, ttl, sub, group_order=None):
    import numpy as np
    from matplotlib.colors import LinearSegmentedColormap, SymLogNorm
    vs = [v for v in dict.fromkeys(r["variant"] for r in rows) if v != "base"]
    def gkey(r): return (group_order.index(r["group"]) if group_order and r["group"] in group_order else 0)
    cl = sorted(dict.fromkeys(r["clip"] for r in rows), key=lambda k: (gkey(next(r for r in rows if r["clip"] == k)), k))
    cell = {(r["variant"], r["clip"]): float(r["vs_base_pct"]) for r in rows if r.get("vs_base_pct") not in ("", None)}
    M = np.array([[cell.get((v, k), np.nan) for k in cl] for v in vs])
    cmap = LinearSegmentedColormap.from_list("div", ["#0f4a96", "#519ced", "#cce3fd", "#efefef", "#fbd3bd", "#f47230", "#a3420f"])
    cmap.set_bad("#ffffff")
    norm = SymLogNorm(linthresh=0.1, linscale=1.0, vmin=-5, vmax=5, base=10)
    fig, ax = plt.subplots(figsize=(0.3 * len(cl) + 3.2, 0.3 * len(vs) + 2.2))
    ax.grid(False)
    im = ax.imshow(M, cmap=cmap, norm=norm, aspect="auto", interpolation="nearest")
    for i in range(len(vs)):
        for j in range(len(cl)):
            v = M[i, j]
            if not np.isnan(v) and abs(v) >= 0.5:
                ax.text(j, i, f"{v:+.0f}" if abs(v) >= 9.5 else f"{v:+.1f}", ha="center", va="center", fontsize=5.5,
                        color="#ffffff" if abs(v) >= 2 else INK)
    ax.set_xticks(range(len(cl))); ax.set_xticklabels([base_name(k) for k in cl], rotation=60, ha="right", fontsize=7)
    ax.set_yticks(range(len(vs))); ax.set_yticklabels(vs, fontsize=7.5)
    ax.set_xticks(np.arange(-.5, len(cl), 1), minor=True); ax.set_yticks(np.arange(-.5, len(vs), 1), minor=True)
    ax.grid(which="minor", color=SURF, linewidth=1.5); ax.tick_params(which="minor", length=0)
    if group_order:  # separators between clip groups
        gs = [gkey(next(r for r in rows if r["clip"] == k)) for k in cl]
        for j in range(1, len(cl)):
            if gs[j] != gs[j - 1]: ax.axvline(j - .5, color=INK, lw=1.2)
    cb = fig.colorbar(im, ax=ax, fraction=0.025, pad=0.01, ticks=[-5, -1, -0.1, 0, 0.1, 1, 5])
    cb.ax.set_yticklabels(["−5%", "−1%", "−0.1%", "0", "+0.1%", "+1%", "+5%"], fontsize=7); cb.outline.set_visible(False)
    cb.set_label("size vs shipped settings (blue = smaller)", fontsize=8, color=INK2)
    title(fig, ttl, sub)
    save(fig, fname)


def q17():
    p = os.path.join(HERE, "..", "results", "tune_cells.csv")
    if os.path.exists(p):
        rows = list(csv.DictReader(open(p)))
        _heat(rows, "q17_tune_heatmap", "Tuning matrix: every encoder knob, one step each way, on every clip",
              "v10sk, ≤120 frames, h17, 1 slice. Left of the line: the 10 tuning clips (+ value-mapped); right: 24 synthetic "
              "stress clips (held out). Numbers on cells with |Δ| ≥ 0.5%", ["tuned", "held-out"])


def q18():
    rows = []
    for sub in ("mem_small", "modes_small", "hires_4k", "hires_4kscr", "hires_8k"):
        for r in load(sub):
            r = dict(r); r["group"] = sub.split("_")[0] if not sub.startswith("hires") else "hires"
            rows.append(r)
    if rows:
        _heat(rows, "q18_v1_heatmap", "V1 matrix on unseen clips: memory, presets and high-resolution variants",
              "AOM CTC 4:4:4 sources none of the constants were tuned on. Left: ≤ 1080p and tall screens (60 frames); right: "
              "4K / 8K (10–60 frames). Empty = not run at that size", ["mem", "modes", "hires"])


if __name__ == "__main__":
    q17(); q18()
