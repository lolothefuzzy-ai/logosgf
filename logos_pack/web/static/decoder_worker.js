// Decoder worker: logos_pack compiled to WebAssembly (lgfdec.wasm). Messages:
//   {type:'init', w, h} -> {type:'ready'}
//   {type:'frame', data:Uint8Array, n, key, gen} -> {type:'frame', n, rgba:ArrayBuffer, ms, gen} | {type:'error', n, err, gen}
//   {type:'reset'} (before decoding from a keyframe after a seek)
importScripts('/static/lgfdec.js');
let M, d = 0, w = 0, h = 0, inPtr = 0, inCap = 0, outPtr = 0;
const ready = LgfDecoder().then(m => { M = m; });
onmessage = async e => {
  await ready;
  const m = e.data;
  if (m.type === 'init') {
    if (d) M._wd_destroy(d);
    w = m.w; h = m.h; d = M._wd_create(w, h);
    if (outPtr) M._wd_free(outPtr);
    outPtr = M._wd_malloc(w * h * 4);
    postMessage({ type: d ? 'ready' : 'error', err: d ? 0 : -1 });
  } else if (m.type === 'reset') {
    M._wd_reset(d);
  } else if (m.type === 'frame') {
    if (m.data.length > inCap) { if (inPtr) M._wd_free(inPtr); inCap = m.data.length * 2; inPtr = M._wd_malloc(inCap); }
    M.HEAPU8.set(m.data, inPtr);
    const t0 = performance.now();
    const ok = M._wd_decode(d, inPtr, m.data.length, outPtr);
    const ms = performance.now() - t0;
    if (!ok) { postMessage({ type: 'error', n: m.n, err: M._wd_error(d), gen: m.gen }); return; }
    const rgba = M.HEAPU8.slice(outPtr, outPtr + w * h * 4).buffer;
    postMessage({ type: 'frame', n: m.n, rgba, ms, gen: m.gen }, [rgba]);
  }
};
