#!/usr/bin/env python3
"""P5d built (spec §77): the .lgf v4 low pair (static tables, kernel tiles, bands) against P5c (.lgf v3, adaptive
tables), same base layer. For each AOM CTC 10-bit clip, as delivered (4:4:4) and as 4:2:0, 10 frames (4K: 3):
  each build: lgf encode (default options), lgf verify with 1 and 4 threads (decode fps, exact match)
  top8: lgf encode --depth8 (the base layer alone): low-pair bits = (lgf - top8 - 5 B per frame - 4 B) / samples
Usage: p5d_bench.py LGF_P5C LGF_P5D CLIP_DIR OUT.jsonl [clips...]"""
import json, os, subprocess, sys, tempfile
old, new, dl, out = sys.argv[1:5]
clips = sys.argv[5:] or ['carmixed', 'nocturne', 'neon', 'cosmos', 'sparkselevator', 'smithy', 'meridianshore', 'crowdrun']
tmp = tempfile.mkdtemp()
def run(*a): return subprocess.run(a, capture_output=True, text=True)
def js(*a):
    r = run(*a)
    if r.returncode: raise SystemExit(' '.join(a) + ': ' + r.stderr)
    return json.loads(r.stdout)
with open(out, 'a') as fo:
    for c in clips:
        y4m = os.path.join(dl, c + '.y4m'); nf = 3 if c in ('meridianshore', 'crowdrun') else 10
        for fmt in ('yuv444p10le', 'yuv420p10le'):
            if fmt == 'yuv444p10le': src = y4m
            else:
                src = os.path.join(tmp, c + '_420.nut')
                run('ffmpeg', '-v', 'error', '-y', '-i', y4m, '-frames:v', str(nf), '-pix_fmt', fmt, '-c:v', 'rawvideo', src)
            t8 = js(new, 'encode', src, os.path.join(tmp, 't.lgf'), '--frames', str(nf), '--depth8', '--json')
            d = dict(clip=c, pix_fmt=fmt, frames=nf)
            for tag, b in (('p5c', old), ('p5d', new)):
                f = os.path.join(tmp, tag + '.lgf')
                e = js(b, 'encode', src, f, '--frames', str(nf), '--json')
                v1 = js(b, 'verify', f, src, '--threads', '1', '--json'); v4 = js(b, 'verify', f, src, '--threads', '4', '--json')
                samples = e['raw_bytes'] // 2
                d[tag] = dict(bytes=e['lgf_bytes'], low_bits_per_pair=round(8 * (e['lgf_bytes'] - t8['lgf_bytes'] - 5 * nf - 4) / samples, 4),
                              verified=v1['ok'] and v4['ok'], encode_s=e['encode_s'], decode_fps_1t=v1['decode_fps'], decode_fps_4t=v4['decode_fps'])
                os.remove(f)
            d['top8'] = dict(bytes=t8['lgf_bytes'], encode_s=t8['encode_s'])
            d['p5d_vs_p5c_file'] = round(d['p5d']['bytes'] / d['p5c']['bytes'] - 1, 5)
            d['p5d_vs_p5c_low'] = round(d['p5d']['low_bits_per_pair'] / d['p5c']['low_bits_per_pair'] - 1, 5) if d['p5c']['low_bits_per_pair'] else None
            print(json.dumps(d), file=fo, flush=True)
            print(c, fmt, d['p5c']['verified'], d['p5d']['verified'], 'file %+.3f%%' % (100 * d['p5d_vs_p5c_file']),
                  'low %.4f -> %.4f' % (d['p5c']['low_bits_per_pair'], d['p5d']['low_bits_per_pair']),
                  'fps 1t %.1f -> %.1f, 4t %.1f -> %.1f' % (d['p5c']['decode_fps_1t'], d['p5d']['decode_fps_1t'], d['p5c']['decode_fps_4t'], d['p5d']['decode_fps_4t']), flush=True)
            os.remove(os.path.join(tmp, 't.lgf'))
            if fmt != 'yuv444p10le': os.remove(src)
