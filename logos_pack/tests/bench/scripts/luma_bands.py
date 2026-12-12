#!/usr/bin/env python3
"""Luma packing for the planar layout (spec §71): the same codec on yuv420p sources coded as RGB, luma as
(128, Y, 128), luma as three horizontal / vertical bands across the channels, chroma as (U, V, 128) and as constants.
Usage: luma_bands.py [CLIP ...]  (reads ../stream/CLIP.mp4; LGF env = path of an lgf binary built before the planar
layout, which takes raw RGB frames). One JSON line per clip: [bytes, encode s, decode s] per form."""
import numpy as np, subprocess, os, json, time, sys
LGF = os.environ.get('LGF', 'build/lgf'); N = 30
clips = sys.argv[1:] or ['bbb', 'clip', 'csgo', 'ducks', 'hgame', 'hui', 'mc3', 'pan', 'sc', 'scroll']
def run(raw, w, h, tag):
    i, o = f'b_{tag}.rgb', f'b_{tag}.lgf'; open(i, 'wb').write(raw)
    t = time.time(); subprocess.run([LGF, 'encode', i, o, '--size', f'{w}x{h}', '--fps', '30', '--key', '0'], capture_output=True, check=True); te = time.time() - t
    v = json.loads(subprocess.run([LGF, 'verify', o, i, '--json'], capture_output=True, text=True).stdout)
    assert v['ok'], (tag, v)
    os.remove(i); return os.path.getsize(o), te, v['decode_s']
for c in clips:
    src = f'../stream/{c}.mp4'
    w, h = map(int, subprocess.run(['ffprobe', '-v', 'error', '-select_streams', 'v:0', '-show_entries', 'stream=width,height', '-of', 'csv=p=0', src], capture_output=True, text=True).stdout.strip().split(','))
    g = lambda f: subprocess.run(['ffmpeg', '-v', 'error', '-i', src, '-frames:v', str(N), '-fps_mode', 'passthrough', '-f', 'rawvideo', '-pix_fmt', f, '-'], capture_output=True, check=True).stdout
    yuv = np.frombuffer(g('yuv420p'), np.uint8); fs = w * h * 3 // 2; n = len(yuv) // fs
    Y = np.stack([yuv[i*fs:i*fs+w*h].reshape(h, w) for i in range(n)])
    U = np.stack([yuv[i*fs+w*h:i*fs+w*h*5//4].reshape(h//2, w//2) for i in range(n)]); V = np.stack([yuv[i*fs+w*h*5//4:(i+1)*fs].reshape(h//2, w//2) for i in range(n)])
    c1, c2 = np.full_like(Y, 128), np.full_like(U, 128); h3, w3 = h // 3, w // 3
    r = dict(clip=c, w=w, h=h)
    r['rgb'] = run(g('rgb24'), w, h, 'rgb')
    r['y_const'] = run(np.stack([c1, Y, c1], -1).tobytes(), w, h, 'yc')
    r['y_hbands'] = run(np.stack([Y[:, :h3], Y[:, h3:2*h3], Y[:, 2*h3:3*h3]], -1).tobytes(), w, h3, 'yh')
    r['y_vbands'] = run(np.stack([Y[:, :, :w3], Y[:, :, w3:2*w3], Y[:, :, 2*w3:3*w3]], -1).tobytes(), w3, h, 'yv')
    r['c_uv'] = run(np.stack([U, V, c2], -1).tobytes(), w // 2, h // 2, 'cuv')
    r['c_const'] = run(np.stack([c2, c2, c2], -1).tobytes(), w // 2, h // 2, 'cc')
    print(json.dumps(r), flush=True)
