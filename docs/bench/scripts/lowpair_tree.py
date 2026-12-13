#!/usr/bin/env python3
"""Nested buckets (spec §72): the key is a binary prefix tree. Level d holds 2^d nodes (the key's top d bits); a sample
is coded with the deepest node on its path holding >= N samples (enumeration: a count compare per level; no weighting);
every node on the path is updated. Relative state (8) is always part of the table. Learned band by band (16 rows).
  cold: reset every frame (keyframe); warm: carried across frames.
  flat64       two-level reference: plain 64 activity bins
  sw8x8        8 buckets x 8 positions, coarse until the fine entry holds 64 (the current choice)
  treeN        activity tree, 8 levels (256 leaves), deepest node with >= N samples, N = 64 / 256 / 1024
  mortonN      tree over interleaved bits: a1 p1 a2 p2 a3 a4 a5 a6 (a = activity, 6 bits; p = previous-frame pair)
Usage: lowpair_tree.py CLIP.y4m cold|warm"""
import numpy as np, sys, json
exec(open(__file__.replace('lowpair_tree.py', 'lowpair_sections.py')).read().split('EDGES =')[0])
path, mode = sys.argv[1], sys.argv[2]; w, h, F = load(path, 10)
if w * h > 4000000: F = F[:3]
n = F.shape[0]; lsb = (F & 3).astype(np.int64); msb = (F >> 2).astype(np.int32)
off = np.clip(med(F) - msb * 4 + 2, 0, 7).astype(np.int64); r8 = np.abs(msb - med(msb))
B = 16; hb, wb = (h + B - 1) // B, (w + B - 1) // B; NB = hb * wb
bid = ((np.arange(h)[:, None] // B) * wb + np.arange(w)[None, :] // B).astype(np.int64); cnt = np.bincount(bid.ravel(), minlength=NB)
A = 5.0; D = 8; Ns = (64, 256, 1024)
def P(c): return (c + 0.5) / (c + 0.5).sum(-1, keepdims=True)
class Tree:
    def __init__(s, D): s.D = D; s.C = [np.zeros((1 << d, 8, 4)) for d in range(D + 1)]
    def score(s, key, O, L, N):   # key: D-bit ints
        best = np.zeros(key.shape, np.int64); tot = []
        for d in range(s.D + 1):
            t = s.C[d].sum(-1)[key >> (s.D - d), O]; best = np.where(t >= N, d, best) if d else best
        pr = np.zeros(key.shape)
        for d in range(s.D + 1):
            m = best == d
            if m.any(): pr[m] = P(s.C[d])[key[m] >> (s.D - d), O[m], L[m]]
        return -np.log2(pr).sum()
    def add(s, key, O, L):
        for d in range(s.D + 1): np.add.at(s.C[d], (key >> (s.D - d), O, L), 1)
names = ['flat64', 'sw8x8'] + [f'tree{N}' for N in Ns] + [f'morton{N}' for N in Ns]
bits = {k: 0.0 for k in names}; S = 0
def fresh(): return dict(flat=[np.zeros((64, 8, 4)) for _ in range(3)], c8=[np.zeros((8, 8, 4)) for _ in range(3)],
                         tr={N: [Tree(D) for _ in range(3)] for N in Ns}, mo={N: [Tree(8) for _ in range(3)] for N in Ns})
M = fresh()
for f in range(n):
    if mode == 'cold': M = fresh()
    for ch in range(3):
        act = np.bincount(bid.ravel(), r8[f, ch].ravel(), minlength=NB) / cnt
        x = np.minimum(np.log2(1 + act), A - 1e-9)[bid]
        k256 = np.minimum((x * 256 / A).astype(np.int64), 255); k64 = k256 >> 2; k8 = k256 >> 5
        pp = lsb[f - 1, ch] if f else np.zeros_like(lsb[f, ch])
        a = k64                                                     # 6 activity bits a1..a6, p = 2 bits p1 p2
        mk = (((a >> 5) & 1) << 7) | (((pp >> 1) & 1) << 6) | (((a >> 4) & 1) << 5) | ((pp & 1) << 4) | (a & 15)
        O, L = off[f, ch], lsb[f, ch]; S += L.size
        Fl, C8 = M['flat'][ch], M['c8'][ch]
        for y0 in range(0, h, B):
            sl = slice(y0, y0 + B); oo, ll = O[sl], L[sl]; b64, b8, kk, mm = k64[sl], k8[sl], k256[sl], mk[sl]
            bits['flat64'] -= np.log2(P(Fl)[b64, oo, ll]).sum()
            use_f = Fl.sum(-1)[b64, oo] >= 64
            bits['sw8x8'] -= np.log2(np.where(use_f, P(Fl)[b64, oo, ll], P(C8)[b8, oo, ll])).sum()
            for N in Ns:
                bits[f'tree{N}'] += M['tr'][N][ch].score(kk, oo, ll, N); M['tr'][N][ch].add(kk, oo, ll)
                bits[f'morton{N}'] += M['mo'][N][ch].score(mm, oo, ll, N); M['mo'][N][ch].add(mm, oo, ll)
            np.add.at(Fl, (b64, oo, ll), 1); np.add.at(C8, (b8, oo, ll), 1)
print(json.dumps(dict(clip=path.rsplit('/', 1)[-1].split('.')[0], mode=mode, frames=n) | {k: round(v / S, 4) for k, v in bits.items()}), flush=True)
