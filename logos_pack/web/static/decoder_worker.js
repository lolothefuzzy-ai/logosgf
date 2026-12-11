// Decoder worker: logos_pack compiled to WebAssembly. Uses lgfdec_mt (slice threads) when the page is cross-origin
// isolated (SharedArrayBuffer available), else lgfdec (one thread). Output is identical. Messages:
//   {type:'init', w, h, rgba, threads} -> {type:'ready', threads} | {type:'error', err}
//       rgba: false = RGB24 frames (WebGL upload), true = RGBA (canvas ImageData); threads: 0 = auto
//   {type:'frame', data:Uint8Array, n, key, gen} -> {type:'frame', n, pix:ArrayBuffer, ms, gen} | {type:'error', n, err, gen}
//   {type:'reset'} (before decoding from a keyframe after a seek)
// Emscripten starts its helper threads from this script's URL with the name 'em-pthread': such a worker only loads
// the runtime, which takes over its messages.
if (self.name === 'em-pthread') importScripts('/static/lgfdec_mt.js');
else main();
function main() {
  const MT = self.crossOriginIsolated === true && typeof SharedArrayBuffer !== 'undefined';
  importScripts(MT ? '/static/lgfdec_mt.js' : '/static/lgfdec.js');
  let M, d = 0, w = 0, h = 0, inPtr = 0, inCap = 0, outPtr = 0, rgba = false, nthr = 1;
  const ready = MT ? LgfDecoderMT().then(m => { M = m; })
                   : LgfDecoder().then(m => { M = m; });
  const heap = () => new Uint8Array(M.wasmMemory.buffer);   // fresh view: memory may have grown (shared or not)
  onmessage = async e => {
    await ready;
    const m = e.data;
    if (m.type === 'init') {
      if (d) M._wd_destroy(d);
      w = m.w; h = m.h; rgba = !!m.rgba;
      nthr = MT ? (m.threads || Math.min(8, navigator.hardwareConcurrency || 4)) : 1;
      d = M._wd_create(w, h, nthr);
      if (outPtr) { M._wd_free(outPtr); outPtr = 0; }
      if (rgba) outPtr = M._wd_malloc(w * h * 4);
      postMessage(d ? { type: 'ready', threads: nthr, mt: MT } : { type: 'error', err: -1 });
    } else if (m.type === 'reset') {
      M._wd_reset(d);
    } else if (m.type === 'frame') {
      if (m.data.length > inCap) { if (inPtr) M._wd_free(inPtr); inCap = m.data.length * 2; inPtr = M._wd_malloc(inCap); }
      heap().set(m.data, inPtr);
      const t0 = performance.now();
      let p = 0, n = 0;
      if (rgba) { if (M._wd_decode(d, inPtr, m.data.length, outPtr)) { p = outPtr; n = w * h * 4; } }
      else { p = M._wd_decode_rgb(d, inPtr, m.data.length); n = w * h * 3; }
      const ms = performance.now() - t0;
      if (!p) { postMessage({ type: 'error', n: m.n, err: M._wd_error(d), gen: m.gen }); return; }
      const pix = heap().slice(p, p + n).buffer;               // a plain (transferable) copy, also from shared memory
      postMessage({ type: 'frame', n: m.n, pix, ms, gen: m.gen }, [pix]);
    }
  };
}
