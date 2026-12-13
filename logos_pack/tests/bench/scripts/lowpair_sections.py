#!/usr/bin/env python3
"""Low-pair (10-bit) section probe. Do the low 2 bits correlate across 64x64 sections, and if not, does the
top-8 activity of a section (decoder-visible) explain them? Usage: sect.py DIR/CLIP.y4m [FRAMES]
All costs: adaptive (Krichevsky-Trofimov / Dirichlet), order-free, bits per sample, learning included."""
import numpy as np, sys, json
B = 64
LG_G, LG_C = 7.0, np.array([0.99999999999980993, 676.5203681218851, -1259.1392167224028, 771.32342877765313,
                           -176.61502916214059, 12.507343278686905, -0.13857109526572012, 9.9843695780195716e-6, 1.5056327351493116e-7])
def lgam(x):  # Lanczos, x >= 0.5
    x = np.asarray(x, np.float64) - 1.0; a = np.full_like(x, LG_C[0]); t = x + LG_G + 0.5
    for i in range(1, 9): a = a + LG_C[i] / (x + i)
    return 0.5 * np.log(2 * np.pi) + (x + 0.5) * np.log(t) - t + np.log(a)
def kt(c, alpha=None):  # c: (..., K) counts; alpha: same shape prior (default 1/2); returns bits summed
    c = c.astype(np.float64); al = np.full_like(c, 0.5) if alpha is None else alpha
    n = c.sum(-1); A = al.sum(-1)
    v = lgam(A) - lgam(al).sum(-1) + lgam(al + c).sum(-1) - lgam(A + n)
    return float(-v[n > 0].sum() / np.log(2))
def load(p, nmax):
    b = open(p, 'rb').read(); e = b.index(b'\n'); hdr = b[:e].split()
    w = int([t for t in hdr if t.startswith(b'W')][0][1:]); h = int([t for t in hdr if t.startswith(b'H')][0][1:])
    fs = w * h * 3 * 2; o = e + 1; fr = []
    while len(fr) < nmax:
        e2 = b.find(b'\n', o)
        if e2 < 0 or b[o:o+5] != b'FRAME' or e2 + 1 + fs > len(b): break
        fr.append(np.frombuffer(b, '<u2', w * h * 3, e2 + 1).reshape(3, h, w)); o = e2 + 1 + fs
    return w, h, np.stack(fr)
def med(P):
    P = P.astype(np.int32); a = np.zeros_like(P); b = np.zeros_like(P); c = np.zeros_like(P)
    a[..., :, 1:] = P[..., :, :-1]; b[..., 1:, :] = P[..., :-1, :]; c[..., 1:, 1:] = P[..., :-1, :-1]
    a[..., :, 0] = b[..., :, 0]; b[..., 0, :] = a[..., 0, :]; c[..., 0, :] = a[..., 0, :]; c[..., :, 0] = b[..., :, 0]
    mx, mn = np.maximum(a, b), np.minimum(a, b)
    return np.where(c >= mx, mn, np.where(c <= mn, mx, a + b - c))
EDGES = np.array([0.5, 1, 2, 3, 5, 8, 13])   # mean |top-8 residual| per section -> activity class 0..7
path = sys.argv[1]; nf = int(sys.argv[2]) if len(sys.argv) > 2 else 10
w, h, F = load(path, nf)
if w * h > 4000000: F = F[:3]
n = F.shape[0]; hb, wb = (h + B - 1) // B, (w + B - 1) // B; NB = hb * wb
bid = ((np.arange(h)[:, None] // B) * wb + np.arange(w)[None, :] // B).astype(np.int64)
lsb = (F & 3).astype(np.int64); msb = (F >> 2).astype(np.int32)
off = np.clip(med(F) - msb * 4 + 2, 0, 7).astype(np.int64)      # relative state: where the 10-bit prediction sits in the cell
r8 = np.abs(msb - med(msb))                                     # top-8 residual: known to the decoder before the low bits
S = lsb.size
cost = dict(raw=2.0 * S, z0_fresh=0, rel_shared=0, rel_fresh=0, rel_seed_left=0, rel_seed_left32=0, rel_seed_prev=0,
            act_shared=0, act_prev=0, act_gate=0, act_prev_gate=0, rel_seed_prev32=0, hier=0, hier_gate=0)
prevA = None
blk_rows = []          # per-section: activity, zero-order cost per sample, rel_fresh cost per sample
prevC = None
for f in range(n):
    curC = []; curA = []
    for ch in range(3):
        L, O = lsb[f, ch], off[f, ch]
        act = np.bincount(bid.ravel(), r8[f, ch].ravel(), minlength=NB) / np.bincount(bid.ravel(), minlength=NB)
        cls = np.searchsorted(EDGES, act)                                    # per section
        C = np.bincount(((bid * 8 + O) * 4 + L).ravel(), minlength=NB * 32).reshape(NB, 8, 4)  # section x rel x pair
        curC.append(C)
        cost['z0_fresh'] += kt(C.sum(1))
        cost['rel_shared'] += kt(C.sum(0))
        cost['rel_fresh'] += kt(C)
        # seeded from the left section (above for the first column): full counts, and scaled to 32 pseudo-samples per context
        nb = np.arange(NB); src = np.where(nb % wb > 0, nb - 1, nb - wb)
        prior = np.where((src >= 0)[:, None, None], C[np.maximum(src, 0)], 0).astype(np.float64)
        cost['rel_seed_left'] += kt(C, 0.5 + prior)
        tot = prior.sum(-1, keepdims=True); cost['rel_seed_left32'] += kt(C, 0.5 + np.where(tot > 0, prior * 32 / np.maximum(tot, 1), 0))
        cost['rel_seed_prev'] += kt(C, 0.5 + (prevC[ch] if prevC is not None else np.zeros(C.shape)))
        P0 = prevC[ch].astype(np.float64) if prevC is not None else np.zeros(C.shape)
        t0 = P0.sum(-1, keepdims=True); cost['rel_seed_prev32'] += kt(C, 0.5 + np.where(t0 > 0, P0 * 32 / np.maximum(t0, 1), 0))
        # hierarchical: each section starts from the previous frame's model for its activity class (32 pseudo-samples per context)
        PA = prevA[ch] if prevA is not None else np.zeros((8, 8, 4))
        ta = PA.sum(-1, keepdims=True); pri = np.where(ta > 0, PA * 32 / np.maximum(ta, 1), 0)[cls]
        hb_ = np.array([kt(C[k:k+1], 0.5 + pri[k:k+1]) for k in range(NB)])
        cost['hier'] += float(hb_.sum())
        # gate: a section whose class model said "noise" last frame (>= 1.98 bits) is sent raw, no flag (decoder knows both)
        prev_bits = np.array([kt(PA[k:k+1]) / max(PA[k].sum(), 1) if PA[k].sum() else 0 for k in range(8)])
        noisy = prev_bits[cls] >= 1.98
        cost['hier_gate'] += float(np.where(noisy, 2.0 * C.sum((1, 2)), hb_).sum())
        # activity class as context, shared over the frame (sections with the same activity share statistics)
        Ca = np.zeros((8, 8, 4)); np.add.at(Ca, cls, C); curA.append(Ca)
        cost['act_shared'] += kt(Ca)
        per_cls = np.array([kt(Ca[k:k+1]) for k in range(8)]); raw_cls = 2.0 * Ca.sum((1, 2))
        cost['act_gate'] += float(np.minimum(per_cls, raw_cls).sum()) + 8       # 1 flag per class per frame-channel
        # + previous frame's co-located pair
        Pp = lsb[f - 1, ch] if f else np.zeros_like(L)
        Cp = np.bincount((((cls[bid] * 8 + O) * 4 + Pp) * 4 + L).ravel(), minlength=8 * 8 * 4 * 4).reshape(8, 32, 4)
        cost['act_prev'] += kt(Cp)
        pc = np.array([kt(Cp[k:k+1]) for k in range(8)]); rc = 2.0 * Cp.sum((1, 2))
        cost['act_prev_gate'] += float(np.minimum(pc, rc).sum()) + 8
        for k in range(NB):
            nk = C[k].sum()
            if nk: blk_rows.append((act[k], kt(C[k].sum(0)[None]) / nk, kt(C[k][None]) / nk))
    prevC = curC; prevA = curA
R = np.array(blk_rows)
la = np.log2(1 + R[:, 0])
out = dict(clip=path.rsplit('/', 1)[-1].split('.')[0], frames=n, sections=NB, **{k: round(v / S, 4) for k, v in cost.items()},
           corr_activity_vs_cost=round(float(np.corrcoef(la, R[:, 2])[0, 1]), 3),
           share_sections_below_1_9=round(float((R[:, 2] < 1.9).mean()), 3),
           cost_by_activity=[round(float(R[np.searchsorted(EDGES, R[:, 0]) == k, 2].mean()), 3) if (np.searchsorted(EDGES, R[:, 0]) == k).any() else None for k in range(8)],
           sections_by_activity=[int((np.searchsorted(EDGES, R[:, 0]) == k).sum()) for k in range(8)])
print(json.dumps(out), flush=True)
