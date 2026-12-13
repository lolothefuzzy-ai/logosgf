#!/usr/bin/env python3
"""Activity as a hash (spec §72 follow-up). (A) identity: tiles whose top-8 content was seen before (store of every
earlier tile, same channel, like the tile history; or the co-located tile of the previous frame): hit rate and how often
the low pair then matches exactly. (B) key: activity quantized into 8 / 32 / 128 buckets x relative state, shared
model per frame-channel: does finer bucketing pay for its learning cost. Usage: hashp.py CLIP.y4m [FRAMES]"""
import numpy as np, sys, json
exec(open(__file__.replace('lowpair_hash.py', 'lowpair_sections.py')).read().split('EDGES =')[0])   # lgam, kt, load, med
path = sys.argv[1]; nf = int(sys.argv[2]) if len(sys.argv) > 2 else 10
w, h, F = load(path, nf)
if w * h > 4000000: F = F[:3]
n = F.shape[0]; lsb = (F & 3).astype(np.uint8); msb = (F >> 2).astype(np.uint8)
off = np.clip(med(F) - msb.astype(np.int32) * 4 + 2, 0, 7).astype(np.int64); r8 = np.abs(msb.astype(np.int32) - med(msb))
out = dict(clip=path.rsplit('/', 1)[-1].split('.')[0], frames=n)
for T in (8, 16, 64):
    hh, ww = h // T * T, w // T * T
    def tiles(P): return P[..., :hh, :ww].reshape(*P.shape[:-2], hh // T, T, ww // T, T).swapaxes(-3, -2).reshape(*P.shape[:-2], -1, T * T)
    tm, tl = tiles(msb), tiles(lsb)                      # n,3,ntiles,T*T
    tot = hit_any = low_any = hit_col = low_col = 0
    for ch in range(3):
        store = {}
        for f in range(n):
            for k in range(tm.shape[2]):
                key = tm[f, ch, k].tobytes(); tot += 1
                if key in store:
                    hit_any += 1; low_any += store[key] == tl[f, ch, k].tobytes()
                store[key] = tl[f, ch, k].tobytes()
                if f and np.array_equal(tm[f, ch, k], tm[f - 1, ch, k]):
                    hit_col += 1; low_col += np.array_equal(tl[f, ch, k], tl[f - 1, ch, k])
    out[f'T{T}'] = dict(hit_store=round(hit_any / tot, 4), low_exact_given_hit=round(low_any / max(hit_any, 1), 3),
                        hit_colocated=round(hit_col / tot, 4), low_exact_given_col=round(low_col / max(hit_col, 1), 3))
# (B) bucket resolution of the activity key (64x64 sections)
B = 64; hb, wb = (h + B - 1) // B, (w + B - 1) // B; NB = hb * wb
bid = ((np.arange(h)[:, None] // B) * wb + np.arange(w)[None, :] // B).astype(np.int64)
cnt = np.bincount(bid.ravel(), minlength=NB)
S = lsb.size
for nbk in (8, 32, 128):
    c = 0.0
    for f in range(n):
        for ch in range(3):
            act = np.bincount(bid.ravel(), r8[f, ch].ravel(), minlength=NB) / cnt
            k = np.minimum(nbk - 1, (np.log2(1 + act) * nbk / 5).astype(np.int64))   # log activity, 0..~5 -> nbk buckets
            Cc = np.bincount(((k[bid] * 8 + off[f, ch]) * 4 + lsb[f, ch]).ravel(), minlength=nbk * 32).reshape(nbk, 8, 4)
            c += sum(min(kt(Cc[j:j+1]), 2.0 * Cc[j].sum()) for j in range(nbk))     # a bucket at raw is sent raw
    out[f'key{nbk}'] = round(c / S, 4)
print(json.dumps(out), flush=True)
