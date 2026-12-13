import numpy as np, struct, sys, json
def hdr(f):
    b = open(f, 'rb').read(64)
    w, h = struct.unpack_from('<II', b, 12)
    return dict(w=w, h=h, layout=b[48], csx=b[49], csy=b[50], matrix=b[51], primaries=b[52], transfer=b[53], range=b[54], cloc=b[55])
def params(H):
    m = H['matrix']
    if m in (0, 2, 3, 8) or m > 10: m = 1 if H['h'] >= 720 else 6
    kr, kb = {1: (.2126, .0722), 4: (.30, .11), 5: (.299, .114), 6: (.299, .114), 7: (.212, .087), 9: (.2627, .0593), 10: (.2627, .0593)}.get(m, (.299, .114))
    full = H['range'] == 1 or (H['range'] == 2 and H['layout'] == 3)   # unknown-range gray: full (as ffmpeg)
    site = {0: 'lc', 1: 'lc', 2: 'cc', 3: 'lt', 4: 'ct', 5: 'lb', 6: 'cb'}.get(H['cloc'], 'lc')
    def off(k, s): return 0 if s == 1 or k == 'c' else (-0.5 + 0.5 / s if k == 'b' else 0.5 - 0.5 / s)
    sx, sy = 1 << H['csx'], 1 << H['csy']
    return dict(kr=kr, kb=kb, full=full, sx=sx, sy=sy, ox=off(site[0], sx), oy=off(site[1], sy) if site[1] != 't' else off('l', sy))
def planes(H, raw, n):
    w, h = H['w'], H['h']
    if H['layout'] == 0:
        fb = w * h * 3; return np.frombuffer(raw, np.uint8, fb, n * fb).reshape(h, w, 3), None, None
    cw, ch = (-(-w // (1 << H['csx'])), -(-h // (1 << H['csy']))) if H['layout'] == 2 else (w, h)
    if H['layout'] == 3: cw = ch = 0
    fb = w * h + 2 * cw * ch; o = n * fb
    Y = np.frombuffer(raw, np.uint8, w * h, o).reshape(h, w)
    if not cw: return Y, None, None
    U = np.frombuffer(raw, np.uint8, cw * ch, o + w * h).reshape(ch, cw); V = np.frombuffer(raw, np.uint8, cw * ch, o + w * h + cw * ch).reshape(ch, cw)
    return Y, U, V
def to_rgb(H, raw, n, nearest=False):
    Y, U, V = planes(H, raw, n)
    if H['layout'] == 0: return Y.copy()
    P = params(H); w, h = H['w'], H['h']; f = P['full']
    yo, ys, cs = (0, 1, 1) if f else (16 / 255, 255 / 219, 255 / 224)
    y = (Y / 255.0 - yo) * ys
    if U is None: u = v = np.zeros_like(y)
    else:
        ch, cw = U.shape
        X = np.arange(w) + 0.5; R = np.arange(h) + 0.5
        if nearest:
            xi = np.minimum(np.arange(w) >> H['csx'], cw - 1); yi = np.minimum(np.arange(h) >> H['csy'], ch - 1)
            g = lambda C: C[np.ix_(yi, xi)] / 255.0
        else:
            cx = X / P['sx'] + P['ox'] - 0.5; cy = R / P['sy'] + P['oy'] - 0.5
            ix = np.floor(cx); fx = cx - ix; iy = np.floor(cy); fy = cy - iy
            x0 = np.clip(ix, 0, cw - 1).astype(int); x1 = np.clip(ix + 1, 0, cw - 1).astype(int)
            y0 = np.clip(iy, 0, ch - 1).astype(int); y1 = np.clip(iy + 1, 0, ch - 1).astype(int)
            def g(C):
                C = C / 255.0
                top = C[np.ix_(y0, x0)] * (1 - fx) + C[np.ix_(y0, x1)] * fx; bot = C[np.ix_(y1, x0)] * (1 - fx) + C[np.ix_(y1, x1)] * fx
                return top * (1 - fy)[:, None] + bot * fy[:, None]
        u = (g(U) - 128 / 255) * cs; v = (g(V) - 128 / 255) * cs
    kr, kb = P['kr'], P['kb']; kg = 1 - kr - kb
    rgb = np.stack([y + 2 * (1 - kr) * v, y - 2 * kb * (1 - kb) / kg * u - 2 * kr * (1 - kr) / kg * v, y + 2 * (1 - kb) * u], -1)
    return np.clip(np.floor(np.clip(rgb, 0, 1) * 255 + 0.5), 0, 255).astype(np.uint8)
