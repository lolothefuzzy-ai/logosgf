// .lgf container reader for the browser (format: include/lgf.h). Reads through ranged requests (HTTP Range or
// File.slice), so playback starts after the first window arrives and seeking fetches only what it needs.
export class ByteSource {
  static url(u) { return new ByteSource(async (a, b) => {
      const r = await fetch(u, { headers: { Range: `bytes=${a}-${b - 1}` } });
      if (r.status !== 206 && r.status !== 200) throw new Error(`HTTP ${r.status}`);
      const buf = new Uint8Array(await r.arrayBuffer());
      return r.status === 200 ? buf.subarray(a, b) : buf;             // server ignored Range
    }, async () => { const r = await fetch(u, { method: 'HEAD' }); return +r.headers.get('Content-Length'); }); }
  static file(f) { return new ByteSource(async (a, b) => new Uint8Array(await f.slice(a, b).arrayBuffer()), async () => f.size); }
  constructor(read, size) { this.read = read; this.sizeFn = size; }
  async size() { if (this._size === undefined) this._size = await this.sizeFn(); return this._size; }
}
const u32 = (d, o) => (d[o] | d[o + 1] << 8 | d[o + 2] << 16 | d[o + 3] << 24) >>> 0;
const u64 = (d, o) => u32(d, o) + u32(d, o + 4) * 4294967296;
let CRC;
export function crc32(d) {
  if (!CRC) { CRC = new Uint32Array(256); for (let i = 0; i < 256; i++) { let c = i; for (let k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320 ^ (c >>> 1) : c >>> 1; CRC[i] = c >>> 0; } }
  let c = 0xFFFFFFFF; for (let i = 0; i < d.length; i++) c = CRC[(c ^ d[i]) & 255] ^ (c >>> 8); return (c ^ 0xFFFFFFFF) >>> 0;
}
export async function openLgf(src) {
  const h = await src.read(0, 64);
  const magic = String.fromCharCode(...h.subarray(0, 7));
  const ver = h[8] | h[9] << 8;
  if (magic !== 'LOGOSGF' || h[7] || ver < 1 || ver > 4 || u32(h, 60) !== crc32(h.subarray(0, 60))) throw new Error('not an .lgf file');
  const hdr = { version: ver, raw: h.slice(0, 64), width: u32(h, 12), height: u32(h, 16), fpsNum: u32(h, 20), fpsDen: u32(h, 24),
    frames: u32(h, 28), indexOffset: u64(h, 32), flags: u32(h, 40), maxFrame: u32(h, 44),
    // version 2: layout and colour (include/lgf.h); version 1 files are RGB with unknown colour
    layout: ver >= 2 ? h[48] : 0, csx: ver >= 2 ? h[49] : 0, csy: ver >= 2 ? h[50] : 0, matrix: ver >= 2 ? h[51] : 2,
    primaries: ver >= 2 ? h[52] : 2, transfer: ver >= 2 ? h[53] : 2, range: ver >= 2 ? h[54] : 2, chromaLoc: ver >= 2 ? h[55] : 0,
    depth: ver >= 2 ? h[56] : 8 };
  if (hdr.layout > 3) throw new Error('unknown layout in the .lgf header (newer file version?)');
  hdr.fps = hdr.fpsNum / hdr.fpsDen;
  hdr.layoutName = ['RGB', 'YUV 4:4:4', 'planar YUV', 'gray'][hdr.layout];
  hdr.pixFmt = hdr.layout === 0 ? 'rgb24' : hdr.layout === 1 ? 'yuv444p' : hdr.layout === 3 ? 'gray'
    : ({ '1,1': 'yuv420p', '1,0': 'yuv422p', '0,1': 'yuv440p', '2,0': 'yuv411p' })[hdr.csx + ',' + hdr.csy] || 'yuv';
  if (hdr.depth > 8) hdr.pixFmt += '10le';   // version 3: 10 bits (the player shows them rounded to 8)
  hdr.lossless = !(hdr.flags & 6);
  const size = await src.size();
  let keys = [];
  if (size >= 64 + 16) { // index via the trailer: one small ranged read, then the entries
    try {
      const t = await src.read(size - 16, size);
      if (String.fromCharCode(...t.subarray(12, 16)) === 'LGFX') {
        const at = u64(t, 0), n = u32(t, 8);
        if (n && at + 12 + n * 12 + 16 === size) {
          const b = await src.read(at, at + 12 + n * 12);
          if (String.fromCharCode(...b.subarray(0, 4)) === 'LGFI' && u32(b, 4) === n && u32(b, 8 + n * 12) === crc32(b.subarray(8, 8 + n * 12)))
            for (let i = 0; i < n; i++) keys.push({ frame: u32(b, 8 + 12 * i), offset: u64(b, 12 + 12 * i) });
          if (!hdr.indexOffset) hdr.indexOffset = at;
          if (!hdr.frames && keys.length) hdr.framesKnown = false;
        }
      }
    } catch (e) { keys = []; }
  }
  return { hdr, keys, size, end: hdr.indexOffset || size };
}
// sequential frame reader from a byte offset, fetching windows of `win` bytes ahead
export class FrameReader {
  constructor(src, file, offset, frameNo, win = 4 << 20) { Object.assign(this, { src, file, pos: offset, n: frameNo, win, buf: new Uint8Array(0), bufAt: offset, fetched: offset }); }
  async need(k) { // ensure bytes [pos, pos + k) are buffered
    while (this.bufAt + this.buf.length < this.pos + k) {
      if (this.fetched >= this.file.end) return false;
      const a = this.fetched, b = Math.min(this.file.end, Math.max(a + this.win, this.pos + k));
      const d = await this.src.read(a, b); this.fetched = b;
      const keep = this.buf.subarray(this.pos - this.bufAt), nb = new Uint8Array(keep.length + d.length);
      nb.set(keep); nb.set(d, keep.length); this.buf = nb; this.bufAt = this.pos;
    }
    return true;
  }
  async next() { // {data, key, n} | null at the end; throws on a damaged record
    if (this.pos >= this.file.end) return null;
    if (!(await this.need(4))) return null;
    const o = this.pos - this.bufAt, v = u32(this.buf, o), len = v & 0x7FFFFFFF;
    if (String.fromCharCode(...this.buf.subarray(o, o + 4)) === 'LGFI') return null;
    if (!len || len > 64 * this.file.hdr.width * this.file.hdr.height + (1 << 20)) throw new Error('damaged frame record');
    if (!(await this.need(4 + len))) throw new Error('file cut short');
    const o2 = this.pos - this.bufAt;                                   // need() may have moved the buffer
    const data = this.buf.slice(o2 + 4, o2 + 4 + len);
    this.pos += 4 + len;
    return { data, key: v >>> 31 === 1, n: this.n++ };
  }
  get buffered() { return this.fetched; }
}
