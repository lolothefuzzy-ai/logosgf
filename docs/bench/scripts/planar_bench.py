#!/usr/bin/env python3
"""P5 native layouts, end to end: `lgf encode` (auto layout = planar 4:2:0) on the 10 stream test files, 30 frames,
verified, against FFV1 on the same native 4:2:0 frames and against the RGB path (from results/native_layout.json).
Usage: planar_bench.py LGF NATIVE_LAYOUT_JSON OUT.jsonl CLIP.mp4 [...]"""
import json, os, subprocess, sys, tempfile
lgf, ref, out = sys.argv[1:4]
R = {r['clip']: r for r in json.load(open(ref))}
T = tempfile.mkdtemp()
with open(out, 'w') as fo:
    for src in sys.argv[4:]:
        name = os.path.basename(src).rsplit('.', 1)[0]; o = os.path.join(T, name + '.lgf')
        e = json.loads(subprocess.run([lgf, 'encode', src, o, '--frames', '30', '--json'], capture_output=True, text=True, check=True).stdout)
        v = json.loads(subprocess.run([lgf, 'verify', o, src, '--json'], capture_output=True, text=True).stdout)
        r = R[name]
        d = dict(clip=name, pix_fmt=e['pix_fmt'], layout=e['layout'], frames=e['frames'], lgf_bytes=e['lgf_bytes'], raw_bytes=e['raw_bytes'],
                 verified=v['ok'], rgb_path_bytes=r['rgb'], planar_est_bytes=r['planar_est'], ffv1_420=r['ffv1_420'],
                 vs_rgb_path=round(e['lgf_bytes'] / r['rgb'], 4), vs_ffv1_420=round(e['lgf_bytes'] / r['ffv1_420'], 4), vs_estimate=round(e['lgf_bytes'] / r['planar_est'], 4))
        print(json.dumps(d), file=fo, flush=True); print(name, d['pix_fmt'], d['verified'], d['vs_rgb_path'], d['vs_ffv1_420'], d['vs_estimate'], flush=True)
        os.remove(o)
