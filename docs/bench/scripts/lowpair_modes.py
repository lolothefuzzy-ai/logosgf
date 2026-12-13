#!/usr/bin/env python3
"""One mode or two (spec §72): mode (a) per 64x64 section (carried from the previous frame when warm) against mode (b),
  the flat key with the previous-frame pair; ab = better of the two per frame and channel, +1 bit.
Usage: lowpair_modes.py CLIP.y4m cold|warm"""
import numpy as np, sys, json
exec(open(__file__.replace('lowpair_modes.py', 'lowpair_sections.py')).read().split('EDGES =')[0])
# Is mode (a) still needed once mode (b) carries the previous-frame pair? Same harness as bfair.py, per frame and channel.
#   a     per 64x64 section: relative state x pair, table carried from the same section of the previous frame (warm)
#         or fresh every frame (cold)
#   b     64 activity bins x previous pair x relative state, coarse (8 bins x previous pair) until the entry holds 64
#   ab    best of a and b per frame and channel (+1 bit)
path, mode = sys.argv[1], sys.argv[2]; w, h, F = load(path, 10)
if w * h > 4000000: F = F[:3]
n = F.shape[0]; lsb = (F & 3).astype(np.int64); msb = (F >> 2).astype(np.int32)
off = np.clip(med(F) - msb * 4 + 2, 0, 7).astype(np.int64); r8 = np.abs(msb - med(msb))
def grid(B):
    hb, wb = (h + B - 1) // B, (w + B - 1) // B
    return ((np.arange(h)[:, None] // B) * wb + np.arange(w)[None, :] // B).astype(np.int64), hb * wb
bid, NB = grid(16); s64, NS = grid(64); cnt = np.bincount(bid.ravel(), minlength=NB)
A = 5.0
def P(c): return (c + 0.5) / (c + 0.5).sum(-1, keepdims=True)
def fresh(): return dict(t8=[np.zeros((32, 8, 4)) for _ in range(3)], t64=[np.zeros((256, 8, 4)) for _ in range(3)],
                         sec=[np.zeros((NS, 8, 4)) for _ in range(3)])
M = fresh(); tot = dict(a=0.0, b=0.0, ab=0.0); S = 0
for f in range(n):
    if mode == 'cold': M = fresh()
    for ch in range(3):
        act = np.bincount(bid.ravel(), r8[f, ch].ravel(), minlength=NB) / cnt
        x = np.minimum(np.log2(1 + act), A - 1e-9)[bid]
        k64 = np.minimum((x * 64 / A).astype(np.int64), 63); k8 = k64 >> 3
        pp = lsb[f - 1, ch] if f else np.zeros_like(lsb[f, ch])
        O, L = off[f, ch], lsb[f, ch]; S += L.size
        T8, T64, SE = M['t8'][ch], M['t64'][ch], M['sec'][ch]; ca = cb = 0.0
        for y0 in range(0, h, 16):
            sl = slice(y0, y0 + 16); oo, ll, q, ss = O[sl], L[sl], pp[sl], s64[sl]
            c8, c64 = k8[sl] * 4 + q, k64[sl] * 4 + q
            cb -= np.log2(np.where(T64.sum(-1)[c64, oo] >= 64, P(T64)[c64, oo, ll], P(T8)[c8, oo, ll])).sum()
            ca -= np.log2(P(SE)[ss, oo, ll]).sum()
            np.add.at(T8, (c8, oo, ll), 1); np.add.at(T64, (c64, oo, ll), 1); np.add.at(SE, (ss, oo, ll), 1)
        tot['a'] += ca; tot['b'] += cb; tot['ab'] += min(ca, cb) + 1
print(json.dumps(dict(clip=path.rsplit('/', 1)[-1].split('.')[0], mode=mode, frames=n) | {k: round(v / S, 4) for k, v in tot.items()}), flush=True)
