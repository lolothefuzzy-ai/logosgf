#!/usr/bin/env python3
"""Flat keys with the previous-frame pair (spec §72): the fair reference for the nested (Morton) tree of lowpair_tree.py.
  p8 = 8 activity bins x previous pair; p16sw / p64sw = 16 / 64 bins x previous pair, coarse (p8) until the entry holds 64;
  p64sw2 = 64 -> 16 -> 8. Relative state in every table; learned band by band (16 rows); cold = reset every frame, warm = carried.
Usage: lowpair_flat_prev.py CLIP.y4m cold|warm"""
import numpy as np, sys, json
exec(open(__file__.replace('lowpair_flat_prev.py', 'lowpair_sections.py')).read().split('EDGES =')[0])
# Fair check: flat keys that include the previous-frame pair, against the Morton tree (lowpair_tree.py).
path, mode = sys.argv[1], sys.argv[2]; w, h, F = load(path, 10)
if w * h > 4000000: F = F[:3]
n = F.shape[0]; lsb = (F & 3).astype(np.int64); msb = (F >> 2).astype(np.int32)
off = np.clip(med(F) - msb * 4 + 2, 0, 7).astype(np.int64); r8 = np.abs(msb - med(msb))
B = 16; hb, wb = (h + B - 1) // B, (w + B - 1) // B; NB = hb * wb
bid = ((np.arange(h)[:, None] // B) * wb + np.arange(w)[None, :] // B).astype(np.int64); cnt = np.bincount(bid.ravel(), minlength=NB)
A = 5.0
def P(c): return (c + 0.5) / (c + 0.5).sum(-1, keepdims=True)
names = ['p8', 'p16sw', 'p64sw', 'p64sw2']
bits = {k: 0.0 for k in names}; S = 0
def fresh(): return {k: [np.zeros((s * 4, 8, 4)) for _ in range(3)] for k, s in (('t8', 8), ('t16', 16), ('t64', 64), ('t1', 1))}
M = fresh()
for f in range(n):
    if mode == 'cold': M = fresh()
    for ch in range(3):
        act = np.bincount(bid.ravel(), r8[f, ch].ravel(), minlength=NB) / cnt
        x = np.minimum(np.log2(1 + act), A - 1e-9)[bid]
        k64 = np.minimum((x * 64 / A).astype(np.int64), 63); k16 = k64 >> 2; k8 = k64 >> 3
        pp = lsb[f - 1, ch] if f else np.zeros_like(lsb[f, ch])
        O, L = off[f, ch], lsb[f, ch]; S += L.size
        T8, T16, T64, T1 = (M[k][ch] for k in ('t8', 't16', 't64', 't1'))
        for y0 in range(0, h, B):
            sl = slice(y0, y0 + B); oo, ll, q = O[sl], L[sl], pp[sl]
            c8, c16, c64, c1 = k8[sl] * 4 + q, k16[sl] * 4 + q, k64[sl] * 4 + q, q
            p8 = P(T8)[c8, oo, ll]; bits['p8'] -= np.log2(p8).sum()
            p16 = np.where(T16.sum(-1)[c16, oo] >= 64, P(T16)[c16, oo, ll], p8); bits['p16sw'] -= np.log2(p16).sum()
            bits['p64sw'] -= np.log2(np.where(T64.sum(-1)[c64, oo] >= 64, P(T64)[c64, oo, ll], p8)).sum()
            # three-level deterministic switch: 64 -> 16 -> 8
            bits['p64sw2'] -= np.log2(np.where(T64.sum(-1)[c64, oo] >= 64, P(T64)[c64, oo, ll], p16)).sum()
            for T, c in ((T8, c8), (T16, c16), (T64, c64), (T1, c1)): np.add.at(T, (c, oo, ll), 1)
print(json.dumps(dict(clip=path.rsplit('/', 1)[-1].split('.')[0], mode=mode, frames=n) | {k: round(v / S, 4) for k, v in bits.items()}), flush=True)
