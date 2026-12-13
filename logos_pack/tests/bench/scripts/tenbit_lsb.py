#!/usr/bin/env python3
"""10-bit sources: what do the low 2 bits per sample cost when coded as a 4-symbol state by context (spec §69)?
Usage: tenbit_lsb.py NAME   (reads dl/NAME.y4m, a yuv444p10 y4m; writes one JSON line; needs numpy, ffmpeg, LGF path)
Fetch (first N frames by byte range; W H as in make_v1set.sh):
  B=https://media.xiph.org/video/aomctc/ecf_test_set/ctc_v1
  curl -sf -r 0-$((400 + N * (6 + 6*W*H))) $B/ecf-1/NocturneStairs_SDR_640x360_yuv444p10.y4m -o dl/nocturne.y4m
  clips: nocturne, sparkselevator, neon, smithy (ecf-1), carmixed (ecf-6), cosmos, meridianshore (ecf-3), crowdrun
  (ecf-1); 10 frames each, 4K 6 (analysed: first 3).
Results: results/tenbit_lsb.txt"""
import os
import numpy as np, sys, os, json, subprocess
LGF = os.environ.get('LGF', 'build/lgf')
def load(p):
    b = open(p, 'rb').read(); e = b.index(b'\n'); hdr = b[:e].split()
    w = int([t for t in hdr if t.startswith(b'W')][0][1:]); h = int([t for t in hdr if t.startswith(b'H')][0][1:])
    fs = w * h * 3 * 2; o = e + 1; fr = []
    while True:
        e2 = b.find(b'\n', o)
        if e2 < 0 or b[o:o+5] != b'FRAME' or e2 + 1 + fs > len(b): break
        fr.append(np.frombuffer(b, '<u2', w * h * 3, e2 + 1).reshape(3, h, w)); o = e2 + 1 + fs
    return w, h, np.stack(fr)  # n,3,h,w  (Y,U,V)
def H(x, K):  # entropy (bits/sample) of symbols x in [0,K)
    c = np.bincount(x.ravel(), minlength=K).astype(float); p = c[c > 0] / c.sum(); return float(-(p * np.log2(p)).sum())
def Hc(x, ctx, K, C):  # conditional entropy H(x|ctx)
    j = np.bincount((ctx.astype(np.int64) * K + x).ravel(), minlength=C * K).reshape(C, K).astype(float)
    n = j.sum(); r = j.sum(1, keepdims=True); m = j > 0
    return float(-(j[m] * np.log2((j / np.where(r > 0, r, 1))[m])).sum() / n)
def med(P):  # LOCO-I MED prediction per plane (int32), first row/col use available neighbour
    P = P.astype(np.int32); a = np.zeros_like(P); b = np.zeros_like(P); c = np.zeros_like(P)
    a[..., :, 1:] = P[..., :, :-1]; b[..., 1:, :] = P[..., :-1, :]; c[..., 1:, 1:] = P[..., :-1, :-1]
    a[..., :, 0] = b[..., :, 0]; b[..., 0, :] = a[..., 0, :]; c[..., 0, :] = a[..., 0, :]; c[..., :, 0] = b[..., :, 0]
    mx, mn = np.maximum(a, b), np.minimum(a, b)
    return np.where(c >= mx, mn, np.where(c <= mn, mx, a + b - c))
name = sys.argv[1]; w, h, F = load(f'dl/{name}.y4m')
if w * h > 4000000: F = F[:3]  # 4K: 3 frames (memory)
n = len(F)
lsb = (F & 3).astype(np.int64); msb = (F >> 2).astype(np.int64)
r = dict(clip=name, w=w, h=h, n=n, max=int(F.max()), min=int(F.min()))
r['lsb_zero'] = float((lsb == 0).mean())
r['bitrep'] = float((lsb == (F >> 8)).mean())  # 8-bit upscaled by bit replication: low 2 bits = top 2 bits
r['H_raw'] = H(lsb, 4)
L = np.zeros_like(lsb); L[..., :, 1:] = lsb[..., :, :-1]
A = np.zeros_like(lsb); A[..., 1:, :] = lsb[..., :-1, :]
r['H_left'] = Hc(lsb, L, 4, 4); r['H_left_above'] = Hc(lsb, L * 4 + A, 4, 16)
# previous frame co-located (frames 1..n-1), with "top 8 bits unchanged" flag
pl, pm = lsb[:-1], msb[:-1]; cl, cm = lsb[1:], msb[1:]
r['H_prev'] = Hc(cl, pl * 2 + (pm == cm), 4, 8)
# relative state: 10-bit MED prediction from neighbours, offset inside the known top-8-bit cell
p10 = med(F); off = np.clip(p10 - msb * 4 + 2, 0, 7)       # 8 bins: prediction below / inside / above the cell
r['H_rel'] = Hc(lsb, off, 4, 8)
r['H_rel_la'] = Hc(lsb, off * 16 + L * 4 + A, 4, 128)
# relative + previous frame (frames 1..)
r['H_rel_prev'] = Hc(cl, (off[1:] * 4 + pl) * 2 + (pm == cm), 4, 64)
# pairs: the three channels' low bits as one 64-symbol, given relative contexts of Y (per sample of the triple / 3)
tri = lsb[:, 0] * 16 + lsb[:, 1] * 4 + lsb[:, 2]
r['H_tri_joint'] = H(tri, 64) / 3
r['H_chan_given_Y'] = (Hc(lsb[:, 1], lsb[:, 0], 4, 4) + Hc(lsb[:, 2], lsb[:, 0] * 4 + lsb[:, 1], 4, 16)) / 2
# full 10-bit residual vs split (static MED entropy, intra, per plane averaged)
res10 = (F.astype(np.int32) - p10) & 1023; res8 = (msb.astype(np.int32) - med(msb)) & 255
r['H_res10'] = H(res10, 1024); r['H_res8'] = H(res8, 256)
best = min(r[k] for k in ('H_left', 'H_left_above', 'H_rel', 'H_rel_la', 'H_rel_prev'))
r['H_lsb_best'] = best; r['split_minus_full'] = r['H_res8'] + best - r['H_res10']
# anchors: LOGOS on top 8 bits (U,Y,V packing, as the V1 set) and FFV1 on true 10-bit
m8 = np.stack([msb[:, 1], msb[:, 0], msb[:, 2]], -1).astype(np.uint8)
open('t.rgb', 'wb').write(m8.tobytes())
subprocess.run([LGF, 'encode', 't.rgb', 't.lgf', '--size', f'{w}x{h}', '--fps', '30', '--key', '0'], capture_output=True, check=True)
r['lgf8_bytes'] = os.path.getsize('t.lgf')
raw10 = F.transpose(0, 1, 2, 3).astype('<u2').tobytes()
def ffv1(pix, data):
    subprocess.run(['ffmpeg', '-v', 'error', '-y', '-f', 'rawvideo', '-pix_fmt', pix, '-s', f'{w}x{h}', '-i', '-', '-c:v', 'ffv1',
                    '-level', '3', '-threads', '4', 'f.mkv'], input=data, check=True); return os.path.getsize('f.mkv')
r['ffv1_10_bytes'] = ffv1('yuv444p10le', raw10)
r['ffv1_8_bytes'] = ffv1('yuv444p', msb.astype(np.uint8).tobytes())
S = n * w * h * 3
r['lgf10_proj_bytes'] = int(r['lgf8_bytes'] + S * best / 8)     # LOGOS on top 8 + context-coded low 2 bits
r['lgf10_raw_bytes'] = int(r['lgf8_bytes'] + S * 2 / 8)         # LOGOS on top 8 + raw low 2 bits
print(json.dumps(r), flush=True)
