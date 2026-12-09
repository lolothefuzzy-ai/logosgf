#!/usr/bin/env python3
"""Deterministic synthetic stress clips for the lossless-codec benchmark (logos_pack vs x264/x265/FFV1/UT/FFVHuff/QOI/PNG).

usage: python3 gen_stress.py OUTDIR [--only name,name,...] [--big] [--list]

Writes OUTDIR/<name>.rgb (raw RGB24, row-major, 3 bytes/pixel, frames concatenated; ffmpeg: -f rawvideo -pix_fmt rgb24
-s WxH) and OUTDIR/manifest.csv (name,W,H,frames,mechanism,targets) listing every clip present in OUTDIR with the
right size. Clips are <= 1280x720 and 30-60 frames; the 4K clip (uhd) is only written with --big.
python3 + numpy only, no network. Every clip uses its own fixed seeds, so its bytes do not depend on which other clips
are generated. The md5 printed per clip identifies the output of one numpy build (FFT / sin / exp rounding may differ
across numpy builds or CPUs, so compare md5s on the same machine).

Content is built once per clip and then animated: a photographic-like base (multi-octave 1/f noise fields mixed into
soft-edged materials, lighting, anti-aliased objects and lines, signs with text-like glyphs, lens blur, fixed sensor
noise), UI/desktop renderings with a synthetic stroke font, cartoon cels, sprites, dither patterns, wave fields.
"""
import argparse, csv, hashlib, math, os, sys, time
import numpy as np

F32 = np.float32
CLIPS = []


def clip(name, w, h, frames, mechanism, targets, big=False):
    def reg(fn):
        CLIPS.append(dict(name=name, w=w, h=h, frames=frames, mechanism=mechanism, targets=targets, big=big, gen=fn))
        return fn
    return reg


# ------------------------------------------------------------------------------------------------------- primitives

def q8(a):
    """round half up, clamp, uint8"""
    return np.clip(np.floor(a + 0.5), 0, 255).astype(np.uint8)


def fbm(rng, h, w, beta, lowcut=1.5):
    """zero-mean unit-std field with amplitude spectrum ~ f^-beta (multi-octave 1/f noise)"""
    spec = np.fft.rfft2(rng.standard_normal((h, w), dtype=F32))
    fy = np.fft.fftfreq(h).astype(F32)[:, None]
    fx = np.fft.rfftfreq(w).astype(F32)[None, :]
    f = np.maximum(np.sqrt(fy * fy + fx * fx), F32(lowcut / max(h, w)))
    spec *= f ** F32(-beta)
    spec[0, 0] = 0
    out = np.fft.irfft2(spec, s=(h, w)).astype(F32)
    return (out - out.mean()) / (out.std() + F32(1e-12))


def blur(a, passes=1):
    """binomial [1 2 1]/4 blur over axes 0 and 1, edges replicated"""
    for _ in range(passes):
        p = np.concatenate([a[:1], a, a[-1:]], 0)
        a = (p[:-2] + p[2:]) * F32(0.25) + p[1:-1] * F32(0.5)
        p = np.concatenate([a[:, :1], a, a[:, -1:]], 1)
        a = (p[:, :-2] + p[:, 2:]) * F32(0.25) + p[:, 1:-1] * F32(0.5)
    return a


def bounce(p0, v, t, lo, hi):
    """p0 + v*t reflected into [lo, hi] (integers in -> integers out)"""
    L = hi - lo
    if L <= 0:
        return lo
    q = (p0 - lo + v * t) % (2 * L)
    return lo + (q if q <= L else 2 * L - q)


def paste(dst, src, mask, x, y):
    """copy src where bool mask into dst at top-left (x, y), clipped"""
    H, W = dst.shape[:2]
    h, w = mask.shape
    x0, y0, x1, y1 = max(x, 0), max(y, 0), min(x + w, W), min(y + h, H)
    if x1 > x0 and y1 > y0:
        m = mask[y0 - y:y1 - y, x0 - x:x1 - x]
        dst[y0:y1, x0:x1][m] = src[y0 - y:y1 - y, x0 - x:x1 - x][m]


def put_mask(img, m, x, y, col):
    """paint colour where bool mask m (top-left x, y), clipped"""
    H, W = img.shape[:2]
    h, w = m.shape
    x0, y0, x1, y1 = max(x, 0), max(y, 0), min(x + w, W), min(y + h, H)
    if x1 > x0 and y1 > y0:
        img[y0:y1, x0:x1][m[y0 - y:y1 - y, x0 - x:x1 - x]] = col


def shape_cov(h, w, kind, cx, cy, a, b, ang=0.0):
    """anti-aliased coverage of an ellipse / rotated rectangle (half-axes a, b) -> (y0, x0, cov) or None"""
    r = math.hypot(a, b) + 2
    x0, x1 = max(0, int(cx - r)), min(w, int(cx + r) + 2)
    y0, y1 = max(0, int(cy - r)), min(h, int(cy + r) + 2)
    if x1 <= x0 or y1 <= y0:
        return None
    yy = np.arange(y0, y1, dtype=F32)[:, None] - F32(cy)
    xx = np.arange(x0, x1, dtype=F32)[None, :] - F32(cx)
    c, s = F32(math.cos(ang)), F32(math.sin(ang))
    u, v = xx * c + yy * s, yy * c - xx * s
    if kind == "ellipse":
        d = (np.sqrt((u / F32(a)) ** 2 + (v / F32(b)) ** 2) - 1) * F32(min(a, b))
    else:
        d = np.maximum(np.abs(u) - F32(a), np.abs(v) - F32(b))
    return y0, x0, np.clip(F32(0.5) - d, 0, 1)


def bilinear(src, xs, ys):
    """sample src (H,W,C) float32 at fractional coords (pixel centres on integers), edges clamped"""
    H, W, C = src.shape
    xs = np.clip(xs, 0, W - 1.001)
    ys = np.clip(ys, 0, H - 1.001)
    x0, y0 = xs.astype(np.int64), ys.astype(np.int64)
    fx, fy = (xs - x0).astype(F32)[..., None], (ys - y0).astype(F32)[..., None]
    flat, i = src.reshape(-1, C), y0 * W + x0
    a, b, c, d = flat[i], flat[i + 1], flat[i + W], flat[i + W + 1]
    top = a + (b - a) * fx
    return top + (c + (d - c) * fx - top) * fy


def resample_sep(src, xs, ys):
    """axis-separable bilinear resample at column coords xs and row coords ys"""
    H, W = src.shape[:2]
    xs, ys = np.clip(xs, 0, W - 1.001), np.clip(ys, 0, H - 1.001)
    x0, y0 = xs.astype(np.int64), ys.astype(np.int64)
    fx, fy = (xs - x0).astype(F32)[None, :, None], (ys - y0).astype(F32)[:, None, None]
    cols = src[:, x0] + (src[:, x0 + 1] - src[:, x0]) * fx
    return cols[y0] + (cols[y0 + 1] - cols[y0]) * fy


# ------------------------------------------------------------------------------------------------- text-like glyphs

class Glyphs:
    """synthetic stroke font (5x7 glyphs in 6x9 cells, glyph 0 = space) + Zipf-distributed vocabulary"""

    def __init__(self, seed=7, n=80, nwords=500):
        rng = np.random.default_rng(seed)

        def seg(r0, c0, r1, c1):
            k = max(abs(r1 - r0), abs(c1 - c0))
            return [(int(round(r0 + (r1 - r0) * i / k)), int(round(c0 + (c1 - c0) * i / k))) for i in range(k + 1)]
        cap = [seg(0, 0, 0, 4), seg(3, 0, 3, 4), seg(6, 0, 6, 4), seg(0, 0, 3, 0), seg(3, 0, 6, 0), seg(0, 4, 3, 4),
               seg(3, 4, 6, 4), seg(0, 2, 6, 2), seg(0, 0, 6, 4), seg(6, 0, 0, 4), seg(0, 0, 3, 2), seg(3, 2, 0, 4)]
        low = [seg(2, 0, 2, 4), seg(4, 0, 4, 4), seg(6, 0, 6, 4), seg(2, 0, 6, 0), seg(2, 4, 6, 4), seg(2, 2, 6, 2),
               seg(0, 0, 6, 0), seg(0, 4, 6, 4), seg(2, 0, 6, 4), seg(6, 0, 2, 4)]
        font = np.zeros((n, 7, 5), bool)
        seen, i = {font[0].tobytes()}, 1
        while i < n:
            pool = low if rng.random() < 0.65 else cap
            g = np.zeros((7, 5), bool)
            for j in rng.choice(len(pool), size=int(rng.integers(2, 5)), replace=False):
                for r, c in pool[j]:
                    g[r, c] = True
            if g.tobytes() not in seen:
                seen.add(g.tobytes())
                font[i] = g
                i += 1
        self.cell = np.zeros((n, 9, 6), bool)
        self.cell[:, 1:8, :5] = font
        gp = 1.0 / (np.arange(1, n) + 2.0)
        self.words = [rng.choice(np.arange(1, n), size=int(L), p=gp / gp.sum()) for L in rng.integers(1, 10, nwords)]
        wp = 1.0 / (np.arange(nwords) + 1.0)
        self.wp = wp / wp.sum()

    def lines(self, rng, nlines, ncols, ragged=True, colors=None):
        """word-wrapped glyph ids (nlines, ncols) and per-glyph colour ids (colors = probabilities)"""
        ids = np.zeros((nlines, ncols), np.int16)
        cid = np.zeros((nlines, ncols), np.int16)
        for r in range(nlines):
            end = int(rng.integers(ncols // 3, ncols + 1)) if ragged else ncols
            c = 0
            while True:
                wd = self.words[int(rng.choice(len(self.words), p=self.wp))]
                if c + len(wd) > end:
                    break
                ids[r, c:c + len(wd)] = wd
                if colors is not None:
                    cid[r, c:c + len(wd)] = rng.choice(len(colors), p=colors)
                c += len(wd) + 1
        return ids, cid

    def render(self, ids, scale=1):
        """crisp bool mask (rows*9*scale, cols*6*scale)"""
        L, N = ids.shape
        m = self.cell[ids].transpose(0, 2, 1, 3).reshape(L * 9, N * 6)
        return m.repeat(scale, 0).repeat(scale, 1) if scale > 1 else m

    def render_aa(self, ids, s, ss=4):
        """anti-aliased coverage at fractional scale s (4x4 supersampled)"""
        m = self.render(ids)
        H, W = m.shape
        Ho, Wo = max(1, int(H * s)), max(1, int(W * s))
        ry = np.minimum((np.arange(Ho * ss) / (s * ss)).astype(np.int64), H - 1)
        rx = np.minimum((np.arange(Wo * ss) / (s * ss)).astype(np.int64), W - 1)
        return m[ry][:, rx].reshape(Ho, ss, Wo, ss).mean(axis=(1, 3), dtype=F32)

    @staticmethod
    def expand(cid, scale=1):
        return cid.repeat(9 * scale, 0).repeat(6 * scale, 1)


_G = []


def glyphs():
    if not _G:
        _G.append(Glyphs())
    return _G[0]


def digits(n):
    """glyph ids for the decimal digits of n (glyphs 1..10 play the digits)"""
    return np.array([[1 + int(ch) for ch in str(n)]], np.int16)


# ------------------------------------------------------------------------------------------------- base textures

NAT = np.array([(112, 146, 190), (178, 196, 214), (74, 104, 52), (108, 132, 70), (128, 108, 84), (156, 148, 136),
                (92, 72, 58), (196, 182, 156), (64, 84, 104), (168, 84, 62), (210, 206, 198), (46, 50, 56)], F32)
SKY, HAZE, FOLIAGE, GRASS, SOIL, CONCRETE, BARK, SAND, WATER, BRICK, WALL, ASPHALT = range(12)
OBJ = np.concatenate([NAT, np.array([(190, 40, 40), (220, 190, 40), (40, 80, 170), (235, 235, 230), (25, 25, 28)], F32)])
CA = np.array([0.9, -0.2, -0.7], F32)
CB = np.array([-0.3, 0.6, -0.3], F32)


def photo(h, w, seed, sat=1.0, gain=1.0, noise=1.0, text=True, pal=None, as_float=False):
    """photographic-like RGB image: soft-edged materials with multi-octave texture, lighting, AA objects/lines,
    signs with AA glyph text, lens blur, fixed sensor noise"""
    rng = np.random.default_rng(seed)
    seg, shade = fbm(rng, h, w, 2.0), fbm(rng, h, w, 2.4)
    fine, mid = fbm(rng, h, w, 0.85), fbm(rng, h, w, 1.35)
    ca, cb = fbm(rng, h, w, 1.8), fbm(rng, h, w, 1.8)
    pal = NAT[list(pal)] if pal is not None else NAT
    K = min(5, len(pal))
    cols = pal[rng.choice(len(pal), K, replace=False)] + rng.uniform(-15, 15, (K, 3)).astype(F32)
    mat = np.digitize(seg, np.quantile(seg[::3, ::3], np.linspace(0, 1, K + 1)[1:-1]))
    img = np.zeros((h, w, 3), F32)
    for m in range(K):
        wgt = blur((mat == m).astype(F32), 2)
        lum = F32(rng.uniform(3, 30)) * fine + F32(rng.uniform(4, 22)) * mid
        img += wgt[..., None] * (cols[m] + lum[..., None])
    img += F32(rng.uniform(4, 9)) * (ca[..., None] * CA + cb[..., None] * CB)
    area = h * w / (1280 * 720)
    for _ in range(max(2, int(45 * area))):
        kind = ("ellipse", "rect", "line")[int(rng.choice(3, p=[0.4, 0.4, 0.2]))]
        cx, cy, ang = rng.uniform(0, w), rng.uniform(0, h), rng.uniform(0, math.pi)
        if kind == "line":
            kind, a, b = "rect", rng.uniform(0.05, 0.3) * min(h, w), rng.uniform(0.6, 2.5)
        else:
            r = rng.uniform(0.01, 0.09) * min(h, w)
            a, b = r * rng.uniform(0.5, 1.8), r * rng.uniform(0.5, 1.8)
        sc = shape_cov(h, w, kind, cx, cy, a, b, ang)
        col = OBJ[rng.integers(len(OBJ))] + rng.uniform(-20, 20, 3).astype(F32)
        amp = F32(rng.uniform(2, 12))
        if sc is None:
            continue
        y0, x0, cov = sc
        hh, ww = cov.shape
        obj = col * np.linspace(1.15, 0.8, hh, dtype=F32)[:, None, None] + amp * mid[y0:y0 + hh, x0:x0 + ww, None]
        d = img[y0:y0 + hh, x0:x0 + ww]
        d += cov[..., None] * (obj - d)
    if text:
        T = glyphs()
        for _ in range(max(1, int(4 * area))):
            s = rng.uniform(1.1, 2.4)
            ids, _ = T.lines(rng, int(rng.integers(1, 5)), int(rng.integers(8, 28)))
            light = rng.random() < 0.6
            bgc = rng.uniform(200, 240, 3) if light else rng.uniform(20, 70, 3)
            fgc = rng.uniform(10, 50, 3) if light else rng.uniform(200, 250, 3)
            cov = T.render_aa(ids, s)
            th, tw = cov.shape
            pad = int(3 * s) + 2
            if th + 2 * pad >= h or tw + 2 * pad >= w:
                continue
            y, x = int(rng.integers(0, h - th - 2 * pad)), int(rng.integers(0, w - tw - 2 * pad))
            d = img[y:y + th + 2 * pad, x:x + tw + 2 * pad]
            d[...] = d * F32(0.08) + bgc.astype(F32) * F32(0.92)
            dd = d[pad:pad + th, pad:pad + tw]
            dd += cov[..., None] * (fgc.astype(F32) - dd)
    img *= (1 + F32(0.18) * shade)[..., None]
    if sat != 1.0:
        g = img.mean(axis=2, keepdims=True)
        img = g + (img - g) * F32(sat)
    img = blur(img, 1) * F32(gain)
    img += rng.standard_normal(img.shape, dtype=F32) * F32(noise)
    if as_float:
        return np.clip(img, 0, 255)
    out = q8(img)
    out.flags.writeable = False
    return out


def sprite(kind, h, w, col):
    """(rgb uint8, bool mask) for a few sprite designs; crate and icon are opaque"""
    yy, xx = np.mgrid[0:h, 0:w].astype(F32)
    u, v = (xx + 0.5 - w / 2) / F32(w / 2), (yy + 0.5 - h / 2) / F32(h / 2)
    r = np.sqrt(u * u + v * v)
    col = np.array(col, F32)
    lit = np.clip(1.25 - 0.5 * np.sqrt((u + 0.4) ** 2 + (v + 0.4) ** 2), 0.35, 1.3)[..., None]
    m = np.ones((h, w), bool)
    if kind == "ball":
        m, rgb = r <= 1, col * lit
    elif kind == "ring":
        m, rgb = (r <= 1) & (r >= 0.55), col * lit
    elif kind == "gem":
        m = np.abs(u) + np.abs(v) <= 1
        rgb = col * np.where(u > 0, np.where(v > 0, 0.7, 1.1), np.where(v > 0, 0.9, 1.3))[..., None]
    elif kind == "star":
        m, rgb = r <= 0.45 + 0.55 * np.abs(np.cos(2.5 * np.arctan2(v, u))), col * lit
    elif kind == "ship":
        m = (v > -0.95) & (v < 0.85) & (np.abs(u) < (v + 0.95) * 0.55)
        rgb = col * (1.15 - 0.3 * np.abs(u))[..., None]
        rgb[(np.abs(u) < 0.15) & (v > -0.3) & (v < 0.2)] = (60, 160, 230)
    elif kind == "face":
        m, rgb = r <= 1, col * lit
        rgb[np.hypot(np.abs(u) - 0.35, v + 0.2) < 0.2] = 250
        rgb[np.hypot(np.abs(u) - 0.38, v + 0.17) < 0.09] = 20
        rgb[(r > 0.88) & m] = 30
    elif kind == "crate":
        rgb = col * np.where((yy // 4) % 2 == 0, 1.0, 0.86)[..., None]
        rgb[(xx < 2) | (yy < 2) | (xx >= w - 2) | (yy >= h - 2) | (np.abs(xx - yy) < 1.5)] = col * 0.55
    else:  # icon: opaque rounded-ish tile with a glyph
        rgb = col * (1.1 - 0.15 * (v + 1))[..., None]
        s = max(1, min(h, w) // 10)
        gm = glyphs().cell[7, 1:8, :5].repeat(s, 0).repeat(s, 1)
        oy, ox = (h - gm.shape[0]) // 2, (w - gm.shape[1]) // 2
        rgb[oy:oy + gm.shape[0], ox:ox + gm.shape[1]][gm] = 250
    return q8(rgb), m


def cartoon(h, w, seed):
    """flat-colour cels with two-tone shading and 2-px dark outlines"""
    rng = np.random.default_rng(seed)
    seg, light = fbm(rng, h, w, 2.5), fbm(rng, h, w, 2.0)
    pal = np.array([(250, 214, 165), (120, 190, 230), (130, 200, 120), (240, 150, 160), (200, 170, 230),
                    (250, 240, 150), (160, 120, 90)], F32)
    lab = np.digitize(seg, np.quantile(seg[::3, ::3], np.linspace(0, 1, len(pal) + 1)[1:-1]))
    img = pal[lab]
    img[light > 0.7] *= F32(0.78)
    e = np.zeros((h, w), bool)
    e[:, 1:] |= lab[:, 1:] != lab[:, :-1]
    e[1:, :] |= lab[1:, :] != lab[:-1, :]
    e[:, 1:] |= e[:, :-1].copy()
    img[e] = (35, 28, 40)
    return q8(img)


def window(img, rng, x, y, w, h, title_rgb, scale=1):
    """application window (shadow, border, title bar with text and buttons, text body) drawn into float img"""
    T = glyphs()
    img[y + 8:y + h + 8, x + 8:x + w + 8] *= F32(0.6)
    img[y:y + h, x:x + w] = (190, 190, 195)
    img[y + 1:y + h - 1, x + 1:x + w - 1] = (250, 250, 250)
    img[y + 1:y + 27, x + 1:x + w - 1] = np.linspace(1.0, 0.82, 26, dtype=F32)[:, None, None] * np.array(title_rgb, F32)
    ids, _ = T.lines(rng, 1, max(4, (w - 120) // 12))
    put_mask(img, T.render(ids, 2)[:, :max(1, w - 110)], x + 10, y + 5, (245, 245, 250))
    for i, c in enumerate([(230, 90, 80), (230, 190, 70), (90, 190, 90)]):
        sc = shape_cov(img.shape[0], img.shape[1], "ellipse", x + w - 18 - 20 * i, y + 14, 6, 6)
        if sc:
            y0, x0, cov = sc
            d = img[y0:y0 + cov.shape[0], x0:x0 + cov.shape[1]]
            d += cov[..., None] * (np.array(c, F32) - d)
    cw, ch = 6 * scale, 9 * scale + 3
    ids, cid = T.lines(rng, max(1, (h - 44) // ch), max(1, (w - 24) // cw), colors=[0.9, 0.1])
    m, cm = T.render(ids, scale), T.expand(cid, scale)
    for k, c in enumerate([(30, 30, 34), (20, 80, 200)]):
        mk = m & (cm == k)
        for r in range(ids.shape[0]):
            put_mask(img, mk[r * 9 * scale:(r + 1) * 9 * scale], x + 12, y + 36 + r * ch, c)


def desktop(h, w, seed):
    """desktop: smooth wallpaper, taskbar with icons and clock, two text windows; returns float32 image"""
    rng = np.random.default_rng(seed)
    yy, xx = np.linspace(0, 1, h, dtype=F32)[:, None], np.linspace(0, 1, w, dtype=F32)[None, :]
    f = fbm(rng, h, w, 2.6) * F32(18)
    img = np.stack([40 + 50 * xx + f, 60 + 40 * yy + f * F32(0.8), 110 + 70 * (1 - yy) + f * F32(0.6)], -1)
    img[h - 34:] = (30, 32, 38)
    for i in range(9):
        rgb, _ = sprite("icon", 24, 24, OBJ[(3 * i) % len(OBJ)])
        img[h - 29:h - 5, 8 + 32 * i:32 + 32 * i] = rgb
    put_mask(img, glyphs().render(digits(1042), 2), w - 70, h - 26, (230, 230, 230))
    window(img, rng, int(0.04 * w), int(0.05 * h), int(0.46 * w), int(0.55 * h), (60, 100, 180), 1)
    window(img, rng, int(0.42 * w), int(0.12 * h), int(0.54 * w), int(0.42 * h), (90, 90, 100), 2)
    return img


# ------------------------------------------------------------------------------------------------------------ clips

@clip("subpel_pan", 1280, 720, 30, "sub-pel motion: horizontal pan 0.5 px/frame, bilinear, rounded",
      "LOGOS: integer vectors only + single ref -> every frame leaves interpolation residuals. x264/x265 win: "
      "half-pel interpolation predicts it (and an exact 1-px shift sits 2 frames back: multi-ref). FFV1/intra unaffected")
def g_subpel_pan(W, H, N):
    base = photo(H, W + 40, 101).astype(F32)
    for t in range(N):
        x = 0.25 + 0.5 * t              # phases .25/.75 alternate: equal blur on every frame
        xi = int(x)
        a, b = base[:, xi:xi + W], base[:, xi + 1:xi + 1 + W]
        yield q8(a + (b - a) * F32(x - xi))


@clip("int_pan_large", 1280, 720, 30, "large global motion: integer pan (37,37) px/frame, 8% new content/frame",
      "LOGOS: must discover a (-37,-37) global vector (per-tile diamond range 8 cannot); if it loses badly to x264, "
      "global-vector discovery is broken. x264/x265: block search (x264 veryslow merange 24) must reach it via "
      "predictors. Intra codecs flat; inter codecs should all win big")
def g_int_pan_large(W, H, N):
    v = 37
    base = photo(H + v * (N - 1), W + v * (N - 1), 102)
    for t in range(N):
        yield base[v * t:v * t + H, v * t:v * t + W]


@clip("parallax3", 1280, 720, 30, "3 motion layers (-2,0) (-8,-1) (-19,-2) with occlusion, binary masks",
      "LOGOS: only 2 global vectors; the 3rd layer is >=11 px from both (beyond diamond range 8) -> per-tile "
      "prediction or intra; layer edges cut tiles; disocclusions intra (single ref). x264/x265 win: per-partition MVs, "
      "multi-ref/B-frames for uncovered areas. LOGOS should still beat intra codecs")
def g_parallax3(W, H, N):
    rng = np.random.default_rng(103)
    vs = [(2, 0), (8, 1), (19, 2)]
    dims = [(H + vy * (N - 1), W + vx * (N - 1)) for vx, vy in vs]
    L0 = photo(*dims[0], 1031, pal=[SKY, HAZE, FOLIAGE, GRASS, WATER])
    h1, w1 = dims[1]
    L1 = photo(h1, w1, 1032, pal=[CONCRETE, BRICK, WALL, ASPHALT, SAND]).astype(F32)
    top, left = np.full(w1, h1, np.int64), np.zeros(w1, np.int64)
    x = 0
    while x < w1:
        bw = int(rng.integers(50, 170))
        top[x:x + bw], left[x:x + bw] = int(rng.integers(int(0.2 * H), int(0.65 * H))), x
        x += bw + int(rng.integers(0, 60))
    yy, xx = np.arange(h1)[:, None], np.arange(w1)[None, :]
    M1 = yy >= top[None, :]
    win = M1 & ((xx - left) % 18 >= 5) & ((xx - left) % 18 < 14) & ((yy - top) % 26 >= 8) & ((yy - top) % 26 < 20)
    L1[win] = L1[win] * F32(0.35) + np.array([40, 55, 80], F32) * F32(0.65)
    L1 = q8(L1)
    h2, w2 = dims[2]
    L2 = photo(h2, w2, 1033, pal=[FOLIAGE, GRASS, BARK, SOIL], sat=1.2).copy()
    score = fbm(rng, h2, w2, 2.2) + F32(2.0) * (np.arange(h2, dtype=F32)[:, None] / h2 - F32(0.6))
    M2 = score > np.quantile(score[::3, ::3], 0.8)
    x = int(rng.integers(0, 200))
    while x < w2:
        pw = int(rng.integers(14, 30))
        M2[:, x:x + pw] = True
        L2[:, x:x + pw] = q8(np.array([70, 70, 75], F32) * (0.6 + 0.6 * np.sin(np.pi * (np.arange(pw) + 0.5) / pw))[:, None])
        x += pw + int(rng.integers(250, 600))
    for t in range(N):
        out = L0[vs[0][1] * t:vs[0][1] * t + H, vs[0][0] * t:vs[0][0] * t + W].copy()
        for L, M, (vx, vy) in ((L1, M1, vs[1]), (L2, M2, vs[2])):
            m = M[vy * t:vy * t + H, vx * t:vx * t + W]
            out[m] = L[vy * t:vy * t + H, vx * t:vx * t + W][m]
        yield out


@clip("zoom", 1280, 720, 30, "zoom-in 0.5%/frame (bilinear resampled)",
      "LOGOS: no zoom/sub-pel -> integer per-tile vectors leave residuals growing toward edges (0..3.2 px/frame); "
      "may fall to intra cost. x264/x265 approximate it with smoothly varying qpel MVs and should win. Nobody models zoom")
def g_zoom(W, H, N):
    S0 = 1.005 ** (N - 1)
    Wb, Hb = int(math.ceil(W * S0)) + 8, int(math.ceil(H * S0)) + 8
    Wb, Hb = Wb + (Wb - W) % 2, Hb + (Hb - H) % 2       # last frame is an exact 1:1 crop
    base = photo(Hb, Wb, 104).astype(F32)
    u, v = np.arange(W) + 0.5 - W / 2, np.arange(H) + 0.5 - H / 2
    for t in range(N):
        s = S0 / 1.005 ** t
        yield q8(resample_sep(base, Wb / 2 + u * s - 0.5, Hb / 2 + v * s - 0.5))


@clip("rotate", 1280, 720, 30, "rotation 0.3 deg/frame about the centre (bilinear)",
      "LOGOS: motion is 0 at the centre to 3.8 px/frame at corners, never integer, every direction -> falls toward "
      "intra away from the centre. x264/x265 per-block sub-pel MVs should win. Intra codecs unaffected")
def g_rotate(W, H, N):
    D = int(math.ceil(math.hypot(W, H))) + 8
    D += D % 2
    base = photo(D, D, 105).astype(F32)
    yy, xx = np.mgrid[0:H, 0:W].astype(F32)
    u, v = xx + F32(0.5 - W / 2), yy + F32(0.5 - H / 2)
    for t in range(N):
        a = math.radians(0.3 * t)
        c, s = F32(math.cos(a)), F32(math.sin(a))
        yield q8(bilinear(base, D / 2 + c * u - s * v - 0.5, D / 2 + s * u + c * v - 0.5))


@clip("fade", 1280, 720, 30, "global gain fade 1.0 -> 0.5 on a static image (rounded)",
      "LOGOS: no weighted prediction; temporal subtract leaves value-proportional residuals (~1.7%/frame of value), "
      "never a skip; should still beat intra codecs. x264/x265 weightp predicts each frame to +-1 and should win")
def g_fade(W, H, N):
    base = photo(H, W, 106).astype(F32)
    for t in range(N):
        yield q8(base * F32(1.0 - 0.5 * t / (N - 1)))


@clip("cuts_abab", 1280, 720, 60, "long-range repeats: 4 static scenes cut every 6 frames (A B C D A ...), "
      "one moving object/typing per scene",
      "A returning scene was last seen 19 frames earlier: beyond x264 veryslow's 16 refs and x265 slow's 4 (and "
      "scenecut makes cut frames I-frames) -> x264/x265 re-code it intra. LOGOS tile store re-finds unchanged grid tiles "
      "and should win clearly. Intra codecs pay full price every frame")
def g_cuts_abab(W, H, N):
    rng = np.random.default_rng(107)
    T = glyphs()
    A = photo(H, W, 1071)
    B = q8(desktop(H, W, 1072))
    C = cartoon(H, W, 1073)
    D = photo(H, W, 1074, gain=0.3, noise=2.5).astype(F32)
    ball = sprite("ball", 44, 44, (220, 50, 40))
    face = sprite("face", 70, 60, (250, 120, 160))
    ids, _ = T.lines(rng, 6, 40)
    ex, ey = 80, 470
    yy, xx = np.mgrid[0:H, 0:W].astype(F32)
    for t in range(N):
        s = (t // 6) % 4
        if s == 0:
            f = A.copy()
            paste(f, *ball, bounce(100, 3, t, 0, W - 44), bounce(300, 2, t, 0, H - 44))
        elif s == 1:
            f = B.copy()
            f[ey - 6:ey + 6 * 22 + 6, ex - 8:ex + 40 * 12 + 8] = 252
            k = 4 * t
            vis = np.where(np.arange(ids.size).reshape(ids.shape) < k, ids, 0)
            m = T.render(vis, 2)
            for r in range(6):
                put_mask(f, m[r * 18:(r + 1) * 18], ex, ey + r * 22, (25, 25, 30))
            if (t // 8) % 2 == 0 and k < ids.size:
                cy, cx = divmod(k, ids.shape[1])
                f[ey + cy * 22:ey + cy * 22 + 18, ex + cx * 12:ex + cx * 12 + 2] = 20
        elif s == 2:
            f = C.copy()
            paste(f, *face, bounce(900, -4, t, 0, W - 60), bounce(200, 1, t, 0, H - 70))
        else:
            gx, gy = bounce(200, 5, t, 0, W), bounce(500, -1, t, 0, H)
            f = q8(D + F32(140) * np.exp(-((xx - gx) ** 2 + (yy - gy) ** 2) / F32(2 * 30 ** 2))[..., None])
        yield f


@clip("grain_static", 1280, 720, 30, "static texture + fresh N(0,3) grain per channel per frame",
      "Temporal residual sigma 4.2 vs spatial error on noisy texture: inter barely helps, no skips. Residual entropy "
      "coding decides: FFV1 context coder should lead; LOGOS rANS/bit-length contexts and x265 close; x264 lossless "
      "CABAC, Huffman (UT/FFVHuff), QOI, PNG behind")
def g_grain_static(W, H, N):
    base = photo(H, W, 108).astype(F32)
    rng = np.random.default_rng(1081)
    for t in range(N):
        yield q8(base + rng.standard_normal((H, W, 3), dtype=F32) * F32(3))


@clip("noise", 1280, 720, 30, "uniform random bytes every frame (incompressible)",
      "Every codec should store ~100% of raw: >~0.5% expansion means no raw/stored fallback (LOGOS rANS, FFV1, x264 "
      "CABAC). Measures the speed floor (x264/x265 lossless are slowest here)")
def g_noise(W, H, N):
    rng = np.random.default_rng(109)
    for t in range(N):
        yield rng.integers(0, 256, (H, W, 3), dtype=np.uint8)


@clip("static", 1280, 720, 60, "one frame repeated (skip efficiency, decode ceiling)",
      "After frame 0 everything is skip: measures per-frame/per-tile skip overhead and decode speed ceiling. LOGOS and "
      "x264/x265 should cost ~1/60 of intra codecs; FFV1/UT/FFVHuff/QOI/PNG pay 60x")
def g_static(W, H, N):
    base = photo(H, W, 110)
    for t in range(N):
        yield base


@clip("text_scroll", 1280, 720, 60, "screen content: crisp glyph page scrolling 3 px/frame in a static UI",
      "Pane at a non-tile-aligned origin needs vector (0,-3) (not a multiple of 16: tile store useless); blinking "
      "cursor, moving scrollbar thumb and per-frame status digits are small updates; rest is skip. LOGOS vs x264 should "
      "be close (x264 partitions at pane edges); FFV1/UT far behind; QOI/PNG decent on flat text")
def g_text_scroll(W, H, N):
    rng = np.random.default_rng(111)
    T = glyphs()
    PX, PY, PW, PH = 238, 70, W - 16 - 238, H - 24 - 70
    ui = np.empty((H, W, 3), F32)
    ui[...] = (243, 243, 245)
    ui[:30] = np.linspace(58, 42, 30, dtype=F32)[:, None, None]
    ids, _ = T.lines(rng, 1, 30, ragged=False)
    put_mask(ui, T.render(ids, 2), W // 2 - 180, 6, (220, 220, 225))
    ui[30:70] = (236, 236, 238)
    ui[69] = (200, 200, 204)
    for i in range(6):
        ui[40:60, 8 + 28 * i:28 + 28 * i] = sprite("icon", 20, 20, OBJ[(5 * i + 2) % len(OBJ)])[0]
    ui[38:63, 300:720] = (175, 175, 180)
    ui[39:62, 301:719] = 255
    ids, _ = T.lines(rng, 1, 14, ragged=False)
    put_mask(ui, T.render(ids, 2), 308, 41, (150, 150, 155))
    cur_x = 308 + 12 * 14 + 2
    ui[70:H - 24, :237] = (246, 246, 248)
    ui[70:H - 24, 237] = (205, 205, 210)
    for i in range(27):
        y = 76 + 22 * i
        depth = int(rng.integers(0, 3))
        if i == 5:
            ui[y - 2:y + 20, :237] = (210, 225, 245)
        folder = rng.random() < 0.3
        ui[y + 2:y + 16, 10 + 14 * depth:24 + 14 * depth] = (230, 190, 80) if folder else (90, 140, 210)
        ids, _ = T.lines(rng, 1, 15 - depth)
        put_mask(ui, T.render(ids, 2), 30 + 14 * depth, y, (40, 40, 45))
    ui[H - 24:] = (0, 122, 204)
    ids, _ = T.lines(rng, 1, 40)
    put_mask(ui, T.render(ids, 2), 8, H - 21, (255, 255, 255))
    ui[PY:PY + PH, W - 16:] = (235, 235, 237)
    ui = q8(ui)
    # page: headings, paragraphs (some link-coloured words), code blocks, images
    PGH = PH + 3 * (N - 1) + 2
    pg = np.full((PGH + 200, PW, 3), 255, np.uint8)
    y, cols = 24, (PW - 80) // 12
    while y < PGH:
        r = rng.random()
        if r < 0.12:
            ids, _ = T.lines(rng, 1, cols // 2)
            m = T.render(ids, 3)
            m[:, 1:] |= m[:, :-1].copy()
            put_mask(pg, m, 40, y, (20, 50, 120))
            y += 27 + 16
        elif r < 0.27:
            n = int(rng.integers(3, 8))
            pg[y:y + n * 20 + 12, 40:PW - 40] = (225, 228, 232)
            pg[y + 1:y + n * 20 + 11, 41:PW - 41] = (246, 248, 250)
            ids, cid = T.lines(rng, n, cols - 8, colors=[0.55, 0.15, 0.15, 0.1, 0.05])
            m, cm = T.render(ids, 2), T.expand(cid, 2)
            for i in range(n):
                ind = 24 * int(rng.integers(0, 4))
                for k, c in enumerate([(36, 41, 46), (215, 58, 73), (0, 92, 197), (34, 134, 58), (111, 66, 193)]):
                    put_mask(pg, (m & (cm == k))[i * 18:(i + 1) * 18], 52 + ind, y + 6 + i * 20, c)
            y += n * 20 + 12 + 16
        elif r < 0.32:
            ih, iw = int(rng.integers(110, 170)), int(rng.integers(200, 340))
            pg[y:y + ih, 40:40 + iw] = photo(ih, iw, int(rng.integers(1 << 30)), text=False)
            y += ih + 16
        else:
            n = int(rng.integers(3, 9))
            ids, cid = T.lines(rng, n, cols, colors=[0.93, 0.07])
            m, cm = T.render(ids, 2), T.expand(cid, 2)
            for i in range(n):
                for k, c in enumerate([(24, 24, 28), (10, 90, 210)]):
                    put_mask(pg, (m & (cm == k))[i * 18:(i + 1) * 18], 40, y + i * 22, c)
            y += n * 22 + 14
    th = PH * PH // PGH
    for t in range(N):
        f = ui.copy()
        f[PY:PY + PH, PX:PX + PW] = pg[3 * t:3 * t + PH]
        ty = PY + round((PH - th) * 3 * t / max(1, PGH - PH))
        f[ty:ty + th, W - 13:W - 3] = (160, 160, 165)
        if (t // 15) % 2 == 0:
            f[41:59, cur_x:cur_x + 2] = 20
        put_mask(f, T.render(digits(1 + 3 * t // 22), 2), W - 160, H - 21, (255, 255, 255))
        put_mask(f, T.render(digits(1000 + 3 * t), 2), W - 100, H - 21, (255, 255, 255))
        yield f


@clip("sparse_hist", 1280, 720, 30, "sparse histogram: each channel uses exactly 220 of 256 codes (regular gaps)",
      "Scene -> limited-range YUV 4:4:4 (fresh noise) -> studio RGB -> full-range expand, pan 1 px/frame. Codecs that "
      "remap/pack used values gain; LOGOS without packing, FFV1, x264/x265, PNG, QOI waste code space on impossible "
      "residual values")
def g_sparse_hist(W, H, N):
    base = photo(H, W + N, 112, as_float=True) / F32(255)
    rng = np.random.default_rng(1121)
    Kr, Kb = 0.2126, 0.0722
    Kg = 1 - Kr - Kb
    for t in range(N):
        r, g, b = (base[:, t:t + W, i] for i in range(3))
        y = Kr * r + Kg * g + Kb * b
        Y = np.clip(np.floor(16 + 219 * y + rng.standard_normal((H, W), dtype=F32) + 0.5), 16, 235)
        Cb = np.clip(np.floor(128 + 224 * (b - y) / (2 * (1 - Kb)) + F32(0.6) * rng.standard_normal((H, W), dtype=F32) + 0.5), 16, 240)
        Cr = np.clip(np.floor(128 + 224 * (r - y) / (2 * (1 - Kr)) + F32(0.6) * rng.standard_normal((H, W), dtype=F32) + 0.5), 16, 240)
        yn, cbn, crn = (Y - 16) / 219, (Cb - 128) / 224, (Cr - 128) / 224
        R = yn + 2 * (1 - Kr) * crn
        B = yn + 2 * (1 - Kb) * cbn
        G = (yn - Kr * R - Kb * B) / Kg
        studio = np.clip(np.floor(16 + 219 * np.stack([R, G, B], -1) + 0.5), 16, 235)
        yield q8((studio - 16) * F32(255 / 219))


@clip("checker_dither", 1280, 720, 30, "limited palette + high-frequency patterns: screen-space Bayer / random dither "
      "(4 levels/channel) + 1-px checker/stripe objects", "Left: fixed 8x8 Bayer (top) and fixed white-noise (bottom) "
      "dither to 4 levels/channel of a field moving 2 px/frame -> only the zero vector "
      "predicts (sparse flips); right: 1-px checker/stripes/halftone objects moving 1-3 px/frame over a static 8x8 "
      "checker. MED/LEFT (LOGOS), median (FFV1/UT/FFVHuff) mispredict every pixel of 1-px patterns; PNG (LZ) and QOI "
      "(index) gain relatively; FFV1 contexts partly recover; inter fine on moved objects")
def g_checker_dither(W, H, N):
    rng = np.random.default_rng(113)
    b2 = np.array([[0, 2], [3, 1]])
    b8 = b2
    for _ in range(2):
        b8 = np.block([[4 * b8, 4 * b8 + 2], [4 * b8 + 3, 4 * b8 + 1]])
    Wl, vx, vy, L = W // 2, 2, 1, 4
    field = np.stack([fbm(rng, H + vy * N, Wl + vx * N, 2.3) for _ in range(3)], -1) * F32(0.25) + F32(0.5)
    thr = ((np.tile(b8, (H // 8 + 1, Wl // 8 + 1))[:H, :Wl] + 0.5) / 64)[..., None].astype(F32)
    thr[H // 2:] = rng.random((H - H // 2, Wl, 1), dtype=F32)
    Wr = W - Wl
    yy, xx = np.mgrid[0:H, 0:Wr]
    bg = np.where((((yy // 8) + (xx // 8)) % 2 == 0)[..., None], np.uint8(204), np.uint8(153)).repeat(3, 2)
    pats = [lambda y, x: (x + y) % 2, lambda y, x: ((x // 2) + (y // 2)) % 2, lambda y, x: x % 2,
            lambda y, x: (y // 2) % 2, lambda y, x: ((x + y) % 4 == 0) * 1, lambda y, x: (x + 2 * y) % 3,
            lambda y, x: (b8[y % 8, x % 8] < 64 * x / x.max()) * 1, lambda y, x: (rng.random(x.shape) < 0.5) * 1,
            lambda y, x: (b8[y % 8, x % 8] < 64 * np.hypot(x - x.mean(), y - y.mean()) / max(x.max(), y.max())) * 1]
    objs = []
    for i in range(12):
        oh, ow = int(rng.integers(60, 200)), int(rng.integers(60, 220))
        y, x = np.mgrid[0:oh, 0:ow]
        idx = pats[i % len(pats)](y, x).astype(np.int64)
        cols = rng.integers(0, 256, (3, 3)).astype(np.uint8)
        rgb = cols[idx % 3]
        m = np.ones((oh, ow), bool) if i % 2 else (((y - oh / 2) / (oh / 2)) ** 2 + ((x - ow / 2) / (ow / 2)) ** 2 <= 1)
        objs.append((rgb, m, int(rng.integers(0, Wr - ow)), int(rng.integers(0, H - oh)),
                     int(rng.choice([-3, -2, -1, 1, 2, 3])), int(rng.choice([-2, -1, 0, 1, 2]))))
    for t in range(N):
        f = field[vy * t:vy * t + H, vx * t:vx * t + Wl]
        left = np.clip(np.floor(f * (L - 1) + thr), 0, L - 1) * (255 / (L - 1))
        right = bg.copy()
        for rgb, m, x0, y0, ovx, ovy in objs:
            paste(right, rgb, m, bounce(x0, ovx, t, 0, Wr - m.shape[1]), bounce(y0, ovy, t, 0, H - m.shape[0]))
        yield np.concatenate([q8(left), right], 1)


@clip("hue_shift", 1280, 720, 30, "chroma-only change: hue rotated 1 deg/frame around constant luma, no motion",
      "All 3 channels change by small correlated amounts every frame. LOGOS temporal + R/B-from-G residuals should make "
      "it cheap; x264/x265 weightp (per-plane gain/offset) cannot express a hue rotation; FFV1/intra unaffected")
def g_hue_shift(W, H, N):
    base = photo(H, W, 114, sat=1.7, as_float=True)
    Kr, Kb = 0.2126, 0.0722
    Kg = 1 - Kr - Kb
    r, g, b = base[..., 0], base[..., 1], base[..., 2]
    y = Kr * r + Kg * g + Kb * b
    cb, cr = b - y, r - y
    for t in range(N):
        a = math.radians(1.0 * t)
        c, s = F32(math.cos(a)), F32(math.sin(a))
        cb2, cr2 = c * cb - s * cr, s * cb + c * cr
        R, B = y + cr2, y + cb2
        yield q8(np.stack([R, (y - Kr * R - Kb * B) / F32(Kg), B], -1))


@clip("odd_size", 1270, 714, 30, "non-multiple-of-16 size 1270x714 (79.4 x 44.6 tiles), pan (-3,-2)",
      "LOGOS/all: new content enters through partial right/bottom tiles, a sprite bounces into every edge, 2-px "
      "rulers on the last columns/rows change every frame: padding/edge-vector correctness (md5) first, then ratio; "
      "should rank like an ordinary pan")
def g_odd_size(W, H, N):
    base = photo(H + 2 * (N - 1), W + 3 * (N - 1), 115)
    spr = sprite("icon", 30, 44, (200, 60, 60))
    ca, cb = np.array([255, 255, 0], np.uint8), np.array([0, 0, 0], np.uint8)
    for t in range(N):
        f = base[2 * t:2 * t + H, 3 * t:3 * t + W].copy()
        paste(f, *spr, bounce(500, 61, t, 0, W - 44), bounce(300, 47, t, 0, H - 30))
        f[:, W - 2:] = np.where((((np.arange(H) + 5 * t) // 7) % 2 == 0)[:, None, None], ca, cb)
        f[H - 2:, :] = np.where((((np.arange(W) + 4 * t) // 7) % 2 == 0)[None, :, None], cb + 40, ca)
        yield f


@clip("tiny", 40, 24, 60, "minimum size 40x24 (2.5 x 1.5 tiles)",
      "Pan (1,1), small sprite, changing digit glyphs: per-frame/stream headers and partial-tile paths dominate; QOI/PNG/"
      "FFVHuff lowest fixed overhead, mkv + x264/x265/FFV1 headers may exceed the payload; LOGOS must not crash")
def g_tiny(W, H, N):
    base = photo(H + N, W + N, 116, text=False)
    spr = sprite("ball", 6, 6, (255, 220, 0))
    T = glyphs()
    for t in range(N):
        f = base[t:t + H, t:t + W].copy()
        paste(f, *spr, bounce(3, 2, t, 0, W - 6), bounce(10, 1, t, 0, H - 6))
        put_mask(f, T.render(digits(t % 100)), 1, 1, (255, 255, 255))
        yield f


@clip("uhd", 3840, 2160, 12, "4K path: slow integer pan (2,1), 12 frames (only with --big)",
      "Large buffers, row/tile counts and threading at 4K; ratios should resemble a 720p pan; watch memory and "
      "per-pixel throughput", big=True)
def g_uhd(W, H, N):
    base = photo(H + N - 1, W + 2 * (N - 1), 117)
    for t in range(N):
        yield base[t:t + H, 2 * t:2 * t + W]


@clip("sprites", 1280, 720, 60, "30 independent sprites (16..48 px, 10 designs, repeated) over a static background",
      "LOGOS: per-tile vectors for free sprites (1..14 px/frame, several beyond diamond range 8), tile-store/skip hits "
      "for 6 opaque grid-locked copies hopping 16 px every 4 frames; sprite edges cut 16x16 tiles. x264/x265 per-"
      "partition MVs should win on free sprites; LOGOS should beat intra codecs widely")
def g_sprites(W, H, N):
    rng = np.random.default_rng(118)
    bg = photo(H, W, 1181, sat=1.1)
    designs = [("ball", 24, 24, (220, 60, 50)), ("ball", 40, 40, (60, 120, 220)), ("gem", 32, 24, (80, 210, 120)),
               ("star", 48, 48, (240, 200, 40)), ("ship", 32, 28, (200, 200, 210)), ("ring", 20, 20, (250, 160, 40)),
               ("ball", 16, 16, (240, 240, 240)), ("gem", 44, 36, (190, 70, 200)),
               ("crate", 32, 32, (150, 110, 60)), ("icon", 16, 16, (50, 140, 200))]
    spr = [sprite(*d) for d in designs]
    vel = [(1, 0), (0, 1), (2, 1), (-1, 2), (3, -2), (-2, -1), (4, 0), (0, -3), (1, 1), (-3, 1), (2, -2), (-4, 3),
           (5, 2), (-6, -1), (7, -4), (-8, 3), (9, 0), (-10, 5), (12, -6), (-14, 2), (2, 0), (-1, -1), (3, 3), (0, 2)]
    free = []
    for i, (vx, vy) in enumerate(vel):
        rgb, m = spr[i % 8]
        free.append((rgb, m, int(rng.integers(0, W - m.shape[1])), int(rng.integers(0, H - m.shape[0])), vx, vy))
    locked = []
    for i in range(6):
        rgb, m = spr[8 + i % 2]
        dx, dy = [(1, 0), (-1, 0), (0, 1), (0, -1)][i % 4]
        hx, hy = (W - m.shape[1]) // 16 * 16, (H - m.shape[0]) // 16 * 16
        locked.append((rgb, m, 16 * int(rng.integers(0, hx // 16)), 16 * int(rng.integers(0, hy // 16)), dx, dy, hx, hy))
    for t in range(N):
        f = bg.copy()
        for rgb, m, x0, y0, vx, vy in free:
            paste(f, rgb, m, bounce(x0, vx, t, 0, W - m.shape[1]), bounce(y0, vy, t, 0, H - m.shape[0]))
        for rgb, m, x0, y0, dx, dy, hx, hy in locked:
            k = t // 4
            paste(f, rgb, m, bounce(x0, 16 * dx, k, 0, hx), bounce(y0, 16 * dy, k, 0, hy))
        yield f


@clip("water", 640, 360, 60, "no block motion: dispersive wave field + glints + fresh sensor noise (FFV1 should win)",
      "Every spatial frequency drifts at its own speed: temporal prediction loses to spatial at fine scales, all codecs "
      "code natural texture intra-like. FFV1's context-adaptive range coder should beat LOGOS MED+rANS, UT/FFVHuff "
      "Huffman and H.264/HEVC lossless intra; x264/x265 also burn time on useless inter search")
def g_water(W, H, N):
    rng = np.random.default_rng(119)
    fy, fx = np.fft.fftfreq(H)[:, None], np.fft.fftfreq(W)[None, :]
    k = np.hypot(fx, fy)
    k[0, 0] = 1.0
    amp = k ** -1.4 * (0.55 + 0.45 * np.cos(np.arctan2(fy, fx) - 0.5) ** 2)
    amp[0, 0] = 0
    spec = amp * np.exp(2j * np.pi * rng.random((H, W)))
    omega = 2 * np.pi * (0.42 * np.sqrt(k) + 0.6 * fx + 0.2 * fy)
    deep, shallow = np.array([14, 52, 70], F32), np.array([52, 128, 140], F32)
    sc = None
    for t in range(N):
        h = np.fft.ifft2(spec * np.exp(-1j * omega * t)).real
        sc = sc or 1.0 / h.std()
        h = (h * sc).astype(F32)
        gx, gy = np.roll(h, -1, 1) - np.roll(h, 1, 1), np.roll(h, -1, 0) - np.roll(h, 1, 0)
        gs = sc_g = None
        glint = np.clip((F32(0.8) * gx + F32(0.5) * gy) * F32(4) - F32(1.0), 0, 1) ** 2
        depth = 1 / (1 + np.exp(F32(-1.3) * h))
        img = deep + (shallow - deep) * depth[..., None] + F32(12) * h[..., None] + F32(170) * glint[..., None]
        yield q8(img + rng.standard_normal(img.shape, dtype=F32) * F32(1.2))


@clip("gray_grain", 640, 360, 60, "R=G=B monochrome film: pan 1 px/frame + fresh mono grain sigma 2.5 "
      "(x264/x265 should look bad)", "libx264rgb, x265 gbrp and PNG code three identical planes independently "
      "(~3x one plane); FFV1 (RCT), UT Video (G,B-G,R-G), FFVHuff (decorrelate), QOI (LUMA op) and LOGOS (R/B-from-G) "
      "make R and B nearly free and should all beat x264/x265")
def g_gray_grain(W, H, N):
    base = photo(H, W + N, 120, sat=0.0, as_float=True).mean(axis=2)
    rng = np.random.default_rng(1201)
    for t in range(N):
        v = q8(base[:, t:t + W] + rng.standard_normal((H, W), dtype=F32) * F32(2.5))
        yield np.repeat(v[..., None], 3, axis=2)


@clip("fence_pan", 640, 360, 60, "motion boundaries + disocclusion: background (-3,0), fence posts/rails (-22,0)",
      "Exactly 2 global vectors, but each post's trailing edge uncovers ~19 px of background per frame that was visible "
      "a few frames earlier (or later) at a non-tile-aligned shift, and post edges cut tiles. LOGOS (single ref, "
      "16x16 tiles) pays intra on ~15% of each frame; x264/x265 (small partitions, multi-ref, B-frames) should win")
def g_fence_pan(W, H, N):
    rng = np.random.default_rng(121)
    vb, vf = 3, 22
    bg = photo(H, W + vb * (N - 1), 1211)
    fw = W + vf * (N - 1)
    fg = photo(H, fw, 1212, pal=[BARK, SOIL, CONCRETE, SAND]).astype(F32)
    M = np.zeros((H, fw), bool)
    prof = np.ones(fw, F32)
    x = int(rng.integers(0, 60))
    while x < fw:
        pw = int(rng.integers(22, 58))
        M[:, x:x + pw] = True
        prof[x:x + pw] = 0.65 + 0.5 * np.sin(np.pi * (np.arange(len(prof[x:x + pw])) + 0.5) / pw)
        x += pw + int(rng.integers(40, 150))
    M[28:44] = True
    M[H - 70:H - 56] = True
    fg = q8(fg * prof[None, :, None])
    for t in range(N):
        f = bg[:, vb * t:vb * t + W].copy()
        m = M[:, vf * t:vf * t + W]
        f[m] = fg[:, vf * t:vf * t + W][m]
        yield f


@clip("shake", 640, 360, 60, "random global jumps (game camera shake, up to +-24 px) + static HUD",
      "Relative vectors up to ~48 px in a new direction every frame during two bursts, slow 1 px/frame pan otherwise; "
      "HUD = vector 0: exactly 2 global vectors per frame. LOGOS should match/beat x264/x265 (MV predictors wrong "
      "every frame) unless its global search assumes smooth motion; edges re-exposed by jumps favour multi-ref")
def g_shake(W, H, N):
    rng = np.random.default_rng(122)
    A = 24
    world = photo(H + 2 * A + 2, W + 2 * A + N + 2, 1221)
    T = glyphs()
    hud = np.zeros((H, W, 3), np.uint8)
    hm = np.zeros((H, W), bool)
    hud[10:24, 10:172], hm[10:24, 10:172] = 20, True
    hud[12:22, 12:120] = (200, 40, 40)
    hud[12:22, 120:170] = (60, 20, 20)
    hud[10:110, W - 110:W - 10], hm[10:110, W - 110:W - 10] = cartoon(100, 100, 1222), True
    hud[H - 48:H - 10, W - 150:W - 10], hm[H - 48:H - 10, W - 150:W - 10] = 25, True
    put_mask(hud, T.render(digits(120), 3), W - 140, H - 42, (240, 220, 120))
    rgb, m = sprite("icon", 32, 32, (90, 160, 90))
    hud[H - 42:H - 10, 10:42], hm[H - 42:H - 10, 10:42] = rgb, True
    hud[H // 2, W // 2 - 10:W // 2 + 11] = hud[H // 2 - 10:H // 2 + 11, W // 2] = 255
    hm[H // 2, W // 2 - 10:W // 2 + 11] = hm[H // 2 - 10:H // 2 + 11, W // 2] = True
    for t in range(N):
        amp = 0
        for s0, s1 in ((8, 26), (36, 54)):
            if s0 <= t < s1:
                amp = round(A * (1 - (t - s0) / (s1 - s0)))
        jx, jy = (int(j) for j in rng.integers(-amp, amp + 1, 2))
        f = world[A + jy:A + jy + H, A + t + jx:A + t + jx + W].copy()
        f[hm] = hud[hm]
        yield f


@clip("grain_pan_fast", 640, 368, 30, "fast pan (-130,+5) px/frame of a grainy texture (grain moves with content)",
      "LOGOS: global vector far outside diamond range with a component not a multiple of 4; phase-correlation "
      "refinement on flat/noisy SAD can random-walk and miss -> P frames at ~1.0 ratio instead of ~100 (exact copy "
      "exists for 80% of each frame). x264/x265: beyond merange, multi-ref does not help; intra codecs flat")
def g_grain_pan_fast(W, H, N):
    vx, vy = 130, 5
    base = photo(H + vy * (N - 1), W + vx * (N - 1), 123, noise=6.0).astype(F32)
    rng = np.random.default_rng(1231)
    base = q8(base + rng.standard_normal(base.shape, dtype=F32) * F32(5))
    for t in range(N):
        x = vx * (N - 1 - t)               # content moves right by 130 and up by 5 per frame
        yield base[vy * t:vy * t + H, x:x + W]


@clip("two_fast_layers", 640, 368, 30, "slow background (-2,-1) + mid layer +150 px/frame + bottom ticker -170 px/frame",
      "LOGOS: two very fast global vectors of opposite sign plus a slow third (the background needs per-tile search or "
      "loses); the ticker band (y 320..360, not tile aligned) is a thin layer. x264/x265: 150-170 px is far beyond "
      "block search ranges unless predictors carry it; intra codecs flat")
def g_two_fast_layers(W, H, N):
    rng = np.random.default_rng(124)
    T = glyphs()
    bg = photo(H + N, W + 2 * N, 1241)
    mw = W + 150 * (N - 1)
    mid = photo(150, mw, 1242, pal=[BRICK, CONCRETE, ASPHALT, WALL]).copy()   # a passing train
    mid[:, ::96][:, :] = 30
    for x in range(0, mw, 96):
        mid[20:70, x + 12:x + 84] = (70, 90, 110)
    tw = W + 170 * (N - 1)
    tick = np.empty((40, tw, 3), np.uint8)
    tick[...] = (150, 20, 30)
    ids, _ = T.lines(rng, 1, tw // 12 - 2, ragged=False)
    put_mask(tick, T.render(ids, 2)[:, :tw - 12], 6, 11, (255, 255, 255))
    for t in range(N):
        f = bg[t:t + H, 2 * t:2 * t + W].copy()
        xm = 150 * (N - 1 - t)
        f[110:260] = mid[:, xm:xm + W]
        f[320:360] = tick[:, 170 * t:170 * t + W]
        yield f


@clip("desktop_idle", 1280, 720, 60, "near-static desktop: only a blinking text cursor (every 15 frames) and a clock",
      "Per-frame byte floor: almost every frame is all-skip except a 2x18 px cursor toggle; LOGOS should approach "
      "a few bytes/frame (a ~1.4 KB/frame floor means per-tile skip flags are not run-length/entropy coded); x264/x265 "
      "P-skip MBs cost ~nothing; intra codecs pay a full frame each time")
def g_desktop_idle(W, H, N):
    base = q8(desktop(H, W, 125))
    T = glyphs()
    cx, cy = int(0.04 * W) + 12 + 6 * 31, int(0.05 * H) + 36
    for t in range(N):
        f = base.copy()
        if (t // 15) % 2 == 0:
            f[cy:cy + 9, cx:cx + 1] = 10
        if t >= 40:
            f[H - 26:H - 8, W - 70:W - 8] = (30, 32, 38)
            put_mask(f, T.render(digits(1043), 2), W - 70, H - 26, (230, 230, 230))
        yield f


# ------------------------------------------------------------------------------------------------------------- main

def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("outdir", nargs="?")
    ap.add_argument("--only", default="", help="comma-separated clip names")
    ap.add_argument("--big", action="store_true", help="also write the 4K clip (uhd, 299 MB)")
    ap.add_argument("--list", action="store_true")
    a = ap.parse_args()
    if a.list or not a.outdir:
        for c in CLIPS:
            print(f"{c['name']:15s} {c['w']}x{c['h']}x{c['frames']}  {c['mechanism']}")
        return
    want = set(filter(None, a.only.split(",")))
    unknown = want - {c["name"] for c in CLIPS}
    if unknown:
        sys.exit(f"unknown clip(s): {', '.join(sorted(unknown))}")
    os.makedirs(a.outdir, exist_ok=True)
    for c in CLIPS:
        if (want and c["name"] not in want) or (not want and c["big"] and not a.big):
            continue
        W, H, N = c["w"], c["h"], c["frames"]
        path = os.path.join(a.outdir, c["name"] + ".rgb")
        md5, n, t0 = hashlib.md5(), 0, time.time()
        with open(path + ".part", "wb") as f:
            for fr in c["gen"](W, H, N):
                assert fr.shape == (H, W, 3) and fr.dtype == np.uint8, (c["name"], fr.shape, fr.dtype)
                b = np.ascontiguousarray(fr).tobytes()
                f.write(b)
                md5.update(b)
                n += 1
        size = os.path.getsize(path + ".part")
        assert n == N and size == W * H * 3 * N, (c["name"], n, size)
        os.replace(path + ".part", path)
        print(f"{md5.hexdigest()}  {c['name']}.rgb  {W}x{H}x{N}  {size} B  {time.time() - t0:.1f}s", flush=True)
    rows = [c for c in CLIPS if os.path.exists(os.path.join(a.outdir, c["name"] + ".rgb")) and
            os.path.getsize(os.path.join(a.outdir, c["name"] + ".rgb")) == c["w"] * c["h"] * 3 * c["frames"]]
    with open(os.path.join(a.outdir, "manifest.csv"), "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["name", "W", "H", "frames", "mechanism", "targets"])
        for c in rows:
            w.writerow([c["name"], c["w"], c["h"], c["frames"], c["mechanism"], c["targets"]])
    print(f"manifest: {len(rows)} clips, {sum(c['w'] * c['h'] * 3 * c['frames'] for c in rows)} B")


if __name__ == "__main__":
    main()
