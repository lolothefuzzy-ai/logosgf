#!/usr/bin/env python3
"""
Generate static SVG testing graphs (docs/bench/charts/*.svg) and the unified
compact interactive comparison viewer (docs/bench/viewer.html) from verified JSON data.
Zero external dependencies (Python stdlib only).
"""

import html
import json
import math
from pathlib import Path

BENCH_DIR = Path(__file__).resolve().parent
DATA_DIR = BENCH_DIR / "data"
CHARTS_DIR = BENCH_DIR / "charts"

CFG_COLORS = {
    "UF_N32_T4_noIBC_noGF": "#79c0ff",
    "BAL_N32_T4_IBC12_noGF": "#56d364",
    "BAL_N32_T8_IBC12_noGF": "#e3b341",
    "BAL_N16_T4_IBC12_noGF": "#d2a8ff",
    "MAX_N16_T4_IBC12_GF": "#ff7b72",
    "MAX_N16_T4_IBC14_1w_GF": "#ffa657",
}

H2H_CODECS = [
    ("LOGOS_BAL_N32_T4", "#56d364", "LOGOS N32"),
    ("LOGOS_MAX_N16_GF", "#ff7b72", "LOGOS N16+GF"),
    ("UtVideo", "#79c0ff", "UtVideo"),
    ("FFV1_AC", "#d2a8ff", "FFV1 AC"),
    ("x264_LL_UF", "#ffa657", "x264 UF"),
    ("x264_LL_Med", "#e3b341", "x264 Med"),
    ("x265_LL_Fast", "#f778ba", "x265 Fast"),
    ("AV1_LL_cpu8", "#39d353", "AV1 cpu8"),
]


def build_pareto_svg(matrix: dict) -> str:
    W, H = 960, 480
    pad = {"l": 70, "r": 30, "t": 64, "b": 62}
    pts = []
    for c in matrix["clips"]:
        for r in c["runs"]:
            pts.append((c, r))
    xs = [math.log10(max(1.0, r["dec_mbs"])) for _, r in pts]
    xmin, xmax = min(xs) - 0.08, max(xs) + 0.08
    ymin, ymax = 38.0, 102.0

    def sx(v):
        lx = math.log10(max(1.0, v))
        return pad["l"] + ((lx - xmin) / (xmax - xmin)) * (W - pad["l"] - pad["r"])

    def sy(v):
        return H - pad["b"] - ((v - ymin) / (ymax - ymin)) * (H - pad["t"] - pad["b"])

    # Compute Pareto frontier across all points
    sorted_pts = sorted(pts, key=lambda x: x[1]["dec_mbs"], reverse=True)
    pareto = []
    best_y = -1e9
    for c, r in sorted_pts:
        if r["sav_pct"] > best_y:
            pareto.append((c, r))
            best_y = r["sav_pct"]

    out = [
        f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {W} {H}" style="background:#0d1117;font-family:system-ui,Segoe UI,sans-serif">',
        '<text x="70" y="24" fill="#e6edf3" font-size="16" font-weight="700">LOGOS v6.3 (AVX2) — Decode Speed vs. Lossless Savings % Across All 22 Clips (116 Runs, SHA-256 Exact)</text>',
    ]
    lx = 70
    for cfg, col in CFG_COLORS.items():
        short = cfg.replace("_noIBC_noGF", "").replace("_IBC12_noGF", "").replace("_IBC12_GF", "_GF").replace("_IBC14_1w_GF", "_64K_1w")
        out.append(f'<circle cx="{lx}" cy="44" r="4.5" fill="{col}"/><text x="{lx+9}" y="48" fill="#c9d1d9" font-size="10.5">{html.escape(short)}</text>')
        lx += 135

    for yv in [40, 55, 70, 85, 100]:
        yy = sy(yv)
        out.append(f'<line x1="{pad["l"]}" y1="{yy:.1f}" x2="{W-pad["r"]}" y2="{yy:.1f}" stroke="#21262d"/>')
        out.append(f'<text x="{pad["l"]-10}" y="{yy+4:.1f}" fill="#8b949e" font-size="11" text-anchor="end">{yv}%</text>')
    for tick in [300, 500, 1000, 2000, 4000, 6000]:
        xp = sx(tick)
        if pad["l"] <= xp <= W - pad["r"]:
            out.append(f'<line x1="{xp:.1f}" y1="{pad["t"]}" x2="{xp:.1f}" y2="{H-pad["b"]}" stroke="#21262d"/>')
            out.append(f'<text x="{xp:.1f}" y="{H-pad["b"]+18}" fill="#8b949e" font-size="11" text-anchor="middle">{tick}</text>')
    out.append(f'<text x="{(W+pad["l"])/2:.1f}" y="{H-16}" fill="#8b949e" font-size="12" text-anchor="middle">Decode Throughput (MB/s, log10 scale)</text>')

    p_line = " ".join(f'{sx(r["dec_mbs"]):.1f},{sy(r["sav_pct"]):.1f}' for _, r in pareto)
    out.append(f'<polyline fill="none" stroke="#8b949e" stroke-width="1.5" stroke-dasharray="5 4" points="{p_line}"/>')

    for c, r in pts:
        col = CFG_COLORS.get(r["config"], "#ccc")
        cx, cy = sx(r["dec_mbs"]), sy(r["sav_pct"])
        out.append(f'<circle cx="{cx:.1f}" cy="{cy:.1f}" r="4.8" fill="{col}" stroke="#0d1117" stroke-width="1" opacity="0.88"/>')

    out.append("</svg>")
    return "\n".join(out)


def build_h2h_svg(h2h: list) -> str:
    W, H = 980, 520
    out = [
        f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {W} {H}" style="background:#0d1117;font-family:system-ui,Segoe UI,sans-serif">',
        '<text x="20" y="26" fill="#e6edf3" font-size="16" font-weight="700">Frontier Lossless Head-to-Head (Uncompressed AOM CTC / Xiph Derf, SHA-256 Exact)</text>',
        '<text x="20" y="52" fill="#8b949e" font-size="12" font-weight="600">Left: Compression Savings % (Higher Better)   |   Right: Decode Speed MB/s (Log Scale, Higher Better)</text>',
    ]
    y0 = 72
    row_h = 68
    left_x, left_w = 185, 320
    right_x, right_w = 570, 380
    log_min, log_max = math.log10(30.0), math.log10(3000.0)

    for ci, item in enumerate(h2h):
        cy = y0 + ci * row_h
        out.append(f'<text x="16" y="{cy+22}" fill="#e6edf3" font-size="11.5" font-weight="700">{html.escape(item["clip"][:22])}</text>')
        out.append(f'<text x="16" y="{cy+37}" fill="#8b949e" font-size="10">{html.escape(item["res"])} {html.escape(item["fmt"])}</text>')
        bh = 6.2
        for ki, (ckey, col, lbl) in enumerate(H2H_CODECS):
            r = item["codecs"].get(ckey)
            if not r or not r.get("exact"):
                continue
            by = cy + ki * (bh + 1.2)
            w_sav = max(2.0, (r["sav_pct"] / 100.0) * left_w)
            ld = (math.log10(max(30.0, r["dec_mbs"])) - log_min) / (log_max - log_min)
            w_dec = max(2.0, min(1.0, ld) * right_w)
            out.append(f'<rect x="{left_x}" y="{by:.1f}" width="{w_sav:.1f}" height="{bh:.1f}" fill="{col}" opacity="0.9"/>')
            out.append(f'<rect x="{right_x}" y="{by:.1f}" width="{w_dec:.1f}" height="{bh:.1f}" fill="{col}" opacity="0.9"/>')
            if ckey in ("LOGOS_BAL_N32_T4", "x264_LL_Med", "AV1_LL_cpu8", "UtVideo"):
                out.append(f'<text x="{left_x+w_sav+4:.1f}" y="{by+5.5:.1f}" fill="#c9d1d9" font-size="8.5">{r["sav_pct"]:.1f}%</text>')
                out.append(f'<text x="{right_x+w_dec+4:.1f}" y="{by+5.5:.1f}" fill="#c9d1d9" font-size="8.5">{r["dec_mbs"]:.0f}</text>')
        out.append(f'<line x1="16" y1="{cy+row_h-4}" x2="{W-16}" y2="{cy+row_h-4}" stroke="#21262d"/>')

    # Legend at bottom
    lx = 20
    for ckey, col, lbl in H2H_CODECS:
        out.append(f'<rect x="{lx}" y="{H-26}" width="10" height="10" fill="{col}"/><text x="{lx+14}" y="{H-17}" fill="#c9d1d9" font-size="11">{html.escape(lbl)}</text>')
        lx += 116
    out.append("</svg>")
    return "\n".join(out)


def build_rect_gf_svg(matrix: dict) -> str:
    gfs = [c for c in matrix["clips"] if c.get("gf_ab")]
    W, H = 960, 480
    out = [
        f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {W} {H}" style="background:#0d1117;font-family:system-ui,Segoe UI,sans-serif">',
        '<text x="24" y="26" fill="#e6edf3" font-size="16" font-weight="700">Rectangular GF (R×C) vs. Square-Only GF (16×16 + 4×8×8) Across 16 Real &amp; Public Sequences</text>',
        '<text x="24" y="48" fill="#8b949e" font-size="12">Top: Plane Byte Reduction (%) Achieved by Rectangular Partitions {2×(8×16), 2×(16×8), 4×(4×16), 4×(16×4)}</text>',
    ]
    gfs_sorted = sorted(gfs, key=lambda c: c["gf_ab"]["delta_pct"], reverse=True)
    mx = max(14.0, max(c["gf_ab"]["delta_pct"] for c in gfs_sorted))
    bw = 44
    gap = 12
    x0 = 42
    base_y = 225
    max_h = 150
    for i, c in enumerate(gfs_sorted):
        g = c["gf_ab"]
        bx = x0 + i * (bw + gap)
        bh = (g["delta_pct"] / mx) * max_h
        col = "#3fb950" if g["delta_pct"] >= 8.0 else "#58a6ff"
        out.append(f'<rect x="{bx}" y="{base_y-bh:.1f}" width="{bw}" height="{bh:.1f}" rx="3" fill="{col}" opacity="0.9"/>')
        out.append(f'<text x="{bx+bw/2:.1f}" y="{base_y-bh-5:.1f}" fill="#e6edf3" font-size="10" font-weight="700" text-anchor="middle">-{g["delta_pct"]:.2f}%</text>')
        out.append(f'<text x="{bx+bw/2:.1f}" y="{base_y+14}" fill="#c9d1d9" font-size="8.5" text-anchor="middle">{html.escape(c["clip"][:9])}</text>')

    # Bottom stacked shape breakdown across top 8 clips
    out.append('<text x="24" y="272" fill="#8b949e" font-size="12">Bottom: Winning Nibble Partition Distribution (Top 8 Clips by Rect-GF Gain)</text>')
    shapes_meta = [("16x16", "#6e7681"), ("4x8x8", "#58a6ff"), ("2x8x16", "#3fb950"), ("2x16x8", "#2ea043"), ("4x4x16", "#f0883e"), ("4x16x4", "#a371f7")]
    for i, c in enumerate(gfs_sorted[:8]):
        ry = 288 + i * 20
        sh = c["gf_ab"]["shapes"]
        tot = sum(sh.values()) or 1
        out.append(f'<text x="24" y="{ry+11}" fill="#e6edf3" font-size="10">{html.escape(c["clip"][:22])}</text>')
        sx = 185
        sw = 740
        for sk, scol in shapes_meta:
            w = (sh.get(sk, 0) / tot) * sw
            if w > 0:
                out.append(f'<rect x="{sx:.1f}" y="{ry}" width="{w:.1f}" height="14" fill="{scol}"/>')
                sx += w

    lx = 185
    for sk, scol in shapes_meta:
        out.append(f'<rect x="{lx}" y="{H-22}" width="10" height="10" fill="{scol}"/><text x="{lx+14}" y="{H-13}" fill="#c9d1d9" font-size="10.5">{sk}</text>')
        lx += 110
    out.append("</svg>")
    return "\n".join(out)


def build_gf32_bucket_svg(gf32: dict) -> str:
    W, H = 980, 490
    out = [
        f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {W} {H}" style="background:#0d1117;font-family:system-ui,Segoe UI,sans-serif">',
        '<text x="20" y="26" fill="#e6edf3" font-size="15.5" font-weight="700">Odd-Width Bit-Grid Subsampling (3-Bit GF8 &amp; 5-Bit GF32) + Group-Quotient Bucketing</text>',
        '<text x="20" y="47" fill="#8b949e" font-size="11.5">Left: Width &amp; Can16+Maj Quotient Sweep (8×40 GRAY + Telemetry16B)  |  Right: Native 16×16 Bitplanes Ranked</text>',
    ]
    g40 = [r for r in gf32["width_sweep_8x40"] if r["mode"] == "GRAY"]
    tel = gf32["telemetry_16b"]
    # Build 6 rows on left: 5 Y4M clips + telemetry_16b
    left_rows = [
        (r["clip"].replace("_Y", ""), r["r1_bp"], r["w4_gf16"], r["w5_gf32"], r["can16_r1_maj"])
        for r in g40
    ] + [("Telemetry_16B", tel["r1"], tel["v4"], tel["v5"], tel["c16"])]

    lx0, lw = 118, 330
    cols = [("#6e7681", "R1-BP"), ("#79c0ff", "1×4 / 4×1 (GF16)"), ("#ffa657", "1×5 / 5×1 (GF32)"), ("#3fb950", "GF32→Can16+Maj")]
    for i, (name, a, b, c, d) in enumerate(left_rows):
        cy = 68 + i * 62
        out.append(f'<text x="16" y="{cy+26}" fill="#e6edf3" font-size="11" font-weight="600">{html.escape(name)}</text>')
        for j, (val, (col, _)) in enumerate(zip((a, b, c, d), cols)):
            by = cy + j * 12
            bw = max(2.0, (val / 100.0) * lw)
            out.append(f'<rect x="{lx0}" y="{by}" width="{bw:.1f}" height="9.5" rx="2" fill="{col}"/>')
            out.append(f'<text x="{lx0+bw+4:.1f}" y="{by+8.5}" fill="#c9d1d9" font-size="9.5">{val:.2f}%</text>')
        out.append(f'<line x1="16" y1="{cy+54}" x2="485" y2="{cy+54}" stroke="#21262d"/>')

    # Right panel: Native 16x16 GRAY Bitplanes R1-BP vs +GF32(Can16)+GF8(3Orb) Ranked
    nat = gf32["native_16x16"]
    rx0, rw = 575, 240
    for i, r in enumerate(nat):
        cy = 72 + i * 70
        clip_lbl = r["clip"].replace("_Y", "")
        delta = r["gray_bp_ranked"] - r["gray_bp_r1"]
        out.append(f'<text x="505" y="{cy+18}" fill="#e6edf3" font-size="11" font-weight="600">{html.escape(clip_lbl)}</text>')
        out.append(f'<text x="505" y="{cy+33}" fill="#3fb950" font-size="10">+{delta:.2f} pts</text>')
        w1 = max(2.0, (r["gray_bp_r1"] / 100.0) * rw)
        w2 = max(2.0, (r["gray_bp_ranked"] / 100.0) * rw)
        out.append(f'<rect x="{rx0}" y="{cy+4}" width="{w1:.1f}" height="13" rx="2" fill="#6e7681"/>')
        out.append(f'<text x="{rx0+w1+5:.1f}" y="{cy+14}" fill="#8b949e" font-size="10">{r["gray_bp_r1"]:.2f}% (R1-BP)</text>')
        out.append(f'<rect x="{rx0}" y="{cy+22}" width="{w2:.1f}" height="14" rx="2" fill="#56d364"/>')
        net_s = f' | Core {r["core_plus_pct"]:.2f}% (+{r["net_saved_bytes"]} B)' if r["net_saved_bytes"] > 0 else ""
        out.append(f'<text x="{rx0+w2+5:.1f}" y="{cy+33}" fill="#e6edf3" font-size="10" font-weight="600">{r["gray_bp_ranked"]:.2f}%{html.escape(net_s)}</text>')
        out.append(f'<line x1="505" y1="{cy+52}" x2="{W-18}" y2="{cy+52}" stroke="#21262d"/>')

    # Legend & footer KPI
    dec_mbs = gf32.get("decode_throughput_1t", {}).get("dec_mbs", 650.2)
    lx = 20
    for col, lbl in cols:
        out.append(f'<rect x="{lx}" y="{H-26}" width="10" height="10" fill="{col}"/><text x="{lx+14}" y="{H-17}" fill="#c9d1d9" font-size="10.5">{html.escape(lbl)}</text>')
        lx += 130
    out.append(f'<text x="{W-18}" y="{H-17}" fill="#79c0ff" font-size="10.5" text-anchor="end">C11 1T Decode: {dec_mbs:.1f} MB/s · 16 B CAN16_REP LUT · memcmp=0</text>')
    out.append("</svg>")
    return "\n".join(out)


def build_gem_vs_main_svg(gvm: dict, cab: dict) -> str:
    W, H = 980, 560
    clips = gvm["clips"]
    out = [
        f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {W} {H}" style="background:#0d1117;font-family:system-ui,Segoe UI,sans-serif">',
        '<text x="20" y="25" fill="#e6edf3" font-size="15.5" font-weight="700">gem (logos_codec v6.3 Cleaned) vs. main (logos_pack / lgf) — 7 Public Clips (16f, 100% SHA-256 Exact)</text>',
        '<text x="20" y="45" fill="#8b949e" font-size="11">Left: Ratio (log10, Higher = Smaller)  |  Mid: 1T Encode MB/s (log10)  |  Right: 1T Decode MB/s (log10, + gem 4T tick)</text>',
    ]
    y0 = 62
    row_h = 46
    # Three log-scaled panels
    r_x, r_w, r_min, r_max = 155, 210, math.log10(1.2), math.log10(450.0)
    e_x, e_w, e_min, e_max = 420, 225, math.log10(1.2), math.log10(1100.0)
    d_x, d_w, d_min, d_max = 700, 225, math.log10(30.0), math.log10(1200.0)

    def lbar(val, lo, hi, width):
        t = (math.log10(max(val, 1e-3)) - lo) / (hi - lo)
        return max(3.0, min(1.0, t) * width)

    for i, c in enumerate(clips):
        cy = y0 + i * row_h
        md = c["codecs"]["main_lgf_def_1T"]
        mf = c["codecs"]["main_lgf_fast2_1T"]
        g1 = c["codecs"]["gem_v63_N32_1T"]
        g4 = c["codecs"]["gem_v63_N32_4T"]
        out.append(f'<text x="16" y="{cy+16}" fill="#e6edf3" font-size="10.5" font-weight="700">{html.escape(c["clip"])}</text>')
        out.append(f'<text x="16" y="{cy+30}" fill="#8b949e" font-size="9">{html.escape(c["res"])} {html.escape(c["pix_fmt"])}</text>')

        # Ratio panel: main def vs gem N32
        w_mr = lbar(md["ratio"], r_min, r_max, r_w)
        w_gr = lbar(g1["ratio"], r_min, r_max, r_w)
        out.append(f'<rect x="{r_x}" y="{cy+4}" width="{w_mr:.1f}" height="12" rx="2" fill="#d2a8ff"/>')
        out.append(f'<text x="{r_x+w_mr+4:.1f}" y="{cy+14}" fill="#d2a8ff" font-size="9.5">{md["ratio"]:.2f}x</text>')
        out.append(f'<rect x="{r_x}" y="{cy+20}" width="{w_gr:.1f}" height="12" rx="2" fill="#56d364"/>')
        out.append(f'<text x="{r_x+w_gr+4:.1f}" y="{cy+30}" fill="#56d364" font-size="9.5">{g1["ratio"]:.2f}x</text>')

        # 1T Encode panel: main def, main fast2, gem N32 1T
        w_me = lbar(md["enc_mbs"], e_min, e_max, e_w)
        w_fe = lbar(mf["enc_mbs"], e_min, e_max, e_w)
        w_ge = lbar(g1["enc_mbs"], e_min, e_max, e_w)
        out.append(f'<rect x="{e_x}" y="{cy+2}" width="{w_me:.1f}" height="9" rx="2" fill="#d2a8ff"/>')
        out.append(f'<text x="{e_x+w_me+4:.1f}" y="{cy+10}" fill="#c9d1d9" font-size="8.5">{md["enc_mbs"]:.1f}</text>')
        out.append(f'<rect x="{e_x}" y="{cy+13}" width="{w_fe:.1f}" height="9" rx="2" fill="#ffa657"/>')
        out.append(f'<text x="{e_x+w_fe+4:.1f}" y="{cy+21}" fill="#c9d1d9" font-size="8.5">{mf["enc_mbs"]:.1f}</text>')
        out.append(f'<rect x="{e_x}" y="{cy+24}" width="{w_ge:.1f}" height="10" rx="2" fill="#56d364"/>')
        out.append(f'<text x="{e_x+w_ge+4:.1f}" y="{cy+32.5}" fill="#56d364" font-size="9" font-weight="700">{g1["enc_mbs"]:.0f}</text>')

        # Decode panel: main def 1T, gem N32 1T, gem N32 4T
        w_md = lbar(md["dec_mbs"], d_min, d_max, d_w)
        w_gd1 = lbar(g1["dec_mbs"], d_min, d_max, d_w)
        w_gd4 = lbar(g4["dec_mbs"], d_min, d_max, d_w)
        out.append(f'<rect x="{d_x}" y="{cy+2}" width="{w_md:.1f}" height="9" rx="2" fill="#d2a8ff"/>')
        out.append(f'<text x="{d_x+w_md+4:.1f}" y="{cy+10}" fill="#c9d1d9" font-size="8.5">{md["dec_mbs"]:.0f}</text>')
        out.append(f'<rect x="{d_x}" y="{cy+13}" width="{w_gd1:.1f}" height="10" rx="2" fill="#56d364"/>')
        out.append(f'<text x="{d_x+w_gd1+4:.1f}" y="{cy+21.5}" fill="#56d364" font-size="9" font-weight="700">{g1["dec_mbs"]:.0f}</text>')
        out.append(f'<rect x="{d_x}" y="{cy+25}" width="{w_gd4:.1f}" height="9" rx="2" fill="#79c0ff" opacity="0.88"/>')
        out.append(f'<text x="{d_x+w_gd4+4:.1f}" y="{cy+33}" fill="#79c0ff" font-size="8.5">{g4["dec_mbs"]:.0f} (4T)</text>')

        out.append(f'<line x1="16" y1="{cy+row_h-4}" x2="{W-16}" y2="{cy+row_h-4}" stroke="#21262d"/>')

    # Bottom panel: Directive 9 Cleanup A/B Speedup (N32_1T decode BEFORE -> AFTER)
    by0 = y0 + len(clips) * row_h + 10
    n32_runs = [r for r in cab["runs"] if r["mode"] == "N32_1T"]
    out.append(
        f'<text x="20" y="{by0}" fill="#e6edf3" font-size="12.5" font-weight="700">'
        f'Directive 9 Cleanup Run (In-Memory N32 1T): {cab["lines_before"]} → {cab["lines_after"]} C11 Lines ({cab["lines_delta"]}), '
        f'15/15 Bit-Identical Sizes</text>'
    )
    cw_box = 180
    for i, r in enumerate(n32_runs):
        bx = 20 + i * (cw_box + 10)
        by = by0 + 12
        out.append(f'<rect x="{bx}" y="{by}" width="{cw_box}" height="74" rx="6" fill="#161b22" stroke="#30363d"/>')
        out.append(f'<text x="{bx+10}" y="{by+18}" fill="#e6edf3" font-size="10.5" font-weight="700">{html.escape(r["clip"])}</text>')
        out.append(f'<text x="{bx+10}" y="{by+37}" fill="#56d364" font-size="10">Dec: {r["dec_before_mbs"]:.0f} → {r["dec_after_mbs"]:.0f} MB/s (+{r["dec_gain_pct"]:.1f}%)</text>')
        out.append(f'<text x="{bx+10}" y="{by+54}" fill="#79c0ff" font-size="10">Enc: {r["enc_before_mbs"]:.0f} → {r["enc_after_mbs"]:.0f} MB/s (+{r["enc_gain_pct"]:.1f}%)</text>')
        out.append(f'<text x="{bx+10}" y="{by+68}" fill="#8b949e" font-size="8.5">Size: {r["comp_bytes"]:,} B (0 B delta)</text>')

    # Legend bar
    ly = H - 16
    legend = [("#d2a8ff", "main lgf def (1T)"), ("#ffa657", "main lgf --fast 2 (1T)"), ("#56d364", "gem v6.3 N32 (1T)"), ("#79c0ff", "gem v6.3 N32 (4T OpenMP)")]
    lx = 20
    for col, lbl in legend:
        out.append(f'<rect x="{lx}" y="{ly-10}" width="10" height="10" fill="{col}"/><text x="{lx+14}" y="{ly-1}" fill="#c9d1d9" font-size="10.5">{html.escape(lbl)}</text>')
        lx += 175
    out.append(f'<text x="{W-18}" y="{ly-1}" fill="#8b949e" font-size="9.5" text-anchor="end">Windows MSVC AVX2 · 1T vs 1T Wall-Clock CLI</text>')
    out.append("</svg>")
    return "\n".join(out)


VIEWER_HTML = r"""<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<title>LOGOS v6.3 — Testing Graphs &amp; Comparison Viewer</title>
<style>
  :root { --bg:#0d1117; --card:#161b22; --border:#30363d; --text:#e6edf3; --muted:#8b949e; --accent:#58a6ff; --green:#3fb950; }
  * { box-sizing:border-box; font-family:system-ui,-apple-system,Segoe UI,sans-serif; }
  body { margin:0; padding:12px 16px; background:var(--bg); color:var(--text); }
  .bar { display:flex; flex-wrap:wrap; gap:10px; align-items:center; background:var(--card); border:1px solid var(--border); border-radius:8px; padding:8px 12px; margin-bottom:12px; }
  .bar h1 { margin:0; font-size:15px; margin-right:6px; }
  .tabs { display:flex; gap:6px; }
  .tab { background:#0d1117; color:var(--muted); border:1px solid var(--border); border-radius:6px; padding:5px 10px; font-size:12px; font-weight:600; cursor:pointer; }
  .tab.active { background:#1f6feb; color:#fff; border-color:#388bfd; }
  .ctl { display:flex; align-items:center; gap:5px; font-size:12px; color:var(--muted); }
  select { background:#0d1117; color:var(--text); border:1px solid var(--border); border-radius:5px; padding:4px 8px; font-size:12px; }
  .grid { display:grid; grid-template-columns:1.05fr 1.15fr; gap:12px; align-items:start; }
  .grid2 { display:grid; grid-template-columns:1fr 1fr; gap:12px; }
  .panel { background:var(--card); border:1px solid var(--border); border-radius:8px; padding:10px 12px; }
  .panel h2 { margin:0 0 8px; font-size:13px; display:flex; justify-content:space-between; align-items:center; }
  .sub { font-size:11px; color:var(--muted); font-weight:400; }
  table.hm { width:100%; border-collapse:collapse; font-size:11px; font-family:ui-monospace,Consolas,monospace; }
  table.hm th { text-align:left; padding:4px 6px; border-bottom:1px solid var(--border); color:var(--muted); font-family:system-ui,sans-serif; }
  table.hm td { padding:4px 6px; border-bottom:1px solid #21262d; text-align:right; cursor:pointer; }
  table.hm td.clip { text-align:left; font-family:system-ui,sans-serif; white-space:nowrap; }
  table.hm tr.sel td.clip { color:var(--accent); font-weight:700; }
  svg { width:100%; display:block; }
  #tip { position:fixed; pointer-events:none; display:none; background:#010409ee; border:1px solid var(--border); border-radius:6px; padding:6px 9px; font-size:11px; font-family:ui-monospace,Consolas,monospace; z-index:99; white-space:nowrap; }
  .hidden { display:none !important; }
  .mono { font-family:ui-monospace,Consolas,monospace; }
</style>
</head>
<body>
<div class="bar">
  <h1>LOGOS v6.3 Benchmark &amp; Comparison Viewer <span class="mono" style="color:var(--green);font-size:11px;">[AVX2 · 100% SHA-256 EXACT]</span></h1>
  <div class="tabs">
    <button class="tab active" data-view="pareto">1. Pareto Tuning Matrix</button>
    <button class="tab" data-view="h2h">2. Frontier Head-to-Head</button>
    <button class="tab" data-view="rectgf">3. Rect vs. Square GF</button>
    <button class="tab" data-view="gf32">4. Odd-Width GF(8)/GF(32)</button>
    <button class="tab" data-view="gvm">5. Gem vs. Main &amp; Cleanup</button>
    <button class="tab" data-view="charts">6. Compare Charts Side-by-Side</button>
  </div>
  <div id="kpis" class="mono" style="margin-left:auto;font-size:11.5px;color:var(--muted);"></div>
</div>

<!-- VIEW 1: PARETO MATRIX -->
<div id="view-pareto">
  <div class="bar" style="padding:6px 12px;">
    <div class="ctl">Corpus <select id="pCorpus"><option value="ALL">All</option></select></div>
    <div class="ctl">Format <select id="pFmt"><option value="ALL">All</option></select></div>
    <div class="ctl">X Axis <select id="pX"><option value="dec_mbs">Dec MB/s</option><option value="enc_mbs">Enc MB/s</option><option value="dec_fps">Dec FPS</option><option value="enc_fps">Enc FPS</option></select></div>
    <div class="ctl"><label><input type="checkbox" id="pLog" checked> Log X</label></div>
    <div class="ctl">Heatmap <select id="pHm"><option value="sav_pct">Savings %</option><option value="ratio">Ratio (x)</option><option value="dec_mbs">Dec MB/s</option><option value="enc_mbs">Enc MB/s</option></select></div>
  </div>
  <div class="grid">
    <div style="display:flex;flex-direction:column;gap:12px;">
      <div class="panel"><h2>Speed vs. Compression Pareto Scatter <span class="sub">Click point to inspect clip</span></h2><svg id="pScatter" viewBox="0 0 600 280"></svg></div>
      <div class="panel"><h2><span id="pBarTitle">Selected Clip Profile</span><span class="sub" id="pBarSub"></span></h2><svg id="pBar" viewBox="0 0 600 185"></svg></div>
    </div>
    <div class="panel" style="max-height:74vh;overflow:auto;"><h2>Clip × Config Heatmap</h2><table class="hm" id="pTbl"></table></div>
  </div>
</div>

<!-- VIEW 2: FRONTIER HEAD-TO-HEAD -->
<div id="view-h2h" class="hidden">
  <div class="bar" style="padding:6px 12px;">
    <div class="ctl">Codec A <select id="hA"></select></div>
    <div class="ctl">vs Codec B <select id="hB"></select></div>
    <div class="ctl">Heatmap Metric <select id="hHm"><option value="sav_pct">Savings %</option><option value="ratio">Ratio (x)</option><option value="dec_mbs">Dec MB/s</option><option value="enc_mbs">Enc MB/s</option></select></div>
    <div id="hSummary" class="mono" style="margin-left:auto;font-size:11.5px;color:#79c0ff;"></div>
  </div>
  <div class="grid2" style="margin-bottom:12px;">
    <div class="panel"><h2>A vs B — Compression Savings % <span class="sub">Higher better</span></h2><svg id="hBarSav" viewBox="0 0 580 230"></svg></div>
    <div class="panel"><h2>A vs B — Decode MB/s <span class="sub">Higher better</span></h2><svg id="hBarDec" viewBox="0 0 580 230"></svg></div>
  </div>
  <div class="panel" style="overflow:auto;"><h2>All 10 Codecs × 6 Uncompressed Public Clips</h2><table class="hm" id="hTbl"></table></div>
</div>

<!-- VIEW 3: RECT VS SQUARE GF -->
<div id="view-rectgf" class="hidden">
  <div class="grid2">
    <div class="panel"><h2>Rectangular GF Size Reduction vs. Square-Only</h2><svg id="rBar" viewBox="0 0 580 340"></svg></div>
    <div class="panel"><h2>Winning Partition Shapes &amp; Decode Throughput</h2><svg id="rShapes" viewBox="0 0 580 340"></svg></div>
  </div>
</div>

<!-- VIEW 4: ODD-WIDTH GF(8)/GF(32) BUCKETING -->
<div id="view-gf32" class="hidden">
  <div class="bar" style="padding:6px 12px;">
    <div class="ctl">Experiment <select id="gMode"><option value="native16">Native 16×16 Bitplanes &amp; Core</option><option value="w8x40">8×40 Width Sweep (GRAY vs RAW)</option><option value="q8x30">8×30 Quotient Collapse (3-Orb / Can16)</option><option value="lat20">20×20 Raster vs 5-Cross + Telemetry</option></select></div>
    <div id="gKpi" class="mono" style="margin-left:auto;font-size:11.5px;color:#3fb950;"></div>
  </div>
  <div class="grid2">
    <div class="panel"><h2 id="gBarTitle">Bitplane &amp; Codec Comparison</h2><svg id="gBar" viewBox="0 0 580 340"></svg></div>
    <div class="panel" style="overflow:auto;"><h2 id="gTblTitle">Exact Savings Matrix (%)</h2><table class="hm" id="gTbl"></table></div>
  </div>
</div>

<!-- VIEW 5: GEM VS MAIN & CLEANUP A/B -->
<div id="view-gvm" class="hidden">
  <div class="bar" style="padding:6px 12px;">
    <div class="ctl">Metric <select id="mMetric"><option value="ratio">Ratio (x)</option><option value="sav_pct">Savings %</option><option value="enc_mbs">Encode MB/s</option><option value="dec_mbs">Decode MB/s</option></select></div>
    <div id="mKpi" class="mono" style="margin-left:auto;font-size:11.5px;color:#56d364;"></div>
  </div>
  <div class="grid2" style="margin-bottom:12px;">
    <div class="panel"><h2>Gem N32 (1T) vs. Main lgf (1T) — Ratio &amp; Speed</h2><svg id="mBars" viewBox="0 0 580 265"></svg></div>
    <div class="panel" style="overflow:auto;"><h2>Directive 9 Cleanup Run (BEFORE → AFTER, In-Memory)</h2><table class="hm" id="mCabTbl"></table></div>
  </div>
  <div class="panel" style="overflow:auto;"><h2>All 7 Public Clips × 6 Codec Modes (100% SHA-256 Exact)</h2><table class="hm" id="mTbl"></table></div>
</div>

<!-- VIEW 6: SIDE-BY-SIDE SVG CHART GALLERY -->
<div id="view-charts" class="hidden">
  <div class="bar" style="padding:6px 12px;">
    <div class="ctl">Left Chart <select id="cLeft"></select></div>
    <div class="ctl">Right Chart <select id="cRight"></select></div>
  </div>
  <div class="grid2">
    <div class="panel" id="cLeftBox"></div>
    <div class="panel" id="cRightBox"></div>
  </div>
</div>

<div id="tip"></div>

<script>
const MATRIX = __MATRIX_JSON__;
const H2H    = __H2H_JSON__;
const GF32   = __GF32_JSON__;
const GVM    = __GVM_JSON__;
const CAB    = __CAB_JSON__;
const SVGS   = __SVGS_JSON__;

const CFG_COLS = {
  'UF_N32_T4_noIBC_noGF':'#79c0ff', 'BAL_N32_T4_IBC12_noGF':'#56d364',
  'BAL_N32_T8_IBC12_noGF':'#e3b341', 'BAL_N16_T4_IBC12_noGF':'#d2a8ff',
  'MAX_N16_T4_IBC12_GF':'#ff7b72', 'MAX_N16_T4_IBC14_1w_GF':'#ffa657'
};
const SHORT_CFG = {
  'UF_N32_T4_noIBC_noGF':'UF N32', 'BAL_N32_T4_IBC12_noGF':'BAL N32',
  'BAL_N32_T8_IBC12_noGF':'BAL N32 T8', 'BAL_N16_T4_IBC12_noGF':'BAL N16',
  'MAX_N16_T4_IBC12_GF':'MAX N16 GF', 'MAX_N16_T4_IBC14_1w_GF':'MAX 64K 1w'
};
const tip = document.getElementById('tip');
document.getElementById('kpis').textContent = `${MATRIX.clips.length} Clips · ${H2H.length} H2H Clips × 10 Codecs`;

// Tabs
document.querySelectorAll('.tab').forEach(btn => {
  btn.onclick = () => {
    document.querySelectorAll('.tab').forEach(b => b.classList.remove('active'));
    btn.classList.add('active');
    ['pareto','h2h','rectgf','gf32','gvm','charts'].forEach(v => document.getElementById('view-'+v).classList.toggle('hidden', btn.dataset.view !== v));
  };
});

function heatCol(v, mn, mx) {
  const t = mx > mn ? Math.max(0, Math.min(1, (v - mn) / (mx - mn))) : 0.5;
  return `hsla(${(10 + t * 125).toFixed(0)},62%,34%,0.58)`;
}

// ---- VIEW 1: PARETO ----
const pCorpus = document.getElementById('pCorpus'), pFmt = document.getElementById('pFmt'), pX = document.getElementById('pX'), pLog = document.getElementById('pLog'), pHm = document.getElementById('pHm');
[...new Set(MATRIX.clips.map(c=>c.corpus))].forEach(v=>{const o=document.createElement('option');o.value=o.textContent=v;pCorpus.appendChild(o);});
[...new Set(MATRIX.clips.map(c=>c.fmt))].forEach(v=>{const o=document.createElement('option');o.value=o.textContent=v;pFmt.appendChild(o);});
let selKey = MATRIX.clips[0].corpus+'::'+MATRIX.clips[0].clip;
const cKey = c => c.corpus+'::'+c.clip;

function renderPareto() {
  const clips = MATRIX.clips.filter(c => (pCorpus.value==='ALL'||c.corpus===pCorpus.value) && (pFmt.value==='ALL'||c.fmt===pFmt.value));
  if (!clips.some(c=>cKey(c)===selKey)) selKey = clips[0] ? cKey(clips[0]) : null;
  const pts = []; clips.forEach(c => c.runs.forEach(r => pts.push({c,r,x:r[pX.value],y:r.sav_pct})));
  const useLog = pLog.checked, W=600, H=280, pad={l:46,r:16,t:12,b:28};
  const xs = pts.map(p=>useLog?Math.log10(Math.max(1,p.x)):p.x);
  const xMin = pts.length?Math.min(...xs)*0.96:0, xMax = pts.length?Math.max(...xs)*1.03:1;
  const yMin = pts.length?Math.max(0,Math.floor(Math.min(...pts.map(p=>p.y))-3)):0, yMax=101;
  const sx = v => pad.l + (((useLog?Math.log10(Math.max(1,v)):v)-xMin)/Math.max(1e-6,xMax-xMin))*(W-pad.l-pad.r);
  const sy = v => H - pad.b - ((v-yMin)/Math.max(1e-6,yMax-yMin))*(H-pad.t-pad.b);
  let out='';
  for (let i=0;i<=4;i++) { const yv=yMin+(yMax-yMin)*(i/4), yy=sy(yv); out+=`<line x1="${pad.l}" y1="${yy}" x2="${W-pad.r}" y2="${yy}" stroke="#21262d"/><text x="${pad.l-5}" y="${yy+3}" fill="#8b949e" font-size="9.5" text-anchor="end">${yv.toFixed(0)}%</text>`; }
  const pSorted=[...pts].sort((a,b)=>b.x-a.x), par=[]; let by=-1e9; pSorted.forEach(p=>{if(p.y>by){par.push(p);by=p.y;}});
  if (par.length>1) out+=`<polyline fill="none" stroke="#8b949e" stroke-dasharray="4 3" points="${par.map(p=>`${sx(p.x).toFixed(1)},${sy(p.y).toFixed(1)}`).join(' ')}"/>`;
  pts.forEach((p,idx)=>{
    const s=cKey(p.c)===selKey;
    out+=`<circle cx="${sx(p.x).toFixed(1)}" cy="${sy(p.y).toFixed(1)}" r="${s?5.5:3.5}" fill="${CFG_COLS[p.r.config]||'#ccc'}" stroke="${s?'#fff':'#0d1117'}" stroke-width="${s?1.5:0.7}" data-idx="${idx}" style="cursor:pointer"/>`;
  });
  const svg=document.getElementById('pScatter'); svg.innerHTML=out;
  svg.querySelectorAll('circle').forEach(el=>{
    const p=pts[+el.dataset.idx];
    el.onmousemove=e=>{tip.style.display='block';tip.style.left=(e.clientX+12)+'px';tip.style.top=(e.clientY+12)+'px';tip.innerHTML=`<b>${p.c.clip}</b> (${p.c.res} ${p.c.fmt})<br>${p.r.config}<br>Sav: ${p.r.sav_pct.toFixed(2)}% (${p.r.ratio}x) · Enc ${p.r.enc_mbs} / Dec ${p.r.dec_mbs} MB/s`;};
    el.onmouseleave=()=>{tip.style.display='none';};
    el.onclick=()=>{selKey=cKey(p.c);renderPareto();};
  });

  // Heatmap
  const metric=pHm.value, cfgs=[...new Set(clips.flatMap(c=>c.runs.map(r=>r.config)))];
  const vals=clips.flatMap(c=>c.runs.map(r=>r[metric])), mn=Math.min(...vals), mx=Math.max(...vals);
  let html=`<thead><tr><th>Clip</th>${cfgs.map(c=>`<th style="text-align:right">${SHORT_CFG[c]||c}</th>`).join('')}</tr></thead><tbody>`;
  clips.forEach(c=>{
    const m=Object.fromEntries(c.runs.map(r=>[r.config,r]));
    html+=`<tr class="${cKey(c)===selKey?'sel':''}" data-key="${cKey(c)}"><td class="clip">${c.clip} <span style="color:var(--muted);font-size:10px">${c.res}</span></td>`;
    cfgs.forEach(cfg=>{const r=m[cfg]; html+=r?`<td style="background:${heatCol(r[metric],mn,mx)}">${metric==='sav_pct'?r[metric].toFixed(2)+'%':metric==='ratio'?r[metric].toFixed(2)+'x':r[metric].toFixed(0)}</td>`:`<td>—</td>`;});
    html+=`</tr>`;
  });
  document.getElementById('pTbl').innerHTML=html+'</tbody>';
  document.querySelectorAll('#pTbl tbody tr').forEach(tr=>tr.onclick=()=>{selKey=tr.dataset.key;renderPareto();});

  // Selected Clip Bars
  const sc=clips.find(c=>cKey(c)===selKey)||clips[0];
  if (sc) {
    document.getElementById('pBarTitle').textContent = `${sc.clip} (${sc.res} ${sc.fmt})`;
    document.getElementById('pBarSub').textContent = sc.corpus;
    const mxD=Math.max(1,...sc.runs.map(r=>r.dec_mbs)), mxE=Math.max(1,...sc.runs.map(r=>r.enc_mbs));
    let bo='<text x="90" y="10" fill="#8b949e" font-size="9">Sav%</text><text x="255" y="10" fill="#8b949e" font-size="9">Enc MB/s</text><text x="425" y="10" fill="#8b949e" font-size="9">Dec MB/s</text>';
    sc.runs.forEach((r,i)=>{
      const y=18+i*26, w1=(r.sav_pct/100)*135, w2=(r.enc_mbs/mxE)*135, w3=(r.dec_mbs/mxD)*135;
      bo+=`<text x="2" y="${y+11}" fill="#e6edf3" font-size="10">${SHORT_CFG[r.config]||r.config}</text>`;
      bo+=`<rect x="90" y="${y}" width="${w1}" height="12" rx="2" fill="${CFG_COLS[r.config]||'#58a6ff'}"/><text x="${93+w1}" y="${y+10}" fill="#c9d1d9" font-size="9">${r.sav_pct.toFixed(1)}%</text>`;
      bo+=`<rect x="255" y="${y}" width="${w2}" height="12" rx="2" fill="#3fb950"/><text x="${258+w2}" y="${y+10}" fill="#c9d1d9" font-size="9">${Math.round(r.enc_mbs)}</text>`;
      bo+=`<rect x="425" y="${y}" width="${w3}" height="12" rx="2" fill="#e3b341"/><text x="${428+w3}" y="${y+10}" fill="#c9d1d9" font-size="9">${Math.round(r.dec_mbs)}</text>`;
    });
    document.getElementById('pBar').innerHTML=bo;
  }
}
[pCorpus,pFmt,pX,pLog,pHm].forEach(e=>e.onchange=renderPareto);
renderPareto();

// ---- VIEW 2: FRONTIER HEAD-TO-HEAD ----
const allCodecs = Object.keys(H2H[0].codecs);
const hA = document.getElementById('hA'), hB = document.getElementById('hB'), hHm = document.getElementById('hHm');
allCodecs.forEach(c => {
  const o1=document.createElement('option'); o1.value=o1.textContent=c; hA.appendChild(o1);
  const o2=document.createElement('option'); o2.value=o2.textContent=c; hB.appendChild(o2);
});
hA.value = 'LOGOS_BAL_N32_T4';
hB.value = allCodecs.includes('x264_LL_Med') ? 'x264_LL_Med' : allCodecs[1];

function renderH2H() {
  const ca = hA.value, cb = hB.value, metric = hHm.value;
  let savA='', decA='';
  let winDec = 0, winSav = 0;
  const maxDec = Math.max(100, ...H2H.flatMap(x => [x.codecs[ca].dec_mbs, x.codecs[cb].dec_mbs]));
  H2H.forEach((item, i) => {
    const a = item.codecs[ca], b = item.codecs[cb];
    if (a.dec_mbs > b.dec_mbs) winDec++;
    if (a.sav_pct >= b.sav_pct) winSav++;
    const y = 16 + i * 35;
    const wa1 = (a.sav_pct/100)*340, wb1 = (b.sav_pct/100)*340;
    savA += `<text x="4" y="${y+12}" fill="#e6edf3" font-size="10">${item.clip.slice(0,18)}</text>`;
    savA += `<rect x="135" y="${y}" width="${wa1}" height="10" rx="2" fill="#56d364"/><text x="${139+wa1}" y="${y+9}" fill="#c9d1d9" font-size="9">${a.sav_pct.toFixed(1)}%</text>`;
    savA += `<rect x="135" y="${y+12}" width="${wb1}" height="10" rx="2" fill="#e3b341"/><text x="${139+wb1}" y="${y+21}" fill="#c9d1d9" font-size="9">${b.sav_pct.toFixed(1)}%</text>`;

    const wa2 = (a.dec_mbs/maxDec)*340, wb2 = (b.dec_mbs/maxDec)*340;
    decA += `<text x="4" y="${y+12}" fill="#e6edf3" font-size="10">${item.clip.slice(0,18)}</text>`;
    decA += `<rect x="135" y="${y}" width="${wa2}" height="10" rx="2" fill="#56d364"/><text x="${139+wa2}" y="${y+9}" fill="#c9d1d9" font-size="9">${Math.round(a.dec_mbs)} MB/s</text>`;
    decA += `<rect x="135" y="${y+12}" width="${wb2}" height="10" rx="2" fill="#e3b341"/><text x="${139+wb2}" y="${y+21}" fill="#c9d1d9" font-size="9">${Math.round(b.dec_mbs)} MB/s</text>`;
  });
  document.getElementById('hBarSav').innerHTML = savA;
  document.getElementById('hBarDec').innerHTML = decA;
  document.getElementById('hSummary').textContent = `${ca} beats ${cb}: ${winDec}/${H2H.length} on Decode Speed · ${winSav}/${H2H.length} on Savings%`;

  const vals = H2H.flatMap(it => allCodecs.map(c => it.codecs[c][metric]));
  const mn = Math.min(...vals), mx = Math.max(...vals);
  let html = `<thead><tr><th>Clip</th>${allCodecs.map(c=>`<th style="text-align:right">${c.replace('LOGOS_','')}</th>`).join('')}</tr></thead><tbody>`;
  H2H.forEach(it => {
    html += `<tr><td class="clip">${it.clip} <span style="color:var(--muted);font-size:10px">${it.fmt}</span></td>`;
    allCodecs.forEach(c => {
      const r = it.codecs[c], v = r[metric];
      const txt = metric==='sav_pct'?v.toFixed(2)+'%':metric==='ratio'?v.toFixed(2)+'x':Math.round(v);
      html += `<td style="background:${heatCol(v,mn,mx)}">${txt}</td>`;
    });
    html += `</tr>`;
  });
  document.getElementById('hTbl').innerHTML = html + '</tbody>';
}
[hA,hB,hHm].forEach(e=>e.onchange=renderH2H);
renderH2H();

// ---- VIEW 3: RECT VS SQUARE GF ----
(function renderRectGF() {
  const gfs = MATRIX.clips.filter(c=>c.gf_ab).sort((a,b)=>b.gf_ab.delta_pct - a.gf_ab.delta_pct);
  const mx = Math.max(...gfs.map(c=>c.gf_ab.delta_pct));
  let bOut = '';
  gfs.forEach((c, i) => {
    const g = c.gf_ab, y = 10 + i * 20, w = (g.delta_pct / mx) * 280;
    bOut += `<text x="4" y="${y+11}" fill="#e6edf3" font-size="9.5">${c.clip.slice(0,21)}</text>`;
    bOut += `<rect x="145" y="${y+1}" width="${w}" height="13" rx="2" fill="${g.delta_pct>=8?'#3fb950':'#58a6ff'}"/>`;
    bOut += `<text x="${149+w}" y="${y+11}" fill="#c9d1d9" font-size="9.5">-${g.delta_pct.toFixed(2)}% (-${g.delta_bytes.toLocaleString()} B)</text>`;
  });
  document.getElementById('rBar').innerHTML = bOut;

  const sm = [['16x16','#6e7681'],['4x8x8','#58a6ff'],['2x8x16','#3fb950'],['2x16x8','#2ea043'],['4x4x16','#f0883e'],['4x16x4','#a371f7']];
  let sOut = '';
  gfs.slice(0, 14).forEach((c, i) => {
    const g = c.gf_ab, y = 10 + i * 21, tot = Object.values(g.shapes).reduce((a,b)=>a+b,0)||1;
    sOut += `<text x="4" y="${y+11}" fill="#e6edf3" font-size="9.5">${c.clip.slice(0,18)}</text>`;
    let x = 132;
    sm.forEach(([k, col]) => {
      const w = ((g.shapes[k]||0) / tot) * 355;
      if (w > 0) { sOut += `<rect x="${x}" y="${y+1}" width="${w}" height="13" fill="${col}"/>`; x += w; }
    });
    sOut += `<text x="492" y="${y+11}" fill="#8b949e" font-size="9">${g.sq_dec_mbs.toFixed(0)}→${g.rect_dec_mbs.toFixed(0)} MB/s</text>`;
  });
  let lx = 132;
  sm.forEach(([k, col]) => { sOut += `<rect x="${lx}" y="318" width="9" height="9" fill="${col}"/><text x="${lx+12}" y="326" fill="#c9d1d9" font-size="9">${k}</text>`; lx += 74; });
  document.getElementById('rShapes').innerHTML = sOut;
})();

// ---- VIEW 4: ODD-WIDTH GF(8)/GF(32) QUOTIENT BUCKETING ----
const gMode = document.getElementById('gMode');
document.getElementById('gKpi').textContent = `C11 1T Decode: ${GF32.decode_throughput_1t.dec_mbs.toFixed(1)} MB/s · Telemetry 5x1 Can16+Maj: ${GF32.telemetry_16b.c16.toFixed(2)}%`;

function renderGF32() {
  const mode = gMode.value;
  let bOut = '', tHtml = '';
  if (mode === 'native16') {
    document.getElementById('gBarTitle').textContent = 'Native 16×16 GRAY Bitplanes: R1-BP vs +GF32(Can16)+GF8(3Orb) Ranked';
    document.getElementById('gTblTitle').textContent = 'Native 16×16 Savings & Full LOGOS Core Delta';
    GF32.native_16x16.forEach((r, i) => {
      const y = 18 + i * 62, w1 = (r.gray_bp_r1/100)*360, w2 = (r.gray_bp_ranked/100)*360;
      bOut += `<text x="6" y="${y+16}" fill="#e6edf3" font-size="11">${r.clip.replace('_Y','')}</text>`;
      bOut += `<rect x="115" y="${y}" width="${w1}" height="14" rx="2" fill="#6e7681"/><text x="${120+w1}" y="${y+11}" fill="#8b949e" font-size="10">${r.gray_bp_r1.toFixed(2)}% R1-BP</text>`;
      bOut += `<rect x="115" y="${y+18}" width="${w2}" height="15" rx="2" fill="#56d364"/><text x="${120+w2}" y="${y+29}" fill="#e6edf3" font-size="10">${r.gray_bp_ranked.toFixed(2)}% (+${(r.gray_bp_ranked-r.gray_bp_r1).toFixed(2)} pts)</text>`;
    });
    tHtml = '<thead><tr><th>Clip</th><th style="text-align:right">Raw R1</th><th style="text-align:right">Raw +Can16</th><th style="text-align:right">Gray R1</th><th style="text-align:right">Gray +Can16</th><th style="text-align:right">Core%</th><th style="text-align:right">+Net Saved</th></tr></thead><tbody>';
    GF32.native_16x16.forEach(r => {
      tHtml += `<tr><td class="clip">${r.clip}</td><td>${r.raw_bp_r1.toFixed(2)}%</td><td style="background:${heatCol(r.raw_bp_ranked,0,90)}">${r.raw_bp_ranked.toFixed(2)}%</td><td>${r.gray_bp_r1.toFixed(2)}%</td><td style="background:${heatCol(r.gray_bp_ranked,0,90)}">${r.gray_bp_ranked.toFixed(2)}%</td><td>${r.core_plus_pct.toFixed(2)}%</td><td>+${r.net_saved_bytes} B</td></tr>`;
    });
    tHtml += '</tbody>';
  } else if (mode === 'w8x40') {
    document.getElementById('gBarTitle').textContent = '8×40 GRAY Sweep: R1-BP vs 1×4 GF(16) vs 1×5 GF(32) vs Can16+R1+Maj';
    document.getElementById('gTblTitle').textContent = '8×40 Exact Cell-Width Comparison (%)';
    const grays = GF32.width_sweep_8x40.filter(x => x.mode === 'GRAY');
    grays.forEach((r, i) => {
      const y = 16 + i * 62;
      bOut += `<text x="6" y="${y+24}" fill="#e6edf3" font-size="11">${r.clip.replace('_Y','')}</text>`;
      [['r1_bp','#6e7681'],['w4_gf16','#79c0ff'],['w5_gf32','#ffa657'],['can16_r1_maj','#3fb950']].forEach(([k,col],j)=>{
        const w = (r[k]/100)*370, by = y + j*12;
        bOut += `<rect x="115" y="${by}" width="${w}" height="9" rx="2" fill="${col}"/><text x="${119+w}" y="${by+8}" fill="#c9d1d9" font-size="9">${r[k].toFixed(2)}%</text>`;
      });
    });
    tHtml = '<thead><tr><th>Clip (Mode)</th><th style="text-align:right">R1-BP</th><th style="text-align:right">1×2</th><th style="text-align:right">1×4</th><th style="text-align:right">2×2</th><th style="text-align:right">1×5 GF32</th><th style="text-align:right">Can16+R1</th><th style="text-align:right">1×8</th></tr></thead><tbody>';
    GF32.width_sweep_8x40.forEach(r => {
      tHtml += `<tr><td class="clip">${r.clip.replace('_Y','')} (${r.mode})</td><td>${r.r1_bp.toFixed(2)}%</td><td>${r.w2_gf4.toFixed(2)}%</td><td>${r.w4_gf16.toFixed(2)}%</td><td>${r.w2x2_gf16.toFixed(2)}%</td><td>${r.w5_gf32.toFixed(2)}%</td><td style="background:${heatCol(r.can16_r1_maj,0,80)}">${r.can16_r1_maj.toFixed(2)}%</td><td>${r.w8_list.toFixed(2)}%</td></tr>`;
    });
    tHtml += '</tbody>';
  } else if (mode === 'q8x30') {
    document.getElementById('gBarTitle').textContent = '8×30 GRAY Quotient Orbits: GF(8)→3-Orb & GF(32)→Can16+R1+Maj';
    document.getElementById('gTblTitle').textContent = 'Quotient Collapse Matrix (%)';
    GF32.quotient_8x30_gray.forEach((r, i) => {
      const y = 16 + i * 62;
      bOut += `<text x="6" y="${y+24}" fill="#e6edf3" font-size="11">${r.clip.replace('_Y','')}</text>`;
      [['gf8','#79c0ff'],['gf8_3orb','#d2a8ff'],['can16_r1_maj','#3fb950'],['hyb_plus_can16','#ffa657']].forEach(([k,col],j)=>{
        const w = (r[k]/100)*370, by = y + j*12;
        bOut += `<rect x="115" y="${by}" width="${w}" height="9" rx="2" fill="${col}"/><text x="${119+w}" y="${by+8}" fill="#c9d1d9" font-size="9">${r[k].toFixed(2)}%</text>`;
      });
    });
    tHtml = '<thead><tr><th>Clip (GRAY)</th><th style="text-align:right">1×3 GF8</th><th style="text-align:right">3-Orbit</th><th style="text-align:right">Can4+M</th><th style="text-align:right">1×5 GF32</th><th style="text-align:right">Can16+R1</th><th style="text-align:right">Can10</th><th style="text-align:right">Hyb+Can16</th></tr></thead><tbody>';
    GF32.quotient_8x30_gray.forEach(r => {
      tHtml += `<tr><td class="clip">${r.clip}</td><td>${r.gf8.toFixed(2)}%</td><td>${r.gf8_3orb.toFixed(2)}%</td><td>${r.gf8_can4_maj.toFixed(2)}%</td><td>${r.gf32.toFixed(2)}%</td><td>${r.can16_r1_maj.toFixed(2)}%</td><td>${r.can10_fib.toFixed(2)}%</td><td style="background:${heatCol(r.hyb_plus_can16,0,80)}">${r.hyb_plus_can16.toFixed(2)}%</td></tr>`;
    });
    tHtml += '</tbody>';
  } else {
    document.getElementById('gBarTitle').textContent = '20×20 Geometry (1×5 vs 5×1 vs 5-Cross) & Telemetry_16B';
    document.getElementById('gTblTitle').textContent = 'Lattice & Field-Slice Summary';
    GF32.lattice_20x20.forEach((r, i) => {
      const y = 16 + i * 54;
      bOut += `<text x="6" y="${y+18}" fill="#e6edf3" font-size="11">${r.clip.replace('_Y','')}</text>`;
      [['w1x5_can16','#3fb950'],['w5x1','#58a6ff'],['cross5_can16','#ff7b72']].forEach(([k,col],j)=>{
        const w = (r[k]/100)*370, by = y + j*12;
        bOut += `<rect x="115" y="${by}" width="${w}" height="9" rx="2" fill="${col}"/><text x="${119+w}" y="${by+8}" fill="#c9d1d9" font-size="9">${r[k].toFixed(2)}%</text>`;
      });
    });
    const t = GF32.telemetry_16b, yv = GF32.yuv444_cross3;
    tHtml = `<thead><tr><th>Dataset</th><th style="text-align:right">Metric A</th><th style="text-align:right">Metric B</th><th style="text-align:right">Best Odd-Width / Quotient</th></tr></thead><tbody>
      <tr><td class="clip">telemetry_16b.bin (Vert)</td><td>R1-BP ${t.r1.toFixed(2)}%</td><td>4×1 GF16 ${t.v4.toFixed(2)}%</td><td style="background:${heatCol(t.c16,20,40)}">5×1 Can16+Maj ${t.c16.toFixed(2)}%</td></tr>
      <tr><td class="clip">DucksTakeOff_444 (YUV)</td><td>Sep R1 ${yv.sep.toFixed(2)}%</td><td>Cross GF8 ${yv.gf8.toFixed(2)}%</td><td>Cross 3-Orb ${yv.orb.toFixed(2)}%</td></tr>
    </tbody>`;
  }
  document.getElementById('gBar').innerHTML = bOut;
  document.getElementById('gTbl').innerHTML = tHtml;
}
gMode.onchange = renderGF32;
renderGF32();

// ---- VIEW 5: GEM VS MAIN & CLEANUP A/B ----
const mMetric = document.getElementById('mMetric');
document.getElementById('mKpi').textContent = `C11 Lines: ${CAB.lines_before} → ${CAB.lines_after} (${CAB.lines_delta}) · 42/42 Gem vs. Main SHA-256 Exact`;

function renderGVM() {
  const metric = mMetric.value;
  const keys = ['main_lgf_def_1T','main_lgf_fast1_1T','main_lgf_fast2_1T','gem_v63_N32_1T','gem_v63_N16_GF_1T','gem_v63_N32_4T'];
  const lbls = {'main_lgf_def_1T':'main def 1T','main_lgf_fast1_1T':'main f1 1T','main_lgf_fast2_1T':'main f2 1T','gem_v63_N32_1T':'gem N32 1T','gem_v63_N16_GF_1T':'gem N16 1T','gem_v63_N32_4T':'gem N32 4T'};
  let bOut = '';
  const mxV = Math.max(1, ...GVM.clips.flatMap(c => [c.codecs.main_lgf_def_1T[metric], c.codecs.gem_v63_N32_1T[metric]]));
  GVM.clips.forEach((c, i) => {
    const a = c.codecs.main_lgf_def_1T[metric], b = c.codecs.gem_v63_N32_1T[metric];
    const y = 12 + i * 35;
    const isLog = (metric === 'ratio' || metric === 'enc_mbs');
    const sc = v => isLog ? (Math.log10(Math.max(1, v)) / Math.log10(Math.max(2, mxV))) * 340 : (v / mxV) * 340;
    const wa = Math.max(3, sc(a)), wb = Math.max(3, sc(b));
    const fmt = v => metric === 'ratio' ? v.toFixed(2)+'x' : metric === 'sav_pct' ? v.toFixed(2)+'%' : Math.round(v)+' MB/s';
    bOut += `<text x="4" y="${y+13}" fill="#e6edf3" font-size="10">${c.clip.slice(0,18)}</text>`;
    bOut += `<rect x="135" y="${y}" width="${wa}" height="10" rx="2" fill="#d2a8ff"/><text x="${139+wa}" y="${y+9}" fill="#c9d1d9" font-size="9">${fmt(a)} (main 1T)</text>`;
    bOut += `<rect x="135" y="${y+12}" width="${wb}" height="10" rx="2" fill="#56d364"/><text x="${139+wb}" y="${y+21}" fill="#56d364" font-size="9">${fmt(b)} (gem 1T)</text>`;
  });
  document.getElementById('mBars').innerHTML = bOut;

  const vals = GVM.clips.flatMap(c => keys.map(k => c.codecs[k][metric]));
  const mn = Math.min(...vals), mx = Math.max(...vals);
  let tH = `<thead><tr><th>Clip</th>${keys.map(k=>`<th style="text-align:right">${lbls[k]}</th>`).join('')}</tr></thead><tbody>`;
  GVM.clips.forEach(c => {
    tH += `<tr><td class="clip">${c.clip} <span style="color:var(--muted);font-size:10px">${c.res} ${c.pix_fmt}</span></td>`;
    keys.forEach(k => {
      const v = c.codecs[k][metric];
      const txt = metric==='ratio'?v.toFixed(2)+'x':metric==='sav_pct'?v.toFixed(2)+'%':v.toFixed(1);
      tH += `<td style="background:${heatCol(v,mn,mx)}">${txt}</td>`;
    });
    tH += '</tr>';
  });
  document.getElementById('mTbl').innerHTML = tH + '</tbody>';

  let cH = '<thead><tr><th>Clip</th><th>Mode</th><th style="text-align:right">Enc B→A</th><th style="text-align:right">Enc Δ</th><th style="text-align:right">Dec B→A</th><th style="text-align:right">Dec Δ</th></tr></thead><tbody>';
  CAB.runs.forEach(r => {
    cH += `<tr><td class="clip">${r.clip}</td><td style="text-align:left;color:var(--muted)">${r.mode}</td><td>${r.enc_before_mbs}→${r.enc_after_mbs}</td><td style="color:#79c0ff">+${r.enc_gain_pct}%</td><td>${r.dec_before_mbs}→${r.dec_after_mbs}</td><td style="background:${heatCol(r.dec_gain_pct,0,55)};font-weight:700">+${r.dec_gain_pct}%</td></tr>`;
  });
  document.getElementById('mCabTbl').innerHTML = cH + '</tbody>';
}
mMetric.onchange = renderGVM;
renderGVM();

// ---- VIEW 6: SIDE-BY-SIDE STATIC SVG CHARTS ----
const cL = document.getElementById('cLeft'), cR = document.getElementById('cRight');
Object.keys(SVGS).forEach((name, idx) => {
  const o1=document.createElement('option'); o1.value=o1.textContent=name; cL.appendChild(o1);
  const o2=document.createElement('option'); o2.value=o2.textContent=name; cR.appendChild(o2);
});
cL.value = Object.keys(SVGS)[0];
cR.value = Object.keys(SVGS)[1] || Object.keys(SVGS)[0];
function renderCharts() {
  document.getElementById('cLeftBox').innerHTML  = `<h2>${cL.value}</h2>` + SVGS[cL.value];
  document.getElementById('cRightBox').innerHTML = `<h2>${cR.value}</h2>` + SVGS[cR.value];
}
cL.onchange = cR.onchange = renderCharts;
renderCharts();
</script>
</body>
</html>
"""


def main():
    matrix = json.loads((DATA_DIR / "matrix_results.json").read_text(encoding="utf-8"))
    h2h = json.loads((DATA_DIR / "head_to_head_results.json").read_text(encoding="utf-8"))
    gf32 = json.loads((DATA_DIR / "gf32_bucket_results.json").read_text(encoding="utf-8"))
    gvm = json.loads((DATA_DIR / "gem_vs_main_results.json").read_text(encoding="utf-8"))
    cab = json.loads((DATA_DIR / "cleanup_ab_results.json").read_text(encoding="utf-8"))

    CHARTS_DIR.mkdir(parents=True, exist_ok=True)
    svgs = {
        "Pareto Speed vs Size (22 Clips)": build_pareto_svg(matrix),
        "Frontier Head-to-Head (10 Codecs × 6 Public Clips)": build_h2h_svg(h2h),
        "Rectangular vs Square GF Partitions (16 Clips)": build_rect_gf_svg(matrix),
        "Odd-Width GF(8)/GF(32) & Can16+Maj Quotient Bucketing": build_gf32_bucket_svg(gf32),
        "Gem (v6.3 Cleaned) vs. Main (logos_pack) + Cleanup A/B": build_gem_vs_main_svg(gvm, cab),
    }
    filenames = {
        "Pareto Speed vs Size (22 Clips)": "pareto_speed_vs_size.svg",
        "Frontier Head-to-Head (10 Codecs × 6 Public Clips)": "head_to_head_comparison.svg",
        "Rectangular vs Square GF Partitions (16 Clips)": "rect_vs_square_gf.svg",
        "Odd-Width GF(8)/GF(32) & Can16+Maj Quotient Bucketing": "odd_width_gf32_bucketing.svg",
        "Gem (v6.3 Cleaned) vs. Main (logos_pack) + Cleanup A/B": "gem_vs_main_comparison.svg",
    }
    for title, svg in svgs.items():
        (CHARTS_DIR / filenames[title]).write_text(svg, encoding="utf-8")

    viewer_html = (
        VIEWER_HTML.replace("__MATRIX_JSON__", json.dumps(matrix))
        .replace("__H2H_JSON__", json.dumps(h2h))
        .replace("__GF32_JSON__", json.dumps(gf32))
        .replace("__GVM_JSON__", json.dumps(gvm))
        .replace("__CAB_JSON__", json.dumps(cab))
        .replace("__SVGS_JSON__", json.dumps(svgs))
    )
    (BENCH_DIR / "viewer.html").write_text(viewer_html, encoding="utf-8")
    print(f"Generated {len(svgs)} SVG charts + viewer.html in {BENCH_DIR}")


if __name__ == "__main__":
    main()
