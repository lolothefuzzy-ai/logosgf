#!/usr/bin/env python3
"""P5c built (spec §73): 10-bit sources stored losslessly. For each AOM CTC 10-bit clip, as delivered (4:4:4) and as
4:2:0 (ffmpeg chroma downsampling, the usual delivery format), 10 frames (4K: 3):
  lgf        lgf encode (10-bit, default options), verified against the source; decode speed from lgf verify (4 threads)
  top8       lgf encode --depth8 (the base layer alone): low-pair bits = (lgf - top8 - 5 B per frame - 4 B) / samples
  ffv1       FFV1 level 3 (-threads 4), same samples
  x264       libx264 -qp 0 -preset medium (lossless), same samples
Usage: p5c_bench.py LGF_BINARY CLIP_DIR OUT.jsonl [clips...]"""
import json, os, subprocess, sys, tempfile
lgf, dl, out = sys.argv[1], sys.argv[2], sys.argv[3]
clips = sys.argv[4:] or ['carmixed', 'nocturne', 'neon', 'cosmos', 'sparkselevator', 'smithy', 'meridianshore', 'crowdrun']
tmp = tempfile.mkdtemp()
def run(*a): return subprocess.run(a, capture_output=True, text=True)
def size_of(enc, src, nf, pix):
    o = os.path.join(tmp, 'c.mkv')
    r = run('ffmpeg', '-v', 'error', '-y', '-i', src, '-frames:v', str(nf), '-pix_fmt', pix, *enc, o)
    if r.returncode: return None
    s = os.path.getsize(o); os.remove(o); return s
with open(out, 'a') as fo:
    for c in clips:
        y4m = os.path.join(dl, c + '.y4m'); nf = 3 if c in ('meridianshore', 'crowdrun') else 10
        for fmt in ('yuv444p10le', 'yuv420p10le'):
            if fmt == 'yuv444p10le': src = y4m
            else:
                src = os.path.join(tmp, c + '_420.nut')
                run('ffmpeg', '-v', 'error', '-y', '-i', y4m, '-frames:v', str(nf), '-pix_fmt', fmt, '-c:v', 'rawvideo', src)
            a = json.loads(run(lgf, 'encode', src, os.path.join(tmp, 'a.lgf'), '--frames', str(nf), '--json').stdout)
            b = json.loads(run(lgf, 'encode', src, os.path.join(tmp, 'b.lgf'), '--frames', str(nf), '--depth8', '--json').stdout)
            v = json.loads(run(lgf, 'verify', os.path.join(tmp, 'a.lgf'), src, '--json').stdout)
            vb = json.loads(run(lgf, 'verify', os.path.join(tmp, 'b.lgf'), src, '--json').stdout)
            n = a['frames']; samples = a['raw_bytes'] // 2
            low = a['lgf_bytes'] - b['lgf_bytes'] - 5 * n - 4
            f1 = size_of(['-c:v', 'ffv1', '-level', '3', '-threads', '4'], src, n, fmt)
            x2 = size_of(['-c:v', 'libx264', '-qp', '0', '-preset', 'medium', '-threads', '4'], src, n, fmt)
            d = dict(clip=c, pix_fmt=fmt, frames=n, width=a['width'], height=a['height'], verified=v['ok'], lossless=a['lossless'],
                     lgf_bytes=a['lgf_bytes'], top8_bytes=b['lgf_bytes'], low_bits_per_pair=round(8 * low / samples, 4),
                     raw10_bytes=samples * 10 // 8, ffv1_bytes=f1, x264_bytes=x2,
                     vs_ffv1=round(a['lgf_bytes'] / f1, 4) if f1 else None, vs_x264=round(a['lgf_bytes'] / x2, 4) if x2 else None,
                     encode_s=a['encode_s'], encode_top8_s=b['encode_s'], decode_fps=v['decode_fps'], decode_top8_fps=vb['decode_fps'])
            print(json.dumps(d), file=fo, flush=True)
            print(c, fmt, d['verified'], d['low_bits_per_pair'], d['vs_ffv1'], d['vs_x264'], d['decode_fps'], flush=True)
            for f in ('a.lgf', 'b.lgf'): os.remove(os.path.join(tmp, f))
            if fmt != 'yuv444p10le': os.remove(src)
