#!/usr/bin/env python3
"""Deterministic-entry versions of the bucket + position key (spec §72): no probability mixing. Cold start (reset every
frame), learned band by band (16 rows), activity per 16x16 tile, relative state, KT +1/2 entries. Tables are chosen by
enumeration; entries are integers derived deterministically:
  flat8, flat64   plain tables
  copy            a fine entry (bucket.position, relative state) is created as a copy of its coarse entry's counts
  copycap         the same, halved (integer, rounding up) until its total is <= 64 (rANS-style renormalisation)
  switchN         the coarse entry is used until the fine entry holds N samples (N = 16, 64), then the fine entry
Usage: bdet.py CLIP.y4m"""
import numpy as np, sys, json
exec(open(__file__.replace('lowpair_deterministic.py', 'lowpair_sections.py')).read().split('EDGES =')[0])
path = sys.argv[1]; w, h, F = load(path, 10)
if w * h > 4000000: F = F[:3]
n = F.shape[0]; lsb = (F & 3).astype(np.int64); msb = (F >> 2).astype(np.int32)
off = np.clip(med(F) - msb * 4 + 2, 0, 7).astype(np.int64); r8 = np.abs(msb - med(msb))
B = 16; hb, wb = (h + B - 1) // B, (w + B - 1) // B; NB = hb * wb
bid = ((np.arange(h)[:, None] // B) * wb + np.arange(w)[None, :] // B).astype(np.int64); cnt = np.bincount(bid.ravel(), minlength=NB)
A = 5.0; V = ['flat8', 'flat64', 'copy', 'copycap', 'switch16', 'switch64']; bits = {k: 0.0 for k in V}; S = 0
def P(c): return (c + 0.5) / (c + 0.5).sum(-1, keepdims=True)
def cap(c, lim=64):
    c = c.copy()
    while True:
        big = c.sum(-1) > lim
        if not big.any(): return c
        c[big] = np.ceil(c[big] / 2)
for f in range(n):
    for ch in range(3):
        act = np.bincount(bid.ravel(), r8[f, ch].ravel(), minlength=NB) / cnt
        x = np.minimum(np.log2(1 + act), A - 1e-9)[bid]; b8 = np.minimum((x * 8 / A).astype(np.int64), 7); b64 = np.minimum((x * 64 / A).astype(np.int64), 63)
        O, L = off[f, ch], lsb[f, ch]; S += L.size
        C8 = np.zeros((8, 8, 4)); C64 = np.zeros((64, 8, 4))
        Cc = np.zeros((64, 8, 4)); seen_c = np.zeros((64, 8), bool)          # copy
        Ck = np.zeros((64, 8, 4)); seen_k = np.zeros((64, 8), bool)          # copycap
        for y0 in range(0, h, B):
            sl = slice(y0, y0 + B); bb8, bb64, oo, ll = b8[sl], b64[sl], O[sl], L[sl]
            bits['flat8'] -= np.log2(P(C8)[bb8, oo, ll]).sum(); bits['flat64'] -= np.log2(P(C64)[bb64, oo, ll]).sum()
            new = np.zeros((64, 8), bool); new[bb64, oo] = True                  # entries used in this band
            for T, seen, cp in ((Cc, seen_c, False), (Ck, seen_k, True)):
                mk = new & ~seen; src = C8.repeat(8, 0)[mk]
                T[mk] = cap(src) if cp else src; seen |= mk
            bits['copy'] -= np.log2(P(Cc)[bb64, oo, ll]).sum(); bits['copycap'] -= np.log2(P(Ck)[bb64, oo, ll]).sum()
            for N in (16, 64):
                use_f = C64.sum(-1) >= N; tab = np.where(use_f[..., None], P(C64), P(C8).repeat(8, 0))
                bits[f'switch{N}'] -= np.log2(tab[bb64, oo, ll]).sum()
            np.add.at(C8, (bb8, oo, ll), 1); np.add.at(C64, (bb64, oo, ll), 1); np.add.at(Cc, (bb64, oo, ll), 1); np.add.at(Ck, (bb64, oo, ll), 1)
print(json.dumps(dict(clip=path.rsplit('/', 1)[-1].split('.')[0], frames=n) | {k: round(v / S, 4) for k, v in bits.items()}), flush=True)
