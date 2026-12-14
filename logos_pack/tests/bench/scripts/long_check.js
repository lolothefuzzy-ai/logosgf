// Long-run check with the WebAssembly decoder (the player's): decode a whole .lgf in order, resuming at the next
// keyframe after a damaged frame (as the player does), then seek to every keyframe and decode 3 frames from there.
// Prints one line per decoded picture: "<mode> <frame> <sha1>", "damaged <frame>" for each skipped frame, and a
// final "peak_heap <bytes>".
//   node long_check.js path/to/lgfdec.js in.lgf
const fs = require('fs'), crypto = require('crypto');
const [, , mod, file] = process.argv;
require(require('path').resolve(mod))().then(M => {
  const b = fs.readFileSync(file);
  const recs = []; let o = 64;
  while (o + 4 <= b.length && b.toString('latin1', o, o + 4) !== 'LGFI') {
    const w = b.readUInt32LE(o), len = w & 0x7fffffff; recs.push({ o: o + 4, len, key: w >>> 31 }); o += 4 + len;
  }
  const hp = M._wd_malloc(64); M.HEAPU8.set(b.subarray(0, 64), hp);
  const d = M._wd_open(hp, 1); M._wd_free(hp);
  const pb = M._wd_picture_bytes(d);
  let cap = 0, inp = 0, peak = 0;
  const dec = r => {
    if (r.len > cap) { if (inp) M._wd_free(inp); cap = r.len * 2; inp = M._wd_malloc(cap); }
    M.HEAPU8.set(b.subarray(r.o, r.o + r.len), inp);
    const p = M._wd_decode(d, inp, r.len); peak = Math.max(peak, M.HEAPU8.length);
    return p ? crypto.createHash('sha1').update(M.HEAPU8.subarray(p, p + pb)).digest('hex') : null;
  };
  const out = [];
  for (let n = 0; n < recs.length; n++) {
    const h = dec(recs[n]);
    if (h) { out.push(`play ${n} ${h}`); continue; }
    out.push(`damaged ${n}`); M._wd_reset(d);
    let k = n + 1; while (k < recs.length && !recs[k].key) k++;
    n = k - 1;
  }
  for (let k = 0; k < recs.length; k++) {
    if (!recs[k].key) continue;
    M._wd_reset(d);
    for (let n = k; n < Math.min(k + 3, recs.length); n++) { const h = dec(recs[n]); out.push(h ? `seek ${n} ${h}` : `seekfail ${n}`); if (!h) break; }
  }
  out.push(`peak_heap ${peak}`);
  fs.writeSync(1, out.join('\n') + '\n');
});
