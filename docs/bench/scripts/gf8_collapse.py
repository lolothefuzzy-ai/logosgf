#!/usr/bin/env python3
"""Complement-collapsed contexts for the 10-bit low pair (spec §70). Usage: gf8_collapse.py CLIP [BLK]
Reads dl/CLIP.y4m (10-bit 4:4:4, AOM CTC); BLK = 0 per-frame statistics, 64 per 64x64 block. One JSON line per run:
bits per sample of the low pair for each context form (s8 = 8 neighbour patterns, s6 = 000=111 and 010=101,
s4 = every pattern = its complement; _rel = with the relative-state bin; pair_rel = the pair as one 4-symbol state)."""
import numpy as np, sys, json
from math import lgamma, log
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
LN2 = log(2)
def kt(counts):  # adaptive code length in bits of a sequence with these per-context symbol counts (Dirichlet 1/2), order-free
    C = counts.astype(np.float64); K = C.shape[1]; n = C.sum(1)
    g = np.vectorize(lgamma)
    nz = n > 0
    t = g(K / 2) - K * lgamma(0.5) + g(C[nz] + 0.5).sum(1) - g(n[nz] + K / 2)
    return float(-t.sum() / LN2)
BLK = 0
def cost(sym, ctx, K, C):  # per-frame reset (BLK = 0) or per BLK x BLK block reset, summed
    if BLK:
        hh, ww = sym.shape[-2:]
        bid = (np.arange(hh)[:, None] // BLK) * ((ww + BLK - 1) // BLK) + np.arange(ww)[None, :] // BLK
        ctx = ctx.astype(np.int64) * int(bid.max() + 1) + bid; C = C * int(bid.max() + 1)
    tot = 0.0
    for f in range(sym.shape[0]):
        for ch in range(sym.shape[1]):
            j = np.bincount((ctx[f, ch].astype(np.int64) * K + sym[f, ch]).ravel(), minlength=C * K).reshape(C, K)
            tot += kt(j)
    return tot
def shift(P, dy, dx):  # neighbour plane with zero edges
    o = np.zeros_like(P)
    if dy == 0 and dx == 1: o[..., :, 1:] = P[..., :, :-1]
    elif dy == 1 and dx == 0: o[..., 1:, :] = P[..., :-1, :]
    else: o[..., 1:, 1:] = P[..., :-1, :-1]
    return o
COL6 = np.array([0, 1, 2, 3, 4, 2, 5, 0]); FLIP6 = np.array([0, 0, 0, 0, 0, 1, 0, 1])   # 000=111, 010=101; flip for 111, 101
COL4 = np.array([0, 1, 2, 3, 3, 2, 1, 0]); FLIP4 = (np.arange(8) >= 4).astype(int)       # every pattern = its complement
BLK = int(sys.argv[2]) if len(sys.argv) > 2 else 0
name = sys.argv[1]; w, h, F = load(f'dl/{name}.y4m')
if w * h > 4000000: F = F[:3]
n = len(F); S = F.size
lsb = (F & 3).astype(np.int64); msb = (F >> 2).astype(np.int64)
off = np.clip(med(F) - msb * 4 + 2, 0, 7).astype(np.int64)
L, A = shift(lsb, 0, 1), shift(lsb, 1, 0)
r = dict(clip=name, n=n, blk=BLK)
r['pair_rel_la'] = cost(lsb, off * 16 + L * 4 + A, 4, 128) / S     # last round's best form, now with learning cost
r['pair_rel'] = cost(lsb, off, 4, 8) / S
for b in (1, 0):
    B = (lsb >> b) & 1
    p = (shift(B, 0, 1) << 2) | (shift(B, 1, 0) << 1) | shift(B, 1, 1)
    hi = ((lsb >> 1) & 1) if b == 0 else np.zeros_like(B)          # bit0 also sees its own bit1
    for tag, col, flip, nc in (('s8', np.arange(8), np.zeros(8, int), 8), ('s6', COL6, FLIP6, 6), ('s4', COL4, FLIP4, 4)):
        sym = B ^ flip[p]; c = col[p] * 2 + hi
        r[f'b{b}_{tag}'] = cost(sym, c, 2, nc * 2) / S
        r[f'b{b}_{tag}_rel'] = cost(sym, c * 8 + off, 2, nc * 16) / S
for tag in ('s8', 's6', 's4'):
    r[tag] = r[f'b1_{tag}'] + r[f'b0_{tag}']; r[tag + '_rel'] = r[f'b1_{tag}_rel'] + r[f'b0_{tag}_rel']
print(json.dumps(r), flush=True)
