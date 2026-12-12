#!/usr/bin/env python3
"""Nested pair: the 4-symbol low pair as two binary entry points (spec §72). Key = 64 activity bins (16x16 tiles) x
relative state (8); learned band by band (16 rows); cold = reset every frame, warm = carried. KT +1/2 entries.
  pair4      one 4-symbol table per key (reference)
  bin        b1 by (key), then b0 by (key, b1)
  bin_lo     b1 by (key); b0 by (relative state, b1) only (coarse key for the noisier bit)
  bin_raw0   b1 by (key); b0 raw (1 bit)
  bin_gate   b1 by (key); b0 by (key, b1) or raw, chosen per frame and channel (1 flag): min of bin and bin_raw0 for b0
Usage: lowpair_binary.py CLIP.y4m cold|warm"""
import numpy as np, sys, json
exec(open(__file__.replace('lowpair_binary.py', 'lowpair_sections.py')).read().split('EDGES =')[0])
path, mode = sys.argv[1], sys.argv[2]; w, h, F = load(path, 10)
if w * h > 4000000: F = F[:3]
n = F.shape[0]; lsb = (F & 3).astype(np.int64); msb = (F >> 2).astype(np.int32)
off = np.clip(med(F) - msb * 4 + 2, 0, 7).astype(np.int64); r8 = np.abs(msb - med(msb))
B = 16; hb, wb = (h + B - 1) // B, (w + B - 1) // B; NB = hb * wb
bid = ((np.arange(h)[:, None] // B) * wb + np.arange(w)[None, :] // B).astype(np.int64); cnt = np.bincount(bid.ravel(), minlength=NB)
def P(c): return (c + 0.5) / (c + 0.5).sum(-1, keepdims=True)
V = ['pair4', 'bin', 'bin_lo', 'bin_raw0', 'bin_gate', 'b1_share']; bits = {k: 0.0 for k in V}; S = 0
def fresh(): return [dict(p4=np.zeros((64, 8, 4)), t1=np.zeros((64, 8, 2)), t0=np.zeros((64, 8, 2, 2)), t0lo=np.zeros((8, 2, 2))) for _ in range(3)]
M = fresh()
for f in range(n):
    if mode == 'cold': M = fresh()
    for ch in range(3):
        act = np.bincount(bid.ravel(), r8[f, ch].ravel(), minlength=NB) / cnt
        k = np.minimum((np.minimum(np.log2(1 + act), 5 - 1e-9) * 64 / 5).astype(np.int64), 63)[bid]
        O, L = off[f, ch], lsb[f, ch]; S += L.size; T = M[ch]; c1 = c0 = r0 = 0.0
        for y0 in range(0, h, B):
            sl = slice(y0, y0 + B); kk, oo, ll = k[sl], O[sl], L[sl]; h1, l0 = ll >> 1, ll & 1
            bits['pair4'] -= np.log2(P(T['p4'])[kk, oo, ll]).sum()
            a1 = -np.log2(P(T['t1'])[kk, oo, h1]).sum(); a0 = -np.log2(P(T['t0'])[kk, oo, h1, l0]).sum()
            bits['bin'] += a1 + a0; c1 += a1; c0 += a0; r0 += ll.size
            bits['bin_lo'] += a1 - np.log2(P(T['t0lo'])[oo, h1, l0]).sum()
            np.add.at(T['p4'], (kk, oo, ll), 1); np.add.at(T['t1'], (kk, oo, h1), 1); np.add.at(T['t0'], (kk, oo, h1, l0), 1); np.add.at(T['t0lo'], (oo, h1, l0), 1)
        bits['bin_raw0'] += c1 + r0; bits['bin_gate'] += c1 + min(c0, r0) + 1
        bits['b1_share'] += c1
print(json.dumps(dict(clip=path.rsplit('/', 1)[-1].split('.')[0], mode=mode, frames=n) | {k: round(v / S, 4) for k, v in bits.items()}), flush=True)
