#!/usr/bin/env python3
"""Coarse activity buckets + position within the bucket (spec §72 follow-up). Every model is learned from the previous
frames only (counts accumulated, decoder-reproducible) and scored on the current frame: bits per sample of the low pair,
frames 1..n-1, context always includes the relative state (8). Activity = log2(1 + mean |top-8 residual|) per section.
  flatK     K buckets (K = 4, 8, 32, 128)
  hierK.P   fine model per (bucket, position sub-bin P), prior = its coarse bucket (m = 16 pseudo-samples)
  interpK   p = (1-t) p_b + t p_b+1, t = position between neighbouring bucket centres (soft-binned training)
Usage: bpos.py CLIP.y4m [SECTION]"""
import numpy as np, sys, json
exec(open(__file__.replace('lowpair_bucket_pos.py', 'lowpair_sections.py')).read().split('EDGES =')[0])
path = sys.argv[1]; B = int(sys.argv[2]) if len(sys.argv) > 2 else 64
w, h, F = load(path, 10)
if w * h > 4000000: F = F[:3]
n = F.shape[0]; lsb = (F & 3).astype(np.int64); msb = (F >> 2).astype(np.int32)
off = np.clip(med(F) - msb * 4 + 2, 0, 7).astype(np.int64); r8 = np.abs(msb - med(msb))
hb, wb = (h + B - 1) // B, (w + B - 1) // B; NB = hb * wb
bid = ((np.arange(h)[:, None] // B) * wb + np.arange(w)[None, :] // B).astype(np.int64); cnt = np.bincount(bid.ravel(), minlength=NB)
A = 5.0
def coord(f, ch):  # continuous log-activity coordinate per sample, 0..A
    act = np.bincount(bid.ravel(), r8[f, ch].ravel(), minlength=NB) / cnt
    return np.minimum(np.log2(1 + act), A - 1e-9)[bid]
FL = [4, 8, 32, 128]; HI = [(4, 4), (4, 8), (8, 4), (8, 8)]; IN = [4, 8]
cnt_fl = {K: np.zeros((3, K, 8, 4)) for K in FL}
cnt_hi = {k: np.zeros((3, k[0] * k[1], 8, 4)) for k in HI}
cnt_in = {K: np.zeros((3, K, 8, 4)) for K in IN}
bits = {f'flat{K}': 0.0 for K in FL} | {f'hier{a}.{b}': 0.0 for a, b in HI} | {f'interp{K}': 0.0 for K in IN}
S = 0
def P(c): return (c + 0.5) / (c + 0.5).sum(-1, keepdims=True)
for f in range(n):
    for ch in range(3):
        x = coord(f, ch); O, L = off[f, ch], lsb[f, ch]; score = f > 0
        if score: S += L.size
        for K in FL:
            b = np.minimum((x * K / A).astype(np.int64), K - 1); C = cnt_fl[K][ch]
            if score: bits[f'flat{K}'] -= np.log2(P(C)[b, O, L]).sum()
            np.add.at(C, (b, O, L), 1)
        for (K, Q) in HI:
            u = x * K / A; b = np.minimum(u.astype(np.int64), K - 1); q = np.minimum(((u - b) * Q).astype(np.int64), Q - 1)
            C = cnt_hi[(K, Q)][ch]; Cc = C.reshape(K, Q, 8, 4).sum(1)                    # coarse = sum of its fine bins
            pc = P(Cc); fine = C + 16 * pc.repeat(Q, 0)                                    # fine counts with coarse prior
            if score: bits[f'hier{K}.{Q}'] -= np.log2((fine / fine.sum(-1, keepdims=True))[b * Q + q, O, L]).sum()
            np.add.at(C, (b * Q + q, O, L), 1)
        for K in IN:
            u = np.clip(x * K / A - 0.5, 0, K - 1); b0 = np.minimum(u.astype(np.int64), K - 1); b1 = np.minimum(b0 + 1, K - 1); t = u - b0
            C = cnt_in[K][ch]; pp = P(C)
            if score: bits[f'interp{K}'] -= np.log2((1 - t) * pp[b0, O, L] + t * pp[b1, O, L]).sum()
            np.add.at(C, (b0, O, L), 1 - t); np.add.at(C, (b1, O, L), t)
print(json.dumps(dict(clip=path.rsplit('/', 1)[-1].split('.')[0], section=B, frames=n) | {k: round(v / S, 4) for k, v in bits.items()}), flush=True)
