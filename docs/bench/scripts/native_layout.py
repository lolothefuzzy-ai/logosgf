#!/usr/bin/env python3
"""Native colour layouts: LOGOS on a yuv420p source coded as RGB (today), as U,Y,V 4:4:4 (chroma repeated), as exact
4:2:0 packed (pack2), and a plane-mode estimate (luma stream + chroma stream); FFV1 on rgb24 and yuv420p for reference.
Usage: native_layout.py LGF_BINARY OUT.json CLIP.mp4 [...]   (30 frames each; needs numpy and ffmpeg)
Results: results/native_layout.txt"""
import json, os, subprocess, sys, tempfile
import numpy as np
LGF, OUT, CLIPS, N = sys.argv[1], sys.argv[2], sys.argv[3:], 30
T = tempfile.mkdtemp()

def ff(src, fmt):
    return subprocess.run(['ffmpeg', '-v', 'error', '-i', src, '-frames:v', str(N), '-fps_mode', 'passthrough', '-f', 'rawvideo',
                           '-pix_fmt', fmt, '-'], capture_output=True, check=True).stdout

def lgf(raw, w, h):
    i, o = os.path.join(T, 'in.rgb'), os.path.join(T, 'out.lgf')
    open(i, 'wb').write(raw)
    subprocess.run([LGF, 'encode', i, o, '--size', f'{w}x{h}', '--fps', '30', '--key', '0'], capture_output=True, check=True)
    return os.path.getsize(o)

def ffv1(src, fmt):
    o = os.path.join(T, 'f.mkv')
    subprocess.run(['ffmpeg', '-v', 'error', '-y', '-i', src, '-frames:v', str(N), '-fps_mode', 'passthrough', '-vf', f'format={fmt}',
                    '-c:v', 'ffv1', '-level', '3', '-threads', '4', o], check=True)
    return os.path.getsize(o)

out = []
for src in CLIPS:
    w, h = map(int, subprocess.run(['ffprobe', '-v', 'error', '-select_streams', 'v:0', '-show_entries', 'stream=width,height',
                                    '-of', 'csv=p=0', src], capture_output=True, text=True).stdout.strip().split(','))
    yuv = np.frombuffer(ff(src, 'yuv420p'), np.uint8); fs = w * h * 3 // 2; n = len(yuv) // fs
    Y = np.stack([yuv[i*fs:i*fs+w*h].reshape(h, w) for i in range(n)])
    U = np.stack([yuv[i*fs+w*h:i*fs+w*h*5//4].reshape(h//2, w//2) for i in range(n)])
    V = np.stack([yuv[i*fs+w*h*5//4:(i+1)*fs].reshape(h//2, w//2) for i in range(n)])
    up = lambda P: P.repeat(2, 1).repeat(2, 2)
    top = np.stack([Y[:, 0::2, 0::2], Y[:, 0::2, 1::2], U], -1); bot = np.stack([Y[:, 1::2, 0::2], Y[:, 1::2, 1::2], V], -1)
    c1, c2 = np.full_like(Y, 128), np.full_like(U, 128)
    rgb = ff(src, 'rgb24')
    back = subprocess.run(['ffmpeg', '-v', 'error', '-f', 'rawvideo', '-pix_fmt', 'rgb24', '-s', f'{w}x{h}', '-i', '-', '-f', 'rawvideo',
                           '-pix_fmt', 'yuv420p', '-'], input=rgb, capture_output=True, check=True).stdout
    r = dict(clip=os.path.basename(src).rsplit('.', 1)[0], w=w, h=h, n=n, raw420=len(yuv),
             rgb=lgf(rgb, w, h), uyv444=lgf(np.stack([up(U), Y, up(V)], -1).tobytes(), w, h),
             pack2=lgf(np.concatenate([top, bot], 1).tobytes(), w // 2, h),
             y_only=lgf(np.stack([c1, Y, c1], -1).tobytes(), w, h), c_only=lgf(np.stack([U, c2, V], -1).tobytes(), w // 2, h // 2),
             c_const=lgf(np.stack([c2, c2, c2], -1).tobytes(), w // 2, h // 2),
             ffv1_rgb=ffv1(src, 'rgb24'), ffv1_420=ffv1(src, 'yuv420p'),
             rgb_roundtrip_changed=round(float(np.count_nonzero(np.frombuffer(back, np.uint8) != yuv)) / len(yuv), 4))
    r['planar_est'] = r['y_only'] + r['c_only'] - r['c_const']
    out.append(r); print(json.dumps(r), flush=True)
json.dump(out, open(OUT, 'w'), indent=1)
