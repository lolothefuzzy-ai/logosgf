"""Interactive results dashboard: tests/bench/results/*.csv -> tests/bench/dashboard.html (one offline file, no
network, data embedded). Views: Overview (quadrant vs a chosen rival), Compare (any two configurations, per clip),
Frontier (speed vs size per clip), Versions, V1 tuning heat map (variant x clip, size/time/memory), V1 memory
frontier, speed vs resolution, V1 step (header coding, encoder speed), Stress, Reliability. Every view has a table toggle; hover gives values.
Palette: the validated reference palette (light and dark steps), status colours with glyphs, text in text inks.
usage: python3 dashboard.py"""
import csv, json, os

HERE = os.path.dirname(os.path.abspath(__file__))
RES = os.path.join(HERE, "..", "results")
OUT = os.path.join(HERE, "..", "dashboard.html")


def load(n):
    p = os.path.join(RES, n)
    return list(csv.DictReader(open(p))) if os.path.exists(p) else []


def num(r):
    o = {}
    for k, v in r.items():
        try: o[k] = float(v) if v not in ("", None) else None
        except ValueError: o[k] = v
    return o


data = {n: [num(r) for r in load(n + ".csv")] for n in
        ("matrix", "extra", "stress", "threads", "sweep", "canary", "interference_blocks", "interference")}
# V1 data (results/v1/*): tuning heat maps, memory frontier, speed vs resolution, version step.
for n in ("speed_res", "q11_mem_frontier", "q13_v1_version"):
    data[n] = [num(r) for r in load(os.path.join("v1", n + ".csv"))]
HEAT = [("tune", "tune_cells.csv", "Tuning matrix (v10sk, 38 clips, 1 thread)"),
        ("mem_small", "v1/mem_small/tune_cells.csv", "V1 memory: panel and history, ≤ 1080p + tall"),
        ("modes_small", "v1/modes_small/tune_cells.csv", "V1 modes: fast presets and value map"),
        ("hires_4k", "v1/hires_4k/tune_cells.csv", "High-res: 4K camera"),
        ("hires_4kscr", "v1/hires_4kscr/tune_cells.csv", "High-res: 4K screen mosaic"),
        ("hires_8k", "v1/hires_8k/tune_cells.csv", "High-res: 8K mosaic")]
data["heat"] = []
for key, f, label in HEAT:
    last = {}
    for r in load(f):
        if r.get("variant") in (None, "variant"): continue
        last[(r["variant"], r["clip"])] = r           # later runs of a cell replace earlier ones
    if last:
        data["heat"].append({"key": key, "label": label, "rows": [num(r) for r in last.values()]})
data["notes"] = {"encoder_speed": open(os.path.join(RES, "v1", "encoder_speed.txt")).read()
                 if os.path.exists(os.path.join(RES, "v1", "encoder_speed.txt")) else ""}

HTML = r"""<!DOCTYPE html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>logos_pack benchmark dashboard</title>
<style>
.viz-root{--surface-0:#f7f7f7;--surface-1:#ffffff;--text-primary:#191919;--text-secondary:#666666;--grid:#e7e7e7;--base:#c2c2c2;
 --s1:#257de0;--s2:#f47230;--s3:#00b894;--s4:#f2a600;--muted:#cfcfcf;--better:#257de0;--worse:#ec4647;--mid:#efefef;--good:#0aac23;--crit:#dc3c3d;--shade:#fde3cf}
@media (prefers-color-scheme: dark){:where(.viz-root):not([data-theme=light]){--surface-0:#111111;--surface-1:#191919;--text-primary:#efefef;
 --text-secondary:#9c9c9c;--grid:#2c2c2c;--base:#4a4a4a;--s1:#338ced;--s2:#e76624;--s3:#00a888;--muted:#4a4a4a;--better:#338ced;--worse:#eb6263;--mid:#383838;--shade:#4a3222}}
.viz-root[data-theme=dark]{--surface-0:#111111;--surface-1:#191919;--text-primary:#efefef;--text-secondary:#9c9c9c;--grid:#2c2c2c;--base:#4a4a4a;
 --s1:#338ced;--s2:#e76624;--s3:#00a888;--muted:#4a4a4a;--better:#338ced;--worse:#eb6263;--mid:#383838;--shade:#4a3222}
body{margin:0}
.viz-root{font:14px/1.45 system-ui,-apple-system,"Segoe UI",sans-serif;background:var(--surface-0);color:var(--text-primary);min-height:100vh;padding:20px 28px;box-sizing:border-box}
h1{font-size:20px;margin:0 0 2px}.sub{color:var(--text-secondary);margin:0 0 14px;font-size:13px}
nav{display:flex;gap:4px;flex-wrap:wrap;margin-bottom:12px}nav button{border:1px solid var(--base);background:var(--surface-1);color:var(--text-primary);
 padding:6px 12px;border-radius:6px;cursor:pointer;font:inherit}nav button[aria-selected=true]{background:var(--text-primary);color:var(--surface-1);border-color:var(--text-primary)}
.bar{display:flex;gap:14px;flex-wrap:wrap;align-items:center;margin:0 0 10px;font-size:13px;color:var(--text-secondary)}
.bar select,.bar label{font:inherit;color:var(--text-primary)}.bar select{background:var(--surface-1);border:1px solid var(--base);border-radius:5px;padding:3px 6px}
.card{background:var(--surface-1);border-radius:10px;padding:16px 18px;box-shadow:0 1px 2px rgba(0,0,0,.06)}
.card h2{font-size:15px;margin:0 0 2px}.card p.q{color:var(--text-secondary);margin:0 0 10px;font-size:12.5px}
svg text{fill:var(--text-secondary);font-size:11px}svg .ink{fill:var(--text-primary)}svg .lbl{fill:var(--text-primary);font-size:11px}
.tip{position:fixed;pointer-events:none;background:var(--surface-1);color:var(--text-primary);border:1px solid var(--base);border-radius:6px;
 padding:6px 9px;font-size:12px;box-shadow:0 2px 8px rgba(0,0,0,.18);display:none;max-width:320px;z-index:9}
table{border-collapse:collapse;font-size:12px;margin-top:8px;width:100%}th,td{padding:3px 8px;border-bottom:1px solid var(--grid);text-align:right}
th:first-child,td:first-child{text-align:left}th{color:var(--text-secondary);font-weight:600;position:sticky;top:0;background:var(--surface-1)}
.tw{max-height:360px;overflow:auto}.legend{display:flex;gap:14px;flex-wrap:wrap;font-size:12px;color:var(--text-secondary);margin:6px 0}
.sw{display:inline-block;width:10px;height:10px;border-radius:50%;margin-right:5px;vertical-align:-1px}
.toggle{margin-left:auto}.note{font-size:12px;color:var(--text-secondary);margin-top:8px}
</style></head>
<body><div class="viz-root" id="root">
<h1>logos_pack benchmark dashboard</h1>
<p class="sub">Every cell is lossless-verified. Times: best of repeats, one job on the machine at a time. Generated from tests/bench/results/*.csv.</p>
<nav id="nav"></nav>
<div class="bar" id="ctl"></div>
<div class="card"><h2 id="title"></h2><p class="q" id="q"></p><div id="legend" class="legend"></div><div id="chart"></div>
<div class="note" id="note"></div><div class="tw" id="table" hidden></div></div>
<div class="tip" id="tip"></div>
</div>
<script>
const D = __DATA__;
const CLIPS = ["bbb","clip","csgo","ducks","hgame","hui","mc3","pan","sc","scroll"];
const INTER = ["x264-veryslow","x265-slow","vp9-lossless","aom-lossless-c6","zmbv","qtrle"];
const INTRA = ["FFV1-L3","jxl-e7","webp-lossless","png","lcl-zlib9","tiff-deflate","qoi","utvideo","magicyuv","ffvhuff"];
const SKIP = new Set(["jpegls","v0.10-dev+h17+vmap","v0.10-dev+h17+hc"]);
const SHORT = {"x264-veryslow":"x264","x265-slow":"x265","vp9-lossless":"VP9","aom-lossless-c6":"AV1 (aom)","zmbv":"ZMBV","qtrle":"QT RLE",
 "FFV1-L3":"FFV1","jxl-e7":"JPEG XL","webp-lossless":"WebP","png":"PNG","lcl-zlib9":"LCL zlib","tiff-deflate":"TIFF","qoi":"QOI","utvideo":"UT Video",
 "magicyuv":"MagicYUV","ffvhuff":"FFVHuff"};
const BEST = "v0.10+h17+S1";
const short = c => SHORT[c] || c.replace("v0.10-dev","LP v0.10-dev").replace(/^v0\./,"LP v0.").replace("+hist17"," h17").replace("+h17"," h17");
const grp = c => INTER.includes(c) ? "inter" : INTRA.includes(c) ? "intra" : "logos";
const gcol = g => `var(--${g=="logos"?"s1":g=="inter"?"s2":"s3"})`;
const gm = a => { a = a.filter(v => v > 0); return a.length ? Math.exp(a.reduce((s,v)=>s+Math.log(v),0)/a.length) : NaN; };
const idx = rows => { const m = new Map(); rows.forEach(r => m.set(r.config+"|"+r.clip, r)); return m; };
const M = idx(D.matrix.filter(r => !SKIP.has(r.config))), X = idx(D.extra), ST = idx(D.stress);
const ok = r => r && r.exact === "PASS";
const cfgs = [...new Set(D.matrix.map(r => r.config))].filter(c => !SKIP.has(c));
const LOGOS = cfgs.filter(c => grp(c) == "logos"), COMP = cfgs.filter(c => grp(c) != "logos");
const $ = id => document.getElementById(id), tip = $("tip");
const NS = "http://www.w3.org/2000/svg";
function el(tag, at, parent, text) { const e = document.createElementNS(NS, tag); for (const k in at) e.setAttribute(k, at[k]); if (text != null) e.textContent = text; if (parent) parent.appendChild(e); return e; }
function hover(e, html) { e.addEventListener("mousemove", ev => { tip.innerHTML = html; tip.style.display = "block";
  tip.style.left = Math.min(ev.clientX + 14, innerWidth - 330) + "px"; tip.style.top = (ev.clientY + 12) + "px"; });
  e.addEventListener("mouseleave", () => tip.style.display = "none"); }
const fmt = (v, d=2) => v == null || isNaN(v) ? "–" : Math.abs(v) >= 100 ? v.toFixed(0) : v.toFixed(d);
function axes(W, H, m, xs, ys, xlog, ylog) {
  const sx = xlog ? v => m.l + (Math.log(v) - Math.log(xs[0])) / (Math.log(xs[1]) - Math.log(xs[0])) * (W - m.l - m.r) : v => m.l + (v - xs[0]) / (xs[1] - xs[0]) * (W - m.l - m.r);
  const sy = ylog ? v => H - m.b - (Math.log(v) - Math.log(ys[0])) / (Math.log(ys[1]) - Math.log(ys[0])) * (H - m.t - m.b) : v => H - m.b - (v - ys[0]) / (ys[1] - ys[0]) * (H - m.t - m.b);
  return [sx, sy];
}
function ticks(lo, hi, log) {
  if (log) { const t = []; for (let e = Math.floor(Math.log10(lo)); e <= Math.ceil(Math.log10(hi)); e++) for (const s of [1,2,5]) { const v = s * 10 ** e; if (v >= lo && v <= hi) t.push(v); } return t; }
  const step = 10 ** Math.floor(Math.log10((hi - lo) / 5)), n = [1,2,5,10].find(k => (hi - lo) / (k * step) <= 7) * step;
  const t = []; for (let v = Math.ceil(lo / n) * n; v <= hi + 1e-9; v += n) t.push(+v.toFixed(10)); return t;
}
function grid(svg, W, H, m, sx, sy, xt, yt, xl, yl, xf = v => v, yf = v => v) {
  xt.forEach(v => { el("line", {x1: sx(v), x2: sx(v), y1: m.t, y2: H - m.b, stroke: "var(--grid)"}, svg); el("text", {x: sx(v), y: H - m.b + 15, "text-anchor": "middle"}, svg, xf(v)); });
  yt.forEach(v => { el("line", {x1: m.l, x2: W - m.r, y1: sy(v), y2: sy(v), stroke: "var(--grid)"}, svg); el("text", {x: m.l - 6, y: sy(v) + 4, "text-anchor": "end"}, svg, yf(v)); });
  el("text", {x: (m.l + W - m.r) / 2, y: H - 6, "text-anchor": "middle"}, svg, xl);
  el("text", {x: 14, y: (m.t + H - m.b) / 2, transform: `rotate(-90 14 ${(m.t + H - m.b) / 2})`, "text-anchor": "middle"}, svg, yl);
}
const nice = v => v >= 1 ? v.toLocaleString() : String(v);
function table(cols, rows) { const t = $("table"); t.innerHTML = "<table><tr>" + cols.map(c => `<th>${c}</th>`).join("") + "</tr>" +
  rows.map(r => "<tr>" + r.map(v => `<td>${typeof v == "number" ? fmt(v) : v}</td>`).join("") + "</tr>").join("") + "</table>"; }
function legend(items) { $("legend").innerHTML = items.map(([l, c]) => `<span><span class="sw" style="background:${c}"></span>${l}</span>`).join(""); }
function ctl(html) { $("ctl").innerHTML = html + `<label class="toggle"><input type="checkbox" id="tv"> table view</label>
  <label><select id="theme"><option value="">theme: system</option><option value="light">light</option><option value="dark">dark</option></select></label>`;
  $("tv").checked = !$("table").hidden; $("tv").onchange = e => $("table").hidden = !e.target.checked;
  $("theme").value = $("root").getAttribute("data-theme") || ""; $("theme").onchange = e => { e.target.value ? $("root").setAttribute("data-theme", e.target.value) : $("root").removeAttribute("data-theme"); };
  document.querySelectorAll("#ctl select:not(#theme), #ctl input:not(#tv)").forEach(s => s.onchange = draw); }
const opt = (list, sel, lab = short) => list.map(c => `<option value="${c}" ${c == sel ? "selected" : ""}>${lab(c)}</option>`).join("");
const val = id => $(id) ? $(id).value : null;

const VIEWS = {
 overview: { name: "Overview", init() { ctl(`<label>speed <select id="o_m"><option value="enc_fps">encode</option><option value="dec_fps">decode</option></select></label>
   <label>logos_pack <select id="o_me">${opt(LOGOS, BEST)}</select></label>
   <label>rival <select id="o_r"><option value="best">best-compressing on each clip</option><option value="fast">fastest with ≥ 95% of our ratio</option>${opt(COMP, "")}</select></label>`); },
  draw() {
   const key = val("o_m"), me = val("o_me"), rmode = val("o_r");
   $("title").textContent = "Are we winning on balance?";
   $("q").textContent = "One dot per clip: right = faster than the rival, up = the rival's file is larger. Top-right is faster and smaller.";
   const pts = [];
   for (const k of CLIPS) { const a = M.get(me + "|" + k); if (!ok(a)) continue;
     let cands = COMP.map(c => M.get(c + "|" + k)).filter(r => ok(r) && r[key]);
     let r = null;
     if (rmode == "best") r = cands.sort((p, q) => q.ratio - p.ratio)[0];
     else if (rmode == "fast") r = cands.filter(c => c.ratio >= 0.95 * a.ratio).sort((p, q) => q[key] - p[key])[0];
     else r = M.get(rmode + "|" + k);
     if (ok(r) && r[key]) pts.push({k, a, r, x: a[key] / r[key], y: (r.bytes / a.bytes - 1) * 100}); }
   const W = 860, H = 460, m = {l: 64, r: 30, t: 16, b: 44}, svg = el("svg", {viewBox: `0 0 ${W} ${H}`, width: "100%"});
   if (!pts.length) { $("chart").replaceChildren(svg); return; }
   const xs = [Math.min(0.5, ...pts.map(p => p.x)) / 1.4, Math.max(2, ...pts.map(p => p.x)) * 1.6];
   const yv = pts.map(p => p.y), pad = Math.max(4, (Math.max(...yv) - Math.min(...yv)) * .12), ys = [Math.min(0, ...yv) - pad, Math.max(0, ...yv) + pad];
   const [sx, sy] = axes(W, H, m, xs, ys, true, false);
   grid(svg, W, H, m, sx, sy, ticks(...xs, true), ticks(...ys, false), (key == "enc_fps" ? "encode" : "decode") + " speed vs rival (× faster, log)", "rival's size vs logos_pack (% larger)", v => v + "×", v => v + "%");
   el("line", {x1: sx(1), x2: sx(1), y1: m.t, y2: H - m.b, stroke: "var(--text-secondary)"}, svg); el("line", {x1: m.l, x2: W - m.r, y1: sy(0), y2: sy(0), stroke: "var(--text-secondary)"}, svg);
   el("text", {x: W - m.r - 4, y: m.t + 12, "text-anchor": "end"}, svg, "faster and smaller"); el("text", {x: W - m.r - 4, y: H - m.b - 6, "text-anchor": "end"}, svg, "faster but larger");
   el("text", {x: m.l + 6, y: m.t + 12}, svg, "slower but smaller"); el("text", {x: m.l + 6, y: H - m.b - 6}, svg, "slower and larger");
   for (const p of pts) { const g = el("g", {}, svg);
     el("circle", {cx: sx(p.x), cy: sy(p.y), r: 14, fill: "transparent"}, g);
     el("circle", {cx: sx(p.x), cy: sy(p.y), r: 5.5, fill: "var(--s1)", stroke: "var(--surface-1)", "stroke-width": 2}, g);
     el("text", {x: sx(p.x) + 9, y: sy(p.y) - 6, class: "lbl"}, g, p.k);
     hover(g, `<b>${p.k}</b> · ${short(me)} vs ${short(p.r.config)}<br>ratio ${fmt(p.a.ratio)} vs ${fmt(p.r.ratio)} (rival ${p.y >= 0 ? "+" : ""}${p.y.toFixed(1)}% bytes)<br>${key == "enc_fps" ? "encode" : "decode"} ${fmt(p.a[key])} vs ${fmt(p.r[key])} fps (×${fmt(p.x)})`); }
   $("chart").replaceChildren(svg); legend([[short(me), "var(--s1)"]]);
   $("note").textContent = "Rival per clip is chosen among the timed reference codecs (1 thread). Slow codecs timed on 2 clips only appear in Compare and Frontier when timed.";
   table(["clip", "rival", "our ratio", "rival ratio", "rival bytes vs ours %", "our fps", "rival fps", "× faster"], pts.map(p => [p.k, short(p.r.config), p.a.ratio, p.r.ratio, p.y, p.a[key], p.r[key], p.x]));
  } },
 compare: { name: "Compare", init() { ctl(`<label>A <select id="c_a">${opt(cfgs, BEST)}</select></label><label>B <select id="c_b">${opt(cfgs, "x264-veryslow")}</select></label>`); },
  draw() {
   const A = val("c_a"), B = val("c_b");
   $("title").textContent = `${short(A)} vs ${short(B)}`;
   $("q").textContent = "Per clip, three measures side by side: blue = A is better, red = A is worse. Bars are A relative to B.";
   const rows = CLIPS.map(k => { const a = M.get(A + "|" + k) || X.get(A + "|" + k), b = M.get(B + "|" + k) || X.get(B + "|" + k);
     if (!ok(a) || !ok(b)) return null;
     return {k, a, b, size: (a.bytes / b.bytes - 1) * 100, enc: a.enc_fps && b.enc_fps ? a.enc_fps / b.enc_fps : null, dec: a.dec_fps && b.dec_fps ? a.dec_fps / b.dec_fps : null}; }).filter(Boolean);
   const W = 900, rh = 26, H = 60 + rh * rows.length, svg = el("svg", {viewBox: `0 0 ${W} ${H}`, width: "100%"});
   const cols = [["size (% bytes, A vs B)", "size", v => -v, v => (v > 0 ? "+" : "") + v.toFixed(1) + "%", false], ["encode speed (A/B, log)", "enc", v => Math.log(v), v => "×" + fmt(v), true], ["decode speed (A/B, log)", "dec", v => Math.log(v), v => "×" + fmt(v), true]];
   const cw = (W - 70) / 3;
   cols.forEach(([lab, key, good, f, log], ci) => {
     const x0 = 70 + ci * cw, vals = rows.map(r => r[key]).filter(v => v != null);
     const ext = Math.max(...vals.map(v => Math.abs(log ? Math.log(v) : v)), log ? Math.log(1.5) : 2) * 1.25;
     const sx = v => x0 + cw / 2 + (log ? Math.log(v) : v) / ext * (cw / 2 - 10);
     el("text", {x: x0 + cw / 2, y: 16, "text-anchor": "middle", class: "ink"}, svg, lab);
     el("line", {x1: sx(log ? 1 : 0), x2: sx(log ? 1 : 0), y1: 26, y2: H - 10, stroke: "var(--text-secondary)"}, svg);
     rows.forEach((r, i) => { const v = r[key]; if (v == null) { el("text", {x: x0 + cw / 2 + 6, y: 46 + i * rh}, svg, "not timed"); return; }
       const y = 32 + i * rh, z = sx(log ? 1 : 0), e = sx(v), g = el("g", {}, svg);
       el("rect", {x: Math.min(z, e), y, width: Math.max(1, Math.abs(e - z)), height: rh - 8, rx: 3, fill: good(v) > 0 ? "var(--better)" : "var(--worse)"}, g);
       el("text", {x: e + (e >= z ? 5 : -5), y: y + 13, "text-anchor": e >= z ? "start" : "end", class: "lbl"}, g, f(v));
       hover(g, `<b>${r.k}</b> · ${lab}<br>A ${short(A)}: ratio ${fmt(r.a.ratio)}, enc ${fmt(r.a.enc_fps)} fps, dec ${fmt(r.a.dec_fps)} fps<br>B ${short(B)}: ratio ${fmt(r.b.ratio)}, enc ${fmt(r.b.enc_fps)} fps, dec ${fmt(r.b.dec_fps)} fps`); });
   });
   rows.forEach((r, i) => el("text", {x: 4, y: 46 + i * rh, class: "ink"}, svg, r.k));
   $("chart").replaceChildren(svg); legend([["A better", "var(--better)"], ["A worse", "var(--worse)"]]);
   const g1 = gm(rows.map(r => r.a.ratio / r.b.ratio)), g2 = gm(rows.map(r => r.enc).filter(Boolean)), g3 = gm(rows.map(r => r.dec).filter(Boolean));
   $("note").textContent = `Geometric mean over ${rows.length} clips: ratio ×${fmt(g1, 3)}, encode ×${fmt(g2)}, decode ×${fmt(g3)} (A relative to B).`;
   table(["clip", "A ratio", "B ratio", "A bytes vs B %", "A enc fps", "B enc fps", "A dec fps", "B dec fps"], rows.map(r => [r.k, r.a.ratio, r.b.ratio, r.size, r.a.enc_fps ?? "–", r.b.enc_fps ?? "–", r.a.dec_fps ?? "–", r.b.dec_fps ?? "–"]));
  } },
 frontier: { name: "Frontier", init() { ctl(`<label>clip <select id="f_k">${opt(CLIPS, "mc3", c => c)}</select></label>
   <label>speed <select id="f_m"><option value="enc_fps">encode</option><option value="dec_fps">decode</option></select></label>
   <label><input type="checkbox" id="f_old" checked> older logos_pack iterations</label>`); },
  draw() {
   const k = val("f_k"), key = val("f_m"), old = $("f_old").checked;
   $("title").textContent = `Speed vs size on ${k}`;
   $("q").textContent = "Up and right is better. Points on the dashed line are not beaten on both axes by anything else.";
   let pts = cfgs.map(c => M.get(c + "|" + k) || X.get(c + "|" + k)).filter(r => ok(r) && r[key]);
   if (!old) pts = pts.filter(r => grp(r.config) != "logos" || r.config.startsWith("v0.10"));
   const fr = []; let by = -1; [...pts].sort((a, b) => b[key] - a[key] || b.ratio - a.ratio).forEach(p => { if (p.ratio > by) { fr.push(p); by = p.ratio; } });
   const fs = new Set(fr.map(p => p.config)), lp = fr.filter(p => grp(p.config) == "logos");
   const named = new Set(fr.filter(p => grp(p.config) != "logos").map(p => p.config));
   if (lp.length) { named.add(lp.reduce((a, b) => b.ratio > a.ratio ? b : a).config); named.add(lp.reduce((a, b) => b[key] > a[key] ? b : a).config); }
   const W = 860, H = 470, m = {l: 64, r: 30, t: 16, b: 44}, svg = el("svg", {viewBox: `0 0 ${W} ${H}`, width: "100%"});
   const xv = pts.map(p => p[key]), yv = pts.map(p => p.ratio), xs = [Math.min(...xv) / 1.5, Math.max(...xv) * 1.8], ys = [Math.min(...yv) / 1.3, Math.max(...yv) * 1.25];
   const [sx, sy] = axes(W, H, m, xs, ys, true, true);
   grid(svg, W, H, m, sx, sy, ticks(...xs, true), ticks(...ys, true), (key == "enc_fps" ? "encode" : "decode") + " frames per second (log)", "compression ratio (log)", nice, nice);
   el("polyline", {points: fr.map(p => sx(p[key]) + "," + sy(p.ratio)).join(" "), fill: "none", stroke: "var(--text-secondary)", "stroke-dasharray": "4 3"}, svg);
   for (const p of pts) { const on = fs.has(p.config), g = el("g", {}, svg);
     el("circle", {cx: sx(p[key]), cy: sy(p.ratio), r: 12, fill: "transparent"}, g);
     el("circle", {cx: sx(p[key]), cy: sy(p.ratio), r: on ? 6 : 4.5, fill: on ? gcol(grp(p.config)) : "var(--muted)", stroke: "var(--surface-1)", "stroke-width": 2}, g);
     if (named.has(p.config)) el("text", {x: sx(p[key]) + 9, y: sy(p.ratio) - 7, class: "lbl"}, g, short(p.config));
     hover(g, `<b>${short(p.config)}</b> on ${k}<br>ratio ${fmt(p.ratio)}<br>encode ${fmt(p.enc_fps)} fps · decode ${fmt(p.dec_fps)} fps<br>memory enc ${fmt(p.enc_mem_MB, 0)} MB · dec ${fmt(p.dec_mem_MB, 0)} MB${on ? "<br>on the frontier" : ""}`); }
   $("chart").replaceChildren(svg); legend([["logos_pack", "var(--s1)"], ["inter-frame codec", "var(--s2)"], ["intra-only codec", "var(--s3)"], ["beaten on both axes", "var(--muted)"]]);
   $("note").textContent = "1 thread. Slow codecs (AV1, JPEG XL, WebP, PNG, LCL) appear once timed (mc3, pan).";
   table(["configuration", "ratio", "enc fps", "dec fps", "enc MB", "dec MB", "frontier"], pts.sort((a, b) => b.ratio - a.ratio).map(p => [short(p.config), p.ratio, p.enc_fps, p.dec_fps ?? "–", p.enc_mem_MB ?? "–", p.dec_mem_MB ?? "–", fs.has(p.config) ? "yes" : ""]));
  } },
 versions: { name: "Versions", init() { ctl(`<label>measure <select id="v_m"><option value="ratio">compression ratio</option><option value="enc_fps">encode speed</option><option value="dec_fps">decode speed</option><option value="dec_mem_MB">decoder memory</option></select></label>`); },
  draw() {
   const key = val("v_m"), chain = ["v0.6","v0.7a","v0.7b","v0.7c","v0.8a","v0.8b","v0.8c","v0.9","v0.9+hist17","v0.10-dev+noPC","v0.10-dev+hist17","v0.10-dev+h17+S1","v0.10+h17+S1"].filter(c => cfgs.includes(c));
   $("title").textContent = "What each iteration changed";
   $("q").textContent = "Each clip indexed to v0.6 = 1 (thin lines); the thick line is the geometric mean. From v0.9 h17 on, every build has the tile history (2^17). Hover a point for each clip.";
   const W = 900, H = 440, m = {l: 56, r: 70, t: 16, b: 70}, svg = el("svg", {viewBox: `0 0 ${W} ${H}`, width: "100%"});
   const lines = CLIPS.map(k => { const b = M.get(chain[0] + "|" + k); const v = chain.map(c => { const r = M.get(c + "|" + k); return ok(r) && ok(b) && r[key] && b[key] ? r[key] / b[key] : null; }); return {k, v}; }).filter(l => l.v.every(x => x));
   if (!lines.length) { $("chart").replaceChildren(svg); return; }
   const g = chain.map((_, i) => gm(lines.map(l => l.v[i]))), all = lines.flatMap(l => l.v);
   const ys = [Math.min(...all, 1) * .95, Math.max(...all, 1) * 1.05], xs = [-0.3, chain.length - 0.7];
   const [sx, sy] = axes(W, H, m, xs, ys, false, false);
   grid(svg, W, H, m, sx, sy, [], ticks(...ys, false), "", "relative to v0.6", null, v => "×" + v);
   chain.forEach((c, i) => el("text", {x: sx(i), y: H - m.b + 14, transform: `rotate(35 ${sx(i)} ${H - m.b + 14})`}, svg, short(c).replace("LP ", "")));
   el("line", {x1: m.l, x2: W - m.r, y1: sy(1), y2: sy(1), stroke: "var(--text-secondary)"}, svg);
   for (const l of lines) { el("polyline", {points: l.v.map((v, i) => sx(i) + "," + sy(v)).join(" "), fill: "none", stroke: "var(--muted)", "stroke-width": 1.2}, svg);
     el("text", {x: sx(chain.length - 1) + 6, y: sy(l.v.at(-1)) + 4}, svg, l.k); }
   el("polyline", {points: g.map((v, i) => sx(i) + "," + sy(v)).join(" "), fill: "none", stroke: "var(--s1)", "stroke-width": 3}, svg);
   g.forEach((v, i) => { const e = el("g", {}, svg); el("circle", {cx: sx(i), cy: sy(v), r: 10, fill: "transparent"}, e); el("circle", {cx: sx(i), cy: sy(v), r: 4.5, fill: "var(--s1)"}, e);
     hover(e, `<b>${short(chain[i])}</b><br>geometric mean ×${fmt(v, 3)}<br>` + lines.map(l => `${l.k}: ×${fmt(l.v[i], 3)}`).join("<br>")); });
   $("chart").replaceChildren(svg); legend([["geometric mean of clips", "var(--s1)"], ["each clip", "var(--muted)"]]);
   $("note").textContent = "";
   table(["version"].concat(lines.map(l => l.k), ["geo. mean"]), chain.map((c, i) => [short(c)].concat(lines.map(l => l.v[i]), [g[i]])));
  } },
 heat: { name: "Tuning heat map", init() { ctl(`<label>run <select id="h_s">${D.heat.map(h => `<option value="${h.key}">${h.label}</option>`).join("")}</select></label>
   <label>measure <select id="h_m"><option value="bytes">size</option><option value="enc_s">encode time</option><option value="dec_s">decode time</option><option value="dec_mib">decoder memory (counted)</option></select></label>
   <label>clips <select id="h_o"><option value="res">by group, then resolution</option><option value="name">by name</option></select></label>`); },
  draw() {
   const H0 = D.heat.find(h => h.key == val("h_s")), key = val("h_m");
   const LIM = {bytes: 5, enc_s: 60, dec_s: 60, dec_mib: 100}[key], LIN = LIM / 50;
   $("title").textContent = H0.label + " — " + {bytes: "size", enc_s: "encode time", dec_s: "decode time", dec_mib: "decoder memory"}[key] + " vs defaults";
   $("q").textContent = "Each cell is one variant on one clip, relative to the default build on that clip. Blue = smaller/faster, orange = larger/slower, gray = no change. Colour is symmetric-log, saturating at ±" + LIM + "%. ✕ = not lossless or killed.";
   const rows = H0.rows, base = new Map(rows.filter(r => r.variant == "base").map(r => [r.clip, r]));
   const has = rows.some(r => r[key] != null);
   let clips = [...base.keys()];
   const meta = new Map(rows.map(r => [r.clip, r]));
   clips.sort(val("h_o") == "name" ? (a, b) => a.localeCompare(b) : (a, b) => String(meta.get(a).group).localeCompare(String(meta.get(b).group)) || meta.get(a).W * meta.get(a).H - meta.get(b).W * meta.get(b).H || a.localeCompare(b));
   const R = new Map(rows.map(r => [r.variant + "|" + r.clip, r]));
   const rel = (v, k) => { const r = R.get(v + "|" + k), b = base.get(k); if (!r || r.status != "PASS" || !b || !r[key] || !b[key]) return r ? (r.status != "PASS" ? "fail" : null) : undefined; return (r[key] / b[key] - 1) * 100; };
   const vars = [...new Set(rows.map(r => r.variant))].filter(v => v != "base").map(v => {
     const xs = clips.map(k => rel(v, k)).filter(x => typeof x == "number"); return {v, g: xs.length ? (gm(xs.map(x => 1 + x / 100)) - 1) * 100 : NaN}; }).sort((a, b) => a.g - b.g);
   const cw = Math.max(18, Math.min(64, 640 / clips.length)), rh = 24, L = 120, T = 130, W = L + cw * clips.length + 90, Hh = T + rh * vars.length + 12;
   const svg = el("svg", {viewBox: `0 0 ${W} ${Hh}`, width: W, style: "max-width:100%;height:auto"});
   const sl = v => Math.sign(v) * Math.min(1, Math.log1p(Math.abs(v) / LIN) / Math.log1p(LIM / LIN));
   const col = v => { const t = sl(v), p = Math.round(Math.abs(t) * 100); return Math.abs(v) < 1e-9 ? "var(--mid)" : `color-mix(in oklab, var(${t < 0 ? "--s1" : "--s2"}) ${p}%, var(--mid))`; };
   const short2 = k => k.replace(/_(\d+)x(\d+)$/, "");
   clips.forEach((k, j) => { const x = L + j * cw + cw / 2; el("text", {x, y: T - 6, transform: `rotate(-55 ${x} ${T - 6})`}, svg, short2(k)); });
   el("text", {x: L + cw * clips.length + 8, y: T - 6, class: "ink"}, svg, "geo. mean");
   vars.forEach(({v, g}, i) => { const y = T + i * rh;
     el("text", {x: L - 8, y: y + 16, "text-anchor": "end", class: "ink"}, svg, v);
     clips.forEach((k, j) => { const x = L + j * cw, d = rel(v, k), e = el("g", {}, svg), r = R.get(v + "|" + k), b = base.get(k);
       if (d === undefined) { el("text", {x: x + cw / 2, y: y + 16, "text-anchor": "middle"}, e, "·"); return; }
       if (d === "fail") { el("rect", {x: x + 1, y: y + 1, width: cw - 2, height: rh - 2, rx: 2, fill: "var(--crit)"}, e); el("text", {x: x + cw / 2, y: y + 16, "text-anchor": "middle", style: "fill:#fff;font-weight:700"}, e, "✕"); }
       else if (d === null) { el("rect", {x: x + 1, y: y + 1, width: cw - 2, height: rh - 2, rx: 2, fill: "none", stroke: "var(--grid)"}, e); }
       else el("rect", {x: x + 1, y: y + 1, width: cw - 2, height: rh - 2, rx: 2, fill: col(d)}, e);
       hover(e, `<b>${v}</b> on ${k}${r ? ` (${r.W}×${r.H}, ${r.frames} frames, ${r.group})` : ""}<br>` + (d === "fail" ? `status ${r.status}` : d == null ? "not measured" :
         `${(d >= 0 ? "+" : "") + d.toFixed(3)}% vs defaults<br>size ${fmt(r.bytes / 1e6, 3)} MB vs ${fmt(b.bytes / 1e6, 3)} MB<br>encode ${fmt(r.enc_s)} s vs ${fmt(b.enc_s)} s` +
         (r.dec_mib != null ? `<br>decoder ${fmt(r.dec_mib, 0)} MiB vs ${fmt(b.dec_mib, 0)} MiB (hist ${r.key_hist}, panel ${r.key_panel})` : ""))); });
     el("text", {x: L + cw * clips.length + 8, y: y + 16, class: "lbl"}, svg, isNaN(g) ? "–" : (g >= 0 ? "+" : "") + g.toFixed(g == 0 || Math.abs(g) >= 1 ? 2 : 3) + "%"); });
   $("chart").replaceChildren(svg);
   legend([[`−${LIM}% or better`, "var(--s1)"], ["no change", "var(--mid)"], [`+${LIM}% or worse`, "var(--s2)"], ["not lossless / killed ✕", "var(--crit)"]]);
   $("note").textContent = has ? `Rows sorted by geometric mean over the clips measured (best first). ${clips.length} clips, ${vars.length} variants. Timings come from parallel lanes and are noisier than sizes.` : "This run did not record this measure.";
   table(["variant"].concat(clips.map(short2), ["geo. mean %"]), vars.map(({v, g}) => [v].concat(clips.map(k => { const d = rel(v, k); return d === undefined || d === null ? "–" : d === "fail" ? "FAIL" : +d.toFixed(3); }), [g])));
  } },
 memory: { name: "Memory frontier", init() { const P = [...new Set(D.q11_mem_frontier.map(r => r.panel))];
   ctl(`<label>resolution class <select id="m_p">${P.map(p => `<option value="${p}">${p}</option>`).join("")}</select></label>`); },
  draw() {
   const P = val("m_p"), pts = D.q11_mem_frontier.filter(r => r.panel == P);
   $("title").textContent = "Decoder memory vs size: " + P;
   $("q").textContent = "Left = less decoder memory, down = smaller files. Panel depth and tile-history size are the two memory knobs; the lines walk each knob from off to large. Vertical scale is symmetric-log so ±0.01% and ±1% both show.";
   const fam = v => v.startsWith("panel") ? "panel" : v.startsWith("hist") ? "hist" : v == "base" ? "base" : "other";
   const FC = {panel: "var(--s1)", hist: "var(--s2)", base: "var(--text-primary)", other: "var(--s3)"};
   const W = 860, H = 440, m = {l: 70, r: 120, t: 20, b: 46}, svg = el("svg", {viewBox: `0 0 ${W} ${H}`, width: "100%"});
   const L0 = 0.01, f = v => Math.sign(v) * Math.log10(1 + Math.abs(v) / L0);
   const yv = pts.map(p => p.size_vs_base_pct), ylo = Math.min(-0.01, ...yv), yhi = Math.max(0.1, ...yv);
   const xv = pts.map(p => p.dec_mib_geomean), xs = [Math.min(...xv) / 1.3, Math.max(...xv) * 1.3];
   const [sx, sy0] = axes(W, H, m, xs, [f(ylo) - 0.15, f(yhi) + 0.15], true, false), sy = v => sy0(f(v));
   const yt = [-1, -0.1, -0.01, 0, 0.01, 0.1, 1, 10].filter(v => v >= ylo * 1.01 - 1e-9 && v <= yhi * 1.4);
   grid(svg, W, H, m, sx, sy, ticks(...xs, true), yt, "decoder memory, counted (MiB, geometric mean over clips, log)", "size vs defaults (%)", nice, v => (v > 0 ? "+" : "") + v + "%");
   el("line", {x1: m.l, x2: W - m.r, y1: sy(0), y2: sy(0), stroke: "var(--text-secondary)"}, svg);
   for (const F of ["panel", "hist"]) { const s = pts.filter(p => fam(p.variant) == F || p.variant == "base").sort((a, b) => a.dec_mib_geomean - b.dec_mib_geomean);
     if (s.length > 1) el("polyline", {points: s.map(p => sx(p.dec_mib_geomean) + "," + sy(p.size_vs_base_pct)).join(" "), fill: "none", stroke: FC[F], "stroke-width": 2}, svg); }
   for (const p of pts) { const g = el("g", {}, svg), x = sx(p.dec_mib_geomean), y = sy(p.size_vs_base_pct);
     el("circle", {cx: x, cy: y, r: 13, fill: "transparent"}, g);
     el("circle", {cx: x, cy: y, r: p.variant == "base" ? 6.5 : 5, fill: FC[fam(p.variant)], stroke: "var(--surface-1)", "stroke-width": 2}, g);
     el("text", {x: x + 9, y: y - 8, class: "lbl"}, g, p.variant + " (" + p.used_hist_panel + ")");
     hover(g, `<b>${p.variant}</b> · ${p.used_hist_panel}<br>decoder ${fmt(p.dec_mib_geomean, 1)} MiB (geo. mean of ${p.clips} clips)<br>size ${p.size_vs_base_pct >= 0 ? "+" : ""}${p.size_vs_base_pct.toFixed(3)}% vs defaults`); }
   $("chart").replaceChildren(svg); legend([["defaults (h17, panel 16 or budgeted)", "var(--text-primary)"], ["panel depth", "var(--s1)"], ["tile history", "var(--s2)"], ["both large / no budget", "var(--s3)"]]);
   $("note").textContent = "Shipped: panel budget 128 MiB with floor 4 cuts the default decoder to 293 MiB at 4K (from 553), 262 MiB on tall screens (from 406) and 777 MiB at 8K (from 872), with bytes identical within 0.001%. Points here are the runs before the budget; nobud_p16 is the unbudgeted panel 16.";
   table(["variant", "hist / panel used", "decoder MiB", "size vs defaults %", "clips"], pts.map(p => [p.variant, p.used_hist_panel, p.dec_mib_geomean, +p.size_vs_base_pct.toFixed(3), p.clips]));
  } },
 speed: { name: "Speed vs resolution", init() { ctl(`<label>measure <select id="s_m"><option value="enc_fps">encode fps</option><option value="dec_fps">decode fps</option><option value="enc_rss_mb">encoder peak RSS (MB)</option><option value="dec_mib">decoder memory, counted (MiB)</option></select></label>`); },
  draw() {
   const key = val("s_m"), R = D.speed_res.filter(r => r.status == "PASS" && r[key]);
   $("title").textContent = "How speed and memory scale with resolution";
   $("q").textContent = "One dot per clip and thread count; lines join the geometric mean at each resolution. Defaults (h17, panel 16), 20 frames.";
   const W = 860, H = 420, m = {l: 64, r: 110, t: 16, b: 46}, svg = el("svg", {viewBox: `0 0 ${W} ${H}`, width: "100%"});
   const mp = r => r.W * r.H / 1e6, xv = R.map(mp), yv = R.map(r => r[key]);
   const xs = [Math.min(...xv) / 1.4, Math.max(...xv) * 1.4], ys = [Math.min(...yv) / 1.5, Math.max(...yv) * 1.5];
   const [sx, sy] = axes(W, H, m, xs, ys, true, true);
   grid(svg, W, H, m, sx, sy, ticks(...xs, true), ticks(...ys, true), "megapixels per frame (log)", {enc_fps: "encode fps", dec_fps: "decode fps", enc_rss_mb: "encoder RSS MB", dec_mib: "decoder MiB"}[key] + " (log)", nice, nice);
   const TH = [...new Set(R.map(r => r.threads))].sort((a, b) => a - b), TC = ["var(--s1)", "var(--s2)", "var(--s3)", "var(--s4, #f2a600)"];
   TH.forEach((t, ti) => { const by = new Map(); R.filter(r => r.threads == t).forEach(r => { const k = mp(r); by.set(k, (by.get(k) || []).concat([r[key]])); });
     const line = [...by.entries()].sort((a, b) => a[0] - b[0]).map(([k, v]) => [k, gm(v)]);
     el("polyline", {points: line.map(([k, v]) => sx(k) + "," + sy(v)).join(" "), fill: "none", stroke: TC[ti], "stroke-width": 2}, svg);
     const lst = line.at(-1); el("text", {x: sx(lst[0]) + 10, y: sy(lst[1]) + 4, class: "lbl"}, svg, t + (t == 1 ? " thread" : " threads"));
     R.filter(r => r.threads == t).forEach(r => { const g = el("g", {}, svg), x = sx(mp(r)), y = sy(r[key]);
       el("circle", {cx: x, cy: y, r: 11, fill: "transparent"}, g); el("circle", {cx: x, cy: y, r: 4.5, fill: TC[ti], stroke: "var(--surface-1)", "stroke-width": 2}, g);
       hover(g, `<b>${r.clip}</b> · ${t} thread${t > 1 ? "s" : ""}<br>encode ${fmt(r.enc_fps)} fps · decode ${fmt(r.dec_fps)} fps<br>encoder RSS ${fmt(r.enc_rss_mb, 0)} MB · decoder ${fmt(r.dec_mib, 0)} MiB counted<br>hist ${r.key_hist}, panel ${r.key_panel}`); }); });
   $("chart").replaceChildren(svg); legend(TH.map((t, i) => [t + (t == 1 ? " thread" : " threads"), TC[i]]));
   $("note").textContent = "Decoder memory is the codec's counted allocation (what mem_limit caps); RSS includes the harness's frame buffers.";
   table(["clip", "threads", "W", "H", "enc fps", "dec fps", "enc RSS MB", "dec MiB"], R.map(r => [r.clip, r.threads, r.W, r.H, r.enc_fps, r.dec_fps, r.enc_rss_mb, r.dec_mib]));
  } },
 v1step: { name: "V1 step", init() { ctl(`<label>chart <select id="v1_c"><option value="ver">header coding vs v10split (size)</option><option value="enc">encoder speed work (instructions)</option></select></label>`); },
  draw() {
   const c = val("v1_c"); let rows, lab, hov;
   if (c == "ver") { rows = D.q13_v1_version.map(r => ({k: r.clip, v: r.change_pct, r})).sort((a, b) => a.v - b.v);
     $("title").textContent = "What V1 header coding changed, per clip";
     $("q").textContent = "Bytes of the V1 build relative to v10split (the build before header coding). Blue = smaller. 60 frames per clip, all lossless.";
     lab = v => v.toFixed(2) + "%"; hov = x => `<b>${x.k}</b><br>${x.r.v10split_bytes.toLocaleString()} → ${x.r.current_bytes.toLocaleString()} bytes<br>${x.v.toFixed(3)}%`;
   } else { rows = []; let sec = "";
     for (const ln of D.notes.encoder_speed.split("\n")) { if (/^\d\./.test(ln)) sec = ln.includes("LB") ? "lower bound (rejected)" : "G-channel cost cache (shipped)";
       const mm = ln.match(/^\s+(\w+)(?: \w+)?:?\s.*?([\d.]+) G -> ([\d.]+) G/); if (mm) rows.push({k: mm[1] + " · " + sec, v: (mm[3] / mm[2] - 1) * 100, a: +mm[2], b: +mm[3]}); }
     $("title").textContent = "Encoder speed work: instruction counts";
     $("q").textContent = "Encoder instructions (callgrind, 3 frames, defaults) relative to the build before each change. Blue = fewer instructions. Both keep bytes identical.";
     lab = v => (v > 0 ? "+" : "") + v.toFixed(1) + "%"; hov = x => `<b>${x.k}</b><br>${x.a} G → ${x.b} G instructions<br>${lab(x.v)}`; }
   const W = 860, rh = 28, L = 260, H = 40 + rh * rows.length, svg = el("svg", {viewBox: `0 0 ${W} ${H}`, width: "100%"});
   const ext = Math.max(...rows.map(x => Math.abs(x.v))) * 1.2, sx = v => L + (W - L - 60) / 2 + v / ext * ((W - L - 60) / 2);
   el("line", {x1: sx(0), x2: sx(0), y1: 10, y2: H - 10, stroke: "var(--text-secondary)"}, svg);
   rows.forEach((x, i) => { const y = 20 + i * rh, g = el("g", {}, svg), z = sx(0), e = sx(x.v);
     el("rect", {x: L - 250, y, width: W, height: rh - 4, fill: "transparent"}, g);
     el("text", {x: L - 10, y: y + 15, "text-anchor": "end", class: "ink"}, g, x.k);
     el("rect", {x: Math.min(z, e), y: y + 2, width: Math.max(1, Math.abs(e - z)), height: rh - 10, rx: 3, fill: x.v <= 0 ? "var(--s1)" : "var(--s2)"}, g);
     el("text", {x: e + (x.v >= 0 ? 6 : -6), y: y + 15, "text-anchor": x.v >= 0 ? "start" : "end", class: "lbl"}, g, lab(x.v)); hover(g, hov(x)); });
   $("chart").replaceChildren(svg); legend([["smaller / fewer", "var(--s1)"], ["larger / more", "var(--s2)"]]);
   const g = gm(rows.map(x => 1 + x.v / 100));
   $("note").textContent = c == "ver" ? `Geometric mean ${((g - 1) * 100).toFixed(2)}% over ${rows.length} clips; every clip is smaller.` : "Remaining 4K encoder profile: chan_cost 41%, sub-pel interpolation 18%. Next: share sub-pel interpolation between the SAD search and the exact pass; order candidates best-first.";
   table(c == "ver" ? ["clip", "v10split bytes", "V1 bytes", "change %"] : ["clip · change", "before G", "after G", "change %"],
     rows.map(x => c == "ver" ? [x.k, x.r.v10split_bytes, x.r.current_bytes, +x.v.toFixed(3)] : [x.k, x.a, x.b, +x.v.toFixed(2)]));
  } },
 stress: { name: "Stress", init() { ctl(``); },
  draw() {
   $("title").textContent = "Stress clips: which mechanism breaks which codec";
   $("q").textContent = "Size relative to the best codec on each synthetic clip (×1 = best). Darker = further from the best. ✕ = not lossless.";
   const sc = [...new Set(D.stress.map(r => r.clip))].sort(), cs = [...new Set(D.stress.map(r => r.config))].filter(c => !SKIP.has(c));
   const best = {}; sc.forEach(k => best[k] = Math.min(...D.stress.filter(r => r.clip == k && ok(r)).map(r => r.bytes)));
   const rowsC = cs.map(c => ({c, g: gm(sc.map(k => { const r = ST.get(c + "|" + k); return ok(r) ? r.bytes / best[k] : null; }).filter(Boolean))})).sort((a, b) => a.g - b.g);
   const cw = 30, rh = 22, L = 150, T = 110, W = L + cw * sc.length + 70, H = T + rh * rowsC.length + 10, svg = el("svg", {viewBox: `0 0 ${W} ${H}`, width: "100%"});
   sc.forEach((k, j) => el("text", {x: L + j * cw + cw / 2, y: T - 6, transform: `rotate(-55 ${L + j * cw + cw / 2} ${T - 6})`}, svg, k));
   el("text", {x: L + cw * sc.length + 8, y: T - 6, class: "ink"}, svg, "mean");
   const shade = v => { const t = Math.min(1, Math.log(v) / Math.log(8)); const a = ["#cce3fd","#9dc8f7","#6aabf1","#338ced","#2370cd","#1757ac","#0e3d7e"]; return a[Math.round(t * (a.length - 1))]; };
   rowsC.forEach(({c, g}, i) => { el("text", {x: L - 8, y: T + i * rh + 15, "text-anchor": "end", class: "ink"}, svg, short(c));
     sc.forEach((k, j) => { const r = ST.get(c + "|" + k), x = L + j * cw, y = T + i * rh, e = el("g", {}, svg);
       if (!r) { el("text", {x: x + cw / 2, y: y + 15, "text-anchor": "middle"}, e, "·"); return; }
       if (!ok(r)) { el("rect", {x: x + 1, y: y + 1, width: cw - 2, height: rh - 2, rx: 2, fill: "var(--crit)"}, e); el("text", {x: x + cw / 2, y: y + 15, "text-anchor": "middle", style: "fill:#fff;font-weight:700"}, e, "✕"); }
       else { const v = r.bytes / best[k]; el("rect", {x: x + 1, y: y + 1, width: cw - 2, height: rh - 2, rx: 2, fill: shade(v)}, e);
         if (v < 1.0005) el("text", {x: x + cw / 2, y: y + 15, "text-anchor": "middle", style: "fill:#0e3d7e;font-weight:700"}, e, "★"); }
       hover(e, `<b>${short(c)}</b> on ${k}<br>${ok(r) ? `×${fmt(r.bytes / best[k], 3)} of the best · ratio ${fmt(r.ratio)}` : "FAIL: decoded output differs from the input"}`); });
     el("text", {x: L + cw * sc.length + 8, y: T + i * rh + 15, class: "lbl"}, svg, "×" + fmt(g)); });
   $("chart").replaceChildren(svg); legend([["×1 (best) ★", "#cce3fd"], ["×2", "#6aabf1"], ["×8 or more", "#0e3d7e"], ["not lossless ✕", "var(--crit)"]]);
   $("note").textContent = "Rows sorted by geometric-mean gap to the best (failed cells excluded from the mean).";
   table(["codec"].concat(sc, ["mean"]), rowsC.map(({c, g}) => [short(c)].concat(sc.map(k => { const r = ST.get(c + "|" + k); return !r ? "–" : ok(r) ? r.bytes / best[k] : "FAIL"; }), [g])));
  } },
 reliability: { name: "Reliability", init() { ctl(``); },
  draw() {
   $("title").textContent = "Can the timings be trusted?";
   $("q").textContent = "A fixed canary job ran before every clip block. Spikes are host noise; shaded blocks overlapped other work on this machine (listed below).";
   const order = ["1t", "mt", "sweep", "slow"], bad = new Set(D.interference_blocks.map(r => r.campaign + "|" + r.rep + "|" + r.clip_block));
   const c = [...D.canary].sort((a, b) => (order.indexOf(a.campaign) - order.indexOf(b.campaign)) || (a.rep - b.rep) || (CLIPS.indexOf(a.clip_block) - CLIPS.indexOf(b.clip_block)));
   const W = 900, H = 320, m = {l: 56, r: 20, t: 20, b: 40}, svg = el("svg", {viewBox: `0 0 ${W} ${H}`, width: "100%"});
   const yv = c.map(r => r.enc_s), ys = [Math.min(...yv) * .95, Math.max(...yv) * 1.05], [sx, sy] = axes(W, H, m, [-0.5, c.length - 0.5], ys, false, false);
   c.forEach((r, i) => { if (bad.has(r.campaign + "|" + r.rep + "|" + r.clip_block)) el("rect", {x: sx(i - .5), y: m.t, width: sx(i + .5) - sx(i - .5), height: H - m.t - m.b, fill: "var(--shade)"}, svg); });
   grid(svg, W, H, m, sx, sy, [], ticks(...ys, false), "canary runs in campaign order", "canary encode (s)");
   const q = [...yv].sort((a, b) => a - b)[Math.floor(yv.length / 4)];
   el("line", {x1: m.l, x2: W - m.r, y1: sy(q * 1.25), y2: sy(q * 1.25), stroke: "var(--base)", "stroke-dasharray": "4 3"}, svg);
   el("polyline", {points: c.map((r, i) => sx(i) + "," + sy(r.enc_s)).join(" "), fill: "none", stroke: "var(--muted)"}, svg);
   c.forEach((r, i) => { const e = el("g", {}, svg); el("circle", {cx: sx(i), cy: sy(r.enc_s), r: 9, fill: "transparent"}, e);
     el("circle", {cx: sx(i), cy: sy(r.enc_s), r: 3.5, fill: r.enc_s > q * 1.25 ? "var(--worse)" : "var(--s1)"}, e);
     hover(e, `${r.campaign} repeat ${r.rep}, block ${r.clip_block}<br>canary encode ${fmt(r.enc_s, 3)} s, decode ${fmt(r.dec_s, 3)} s${bad.has(r.campaign + "|" + r.rep + "|" + r.clip_block) ? "<br>overlapped side work" : ""}`); });
   $("chart").replaceChildren(svg); legend([["quiet", "var(--s1)"], ["> +25% over the quiet level", "var(--worse)"], ["block overlapped side work", "var(--shade)"]]);
   $("note").innerHTML = D.interference.map(r => `<div>${r.start} → ${r.end}: ${r.what} (${r.affected_blocks}). Remedy: ${r.remedy}</div>`).join("");
   table(["phase", "repeat", "block", "encode s", "decode s", "overlapped"], c.map(r => [r.campaign, r.rep, r.clip_block, r.enc_s, r.dec_s, bad.has(r.campaign + "|" + r.rep + "|" + r.clip_block) ? "yes" : ""]));
  } },
};
let cur = "overview";
function draw() { VIEWS[cur].draw(); }
function show(v) { cur = v; document.querySelectorAll("#nav button").forEach(b => b.setAttribute("aria-selected", b.dataset.v == v)); VIEWS[v].init(); draw(); }
$("nav").innerHTML = Object.entries(VIEWS).map(([k, v]) => `<button data-v="${k}" aria-selected="false">${v.name}</button>`).join("");
document.querySelectorAll("#nav button").forEach(b => b.onclick = () => show(b.dataset.v));
show("overview");
</script></body></html>"""

open(OUT, "w").write(HTML.replace("__DATA__", json.dumps(data, separators=(",", ":"))))
print("dashboard", OUT, os.path.getsize(OUT) // 1024, "KB")
