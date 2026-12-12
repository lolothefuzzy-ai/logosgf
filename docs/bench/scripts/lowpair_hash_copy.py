"""Skip-linked low copy estimate: tiles (16x16) whose top 8 bits equal the co-located tile of the previous frame (the
decoder knows this from the skip map) get one flag 'low pair unchanged'; if set, the low pair is copied (0 bits).
Cost of the other samples: static -log2 p(pair | relative state) from the frame's own statistics (an optimistic
stand-in for the adaptive coder, used for both sides). Flag cost: entropy of the flag over hit tiles."""
import numpy as np, sys, json
exec(open(__file__.replace('lowpair_hash_copy.py', 'lowpair_sections.py')).read().split('EDGES =')[0])
path = sys.argv[1]; w, h, F = load(path, 10)
if w * h > 4000000: F = F[:3]
n = F.shape[0]; T = 16; hh, ww = h // T * T, w // T * T
lsb = (F & 3).astype(np.int64)[..., :hh, :ww]; msb = (F >> 2)[..., :hh, :ww]
off = np.clip(med(F) - (F >> 2).astype(np.int32) * 4 + 2, 0, 7).astype(np.int64)[..., :hh, :ww]
def tl(P): return P.reshape(*P.shape[:-2], hh // T, T, ww // T, T).swapaxes(-3, -2).reshape(*P.shape[:-2], -1, T * T)
base = copy = 0.0; S = 0
for f in range(n):
    for ch in range(3):
        L, O = lsb[f, ch], off[f, ch]
        j = np.bincount((O * 4 + L).ravel(), minlength=32).reshape(8, 4).astype(float) + 0.5
        bits = -np.log2(j / j.sum(1, keepdims=True))[O, L]                  # per-sample cost, same model both sides
        bt = tl(bits).sum(-1); S += L.size; base += bt.sum()
        if f == 0: copy += bt.sum(); continue
        same_top = (tl(msb[f, ch]) == tl(msb[f - 1, ch])).all(-1)
        same_low = (tl(L) == tl(lsb[f - 1, ch])).all(-1)
        hit = same_top; ok = hit & same_low
        p = ok.sum() / max(hit.sum(), 1); hf = 0 if p in (0, 1) else -(p * np.log2(p) + (1 - p) * np.log2(1 - p))
        copy += bt[~ok].sum() + hf * hit.sum()
print(json.dumps(dict(clip=path.rsplit('/', 1)[-1].split('.')[0], base=round(base / S, 4), copy=round(copy / S, 4), saving_pct=round(100 * (1 - copy / base), 2))))
