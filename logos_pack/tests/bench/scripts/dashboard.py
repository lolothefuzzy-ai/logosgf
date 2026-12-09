"""Interactive results dashboard: tests/bench/results/*.csv -> tests/bench/dashboard.html (one offline file, no
network, data embedded). Views: Overview (quadrant vs a chosen rival), Compare (any two configurations, per clip),
Frontier (speed vs size per clip), Versions, Stress, Reliability. Every view has a table toggle; hover gives values.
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

HTML = r"""<!DOCTYPE html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>logos_pack benchmark dashboard</title>
<style>
.viz-root{--surface-0:#f7f7f7;--surface-1:#ffffff;--text-primary:#191919;--text-secondary:#666666;--grid:#e7e7e7;--base:#c2c2c2;
 --s1:#257de0;--s2:#f47230;--s3:#00b894;--muted:#cfcfcf;--better:#257de0;--worse:#ec4647;--mid:#efefef;--good:#0aac23;--crit:#dc3c3d;--shade:#fde3cf}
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
