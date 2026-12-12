#!/usr/bin/env python3
"""Cold start (spec §72 follow-up): models reset at every frame (as at a keyframe), learned band by band within the
frame (16-row bands; each band scored with the counts of the bands above it). Activity per 16x16 tile, relative state.
  flat8, flat64: plain buckets; hier8.8: 8 buckets x 8 positions, fine model with its coarse bucket as prior (m = 16).
Usage: bcold.py CLIP.y4m"""
import numpy as np, sys, json
exec(open(__file__.replace('lowpair_cold.py', 'lowpair_sections.py')).read().split('EDGES =')[0])
path = sys.argv[1]; w, h, F = load(path, 10)
if w * h > 4000000: F = F[:3]
n = F.shape[0]; lsb = (F & 3).astype(np.int64); msb = (F >> 2).astype(np.int32)
off = np.clip(med(F) - msb * 4 + 2, 0, 7).astype(np.int64); r8 = np.abs(msb - med(msb))
B = 16; hb, wb = (h + B - 1) // B, (w + B - 1) // B; NB = hb * wb
bid = ((np.arange(h)[:, None] // B) * wb + np.arange(w)[None, :] // B).astype(np.int64); cnt = np.bincount(bid.ravel(), minlength=NB)
A = 5.0; bits = dict(flat8=0.0, flat64=0.0, hier8_8=0.0, hier8_8_m4=0.0, hier8_8_m64=0.0); S = 0
def P(c): return (c + 0.5) / (c + 0.5).sum(-1, keepdims=True)
for f in range(n):
    for ch in range(3):
        act = np.bincount(bid.ravel(), r8[f, ch].ravel(), minlength=NB) / cnt
        x = np.minimum(np.log2(1 + act), A - 1e-9)[bid]; b8 = np.minimum((x * 8 / A).astype(np.int64), 7); b64 = np.minimum((x * 64 / A).astype(np.int64), 63)
        O, L = off[f, ch], lsb[f, ch]; S += L.size
        C8 = np.zeros((8, 8, 4)); C64 = np.zeros((64, 8, 4))
        for y0 in range(0, h, B):
            sl = slice(y0, y0 + B); bb8, bb64, oo, ll = b8[sl], b64[sl], O[sl], L[sl]
            bits['flat8'] -= np.log2(P(C8)[bb8, oo, ll]).sum()
            bits['flat64'] -= np.log2(P(C64)[bb64, oo, ll]).sum()
            pc = P(C8).repeat(8, 0)
            for m, k in ((16, 'hier8_8'), (4, 'hier8_8_m4'), (64, 'hier8_8_m64')):
                fine = C64 + m * pc; bits[k] -= np.log2((fine / fine.sum(-1, keepdims=True))[bb64, oo, ll]).sum()
            np.add.at(C8, (bb8, oo, ll), 1); np.add.at(C64, (bb64, oo, ll), 1)
print(json.dumps(dict(clip=path.rsplit('/', 1)[-1].split('.')[0], frames=n) | {k: round(v / S, 4) for k, v in bits.items()}), flush=True)
