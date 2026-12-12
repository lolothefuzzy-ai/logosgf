// Decoder worker: logos_pack + the .lgf layouts compiled to WebAssembly. Uses lgfdec_mt (slice threads) when the page
// is cross-origin isolated (SharedArrayBuffer available), else lgfdec (one thread). Output is identical. Messages:
//   {type:'init', hdr:Uint8Array(64), rgba, threads} -> {type:'ready', threads, mt} | {type:'error', err}
//       rgba: false = the picture in the file's pixel format (rgb24 or Y/U/V planes) for WebGL; true = RGBA for a 2D
//       canvas (YUV converted in the decoder); threads: 0 = auto
//   {type:'frame', data:Uint8Array, n, key, gen} -> {type:'frame', n, pix:ArrayBuffer, ms, gen} | {type:'error', n, err, gen}
//   {type:'reset'} (before decoding from a keyframe after a seek)
// Emscripten starts its helper threads from this script's URL with the name 'em-pthread': such a worker only loads
// the runtime, which takes over its messages.
if (self.name === 'em-pthread') importScripts('/static/lgfdec_mt.js');
else main();
function main() {
  const MT = self.crossOriginIsolated === true && typeof SharedArrayBuffer !== 'undefined';
  importScripts(MT ? '/static/lgfdec_mt.js' : '/static/lgfdec.js');
  let M, d = 0, inPtr = 0, inCap = 0, outPtr = 0, rgba = false, nthr = 1, pb = 0, w = 0, h = 0;
  const ready = MT ? LgfDecoderMT().then(m => { M = m; }) : LgfDecoder().then(m => { M = m; });
  const heap = () => new Uint8Array(M.wasmMemory.buffer);   // fresh view: memory may have grown (shared or not)
  const u32 = (b, o) => (b[o] | b[o + 1] << 8 | b[o + 2] << 16 | b[o + 3] << 24) >>> 0;
  onmessage = async e => {
    await ready;
    const m = e.data;
    if (m.type === 'init') {
      if (d) M._wd_destroy(d);
      rgba = !!m.rgba; w = u32(m.hdr, 12); h = u32(m.hdr, 16);
      nthr = MT ? (m.threads || Math.min(8, navigator.hardwareConcurrency || 4)) : 1;
      const hp = M._wd_malloc(64); heap().set(m.hdr.subarray(0, 64), hp);
      d = M._wd_open(hp, nthr); M._wd_free(hp);
      if (outPtr) { M._wd_free(outPtr); outPtr = 0; }
      if (d) { pb = M._wd_picture_bytes(d); if (rgba) outPtr = M._wd_malloc(w * h * 4); }
      postMessage(d ? { type: 'ready', threads: nthr, mt: MT } : { type: 'error', err: -1 });
    } else if (m.type === 'reset') {
      M._wd_reset(d);
    } else if (m.type === 'frame') {
      if (m.data.length > inCap) { if (inPtr) M._wd_free(inPtr); inCap = m.data.length * 2; inPtr = M._wd_malloc(inCap); }
      heap().set(m.data, inPtr);
      const t0 = performance.now();
      let p = M._wd_decode(d, inPtr, m.data.length), n = pb;
      if (p && rgba) { M._wd_rgba(d, outPtr); p = outPtr; n = w * h * 4; }
      const ms = performance.now() - t0;
      if (!p) { postMessage({ type: 'error', n: m.n, err: M._wd_error(d), gen: m.gen }); return; }
      const pix = heap().slice(p, p + n).buffer;               // a plain (transferable) copy, also from shared memory
      postMessage({ type: 'frame', n: m.n, pix, ms, gen: m.gen }, [pix]);
    }
  };
}
