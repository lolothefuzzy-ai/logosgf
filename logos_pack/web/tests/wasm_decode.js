// Decode every frame of an .lgf file with the WebAssembly decoder (web/static/lgfdec.js, the module the player runs)
// and write the pictures, in order, to one raw file: what the player draws (10-bit pictures rounded to 8 bits).
//   node wasm_decode.js path/to/lgfdec.js in.lgf out.raw
const fs = require('fs');
const [, , mod, inFile, outFile] = process.argv;
require(require('path').resolve(mod))().then(M => {
  const b = fs.readFileSync(inFile);
  const hp = M._wd_malloc(64); M.HEAPU8.set(b.subarray(0, 64), hp);
  const d = M._wd_open(hp, 1); M._wd_free(hp);
  if (!d) { console.log('open failed'); process.exit(1); }
  const pb = M._wd_picture_bytes(d), inp = M._wd_malloc(b.length); M.HEAPU8.set(b, inp);
  const out = fs.openSync(outFile, 'w');
  let o = 64, n = 0;
  while (o + 4 <= b.length && b.toString('latin1', o, o + 4) !== 'LGFI') {
    const len = b.readUInt32LE(o) & 0x7fffffff; o += 4;
    const p = M._wd_decode(d, inp + o, len);
    if (!p) { console.log('frame ' + n + ' failed'); process.exit(1); }
    fs.writeSync(out, M.HEAPU8.subarray(p, p + pb)); o += len; n++;
  }
  fs.closeSync(out); M._wd_destroy(d);
  console.log(n + ' frames');
});
