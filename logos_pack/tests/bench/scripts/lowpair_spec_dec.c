#define _POSIX_C_SOURCE 200809L
/* Spec §74 addendum: adaptive decoder with speculative next context (same format, identical output) vs as built. Build with -I logos_pack/src -I logos_pack/include.
   optimized adaptive decoder (same format): must reproduce lowpair_decode exactly. Usage: odec W H y4m plane frames */
#include "lowpair.c"   /* build with -I logos_pack/src -I logos_pack/include */
#include <stdio.h>
#include <time.h>
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static uint16_t *RU, *RC, *H4;   /* up row (10-bit), current row, hi << 2 */
static void plane_fast(lowpair *s, const uint8_t *hi, uint8_t *lo, int flags, int key, rcd *d) {
    const uint32_t w = s->w, h = s->h, tw = s->tw; tables *T = &s->tb;
    if (flags) for (uint32_t ty = 0; ty < s->th; ty++) for (uint32_t tx = 0; tx < tw; tx++) {
        uint8_t *f = &s->tf[ty * tw + tx]; if (!*f) continue;
        tab2 *c = &T->flag[tx ? s->tf[ty * tw + tx - 1] : 0]; const int b = rcd_get2(d, c); upd2(c, b); *f = (uint8_t)(1 + b); }
    const int usep = !key && s->has_prev;
    static uint8_t zero[1 << 16];
    for (uint32_t y = 0; y < h; y++) {
        const size_t o = (size_t)y * w; const uint8_t *hr = hi + o, *pl = usep ? s->prev_lo + o : zero; uint8_t *lr = lo + o;
        const uint8_t *tk = s->tk + (size_t)(y / TS) * tw, *tf = s->tf + (size_t)(y / TS) * tw;
        for (uint32_t x = 0; x < w; x++) H4[x] = (uint16_t)(hr[x] << 2);
        int a = 0;   /* left value */
        for (uint32_t tx = 0; tx < tw; tx++) {
            const uint32_t x0 = tx * TS, x1 = x0 + TS < w ? x0 + TS : w;
            if (flags && tf[tx] == 2) { for (uint32_t x = x0; x < x1; x++) { lr[x] = s->prev_lo[o + x]; RC[x] = (uint16_t)(H4[x] | lr[x]); } a = RC[x1 - 1]; continue; }
            const int k = tk[tx]; tab4 *F = &T->fine[k * 32], *Cc = &T->coarse[(k >> 3) * 32];
            uint32_t x = x0;
            if (y == 0 || x == 0) {   /* border samples: generic predictor */
                for (; x < x1 && (y == 0 || x == 0); x++) {
                    int p; if (!y) p = x ? a : 0; else p = RU[0];
                    int r = p - H4[x] + 2; r = r < 0 ? 0 : r > 7 ? 7 : r; const int i = pl[x] * 8 + r;
                    const tab4 m = tot4(F[i]) >= FINE_MIN ? F[i] : Cc[i]; const int sy = rcd_get4(d, m);
                    upd4(&F[i], sy); upd4(&Cc[i], sy); lr[x] = (uint8_t)sy; a = H4[x] | sy; RC[x] = (uint16_t)a; }
            }
            int c = x ? RU[x - 1] : 0;
            for (; x < x1; x++) {
                const int b = RU[x];
                const int mx = a > b ? a : b, mn = a < b ? a : b, g = a + b - c, t = g < mx ? g : mx, p = t > mn ? t : mn;
                int r = p - H4[x] + 2; r = r < 0 ? 0 : r > 7 ? 7 : r; const int i = pl[x] * 8 + r;
                const tab4 m = tot4(F[i]) >= FINE_MIN ? F[i] : Cc[i]; const int sy = rcd_get4(d, m);
                upd4(&F[i], sy); upd4(&Cc[i], sy); lr[x] = (uint8_t)sy; a = H4[x] | sy; RC[x] = (uint16_t)a; c = b;
            }
        }
        uint16_t *t = RU; RU = RC; RC = t;
    }
}


static inline int rcd_get4b(rcd *d, tab4 c, uint32_t t) { /* same result as rcd_get4; bounds by selects, total given */
    const uint32_t r = rdiv(d->rc, d->range, t);
    const uint32_t c1 = r * e4(c, 0), c2 = c1 + r * e4(c, 1), c3 = c2 + r * e4(c, 2), c4 = c2 + r * e4(c, 2) + r * e4(c, 3);
    const uint32_t v = d->code; const int g1 = v >= c1, g2 = v >= c2, g3 = v >= c3;
    uint32_t lo = g1 ? c1 : 0; lo = g2 ? c2 : lo; lo = g3 ? c3 : lo;
    uint32_t hi = g3 ? c4 : c3; hi = g2 ? hi : c2; hi = g1 ? hi : c1;
    d->code = v - lo; d->range = hi - lo; rcd_norm(d);
    return g1 + g2 + g3;
}
/* speculative next context: while sample x decodes, the relative state of x+1 is computed for all 4 values of x's low
   pair (left neighbour = H4[x] | s) and packed 4 bits per candidate; after the decode, r = (R >> 4 s) & 7. */
static uint16_t *FI, *CI;
static inline int medi(int a, int b, int c) { const int mx = a > b ? a : b, mn = a < b ? a : b, g = a + b - c, t = g < mx ? g : mx; return t > mn ? t : mn; }
static inline int clamp7(int r) { return r < 0 ? 0 : r > 7 ? 7 : r; }
static void plane_spec(lowpair *s, const uint8_t *hi, uint8_t *lo, int key, rcd *d) {   /* no copy flags */
    const uint32_t w = s->w, h = s->h, tw = s->tw; tables *T = &s->tb;
    const int usep = !key && s->has_prev; static uint8_t zero[1 << 16];
    for (uint32_t y = 0; y < h; y++) {
        const size_t o = (size_t)y * w; const uint8_t *hr = hi + o, *pl = usep ? s->prev_lo + o : zero; uint8_t *lr = lo + o;
        const uint8_t *tk = s->tk + (size_t)(y / TS) * tw;
        for (uint32_t x = 0; x < w; x++) { H4[x] = (uint16_t)(hr[x] << 2); const int k = tk[x / TS]; FI[x] = (uint16_t)(k * 32 + pl[x] * 8); CI[x] = (uint16_t)((k >> 3) * 32 + pl[x] * 8); }
        if (y == 0) { int a = 0;
            for (uint32_t x = 0; x < w; x++) { const int p = x ? a : 0; const int r = clamp7(p - H4[x] + 2);
                tab4 *cf = &T->fine[FI[x] + r], *cc = &T->coarse[CI[x] + r]; const tab4 m = tot4(*cf) >= FINE_MIN ? *cf : *cc;
                const int sy = rcd_get4(d, m); upd4(cf, sy); upd4(cc, sy); lr[x] = (uint8_t)sy; a = H4[x] | sy; RC[x] = (uint16_t)a; }
        } else {
            int r = clamp7(RU[0] - H4[0] + 2);
            for (uint32_t x = 0; x < w; x++) {
                uint32_t R = 0;
                if (x + 1 < w) { const int b = RU[x + 1], c = RU[x], hn = H4[x + 1] - 2, h0 = H4[x];
                    R = (uint32_t)clamp7(medi(h0, b, c) - hn) | (uint32_t)clamp7(medi(h0 | 1, b, c) - hn) << 4
                      | (uint32_t)clamp7(medi(h0 | 2, b, c) - hn) << 8 | (uint32_t)clamp7(medi(h0 | 3, b, c) - hn) << 12; }
                tab4 *cf = &T->fine[FI[x] + r], *cc = &T->coarse[CI[x] + r]; const tab4 vf = *cf, vc = *cc; const uint32_t tf = tot4(vf), tc = tot4(vc);
                const int uf = tf >= FINE_MIN; const int sy = rcd_get4(d, uf ? vf : vc); upd4(cf, sy); upd4(cc, sy); lr[x] = (uint8_t)sy; RC[x] = (uint16_t)(H4[x] | sy);
                r = (int)(R >> 4 * sy) & 7;
            }
        }
        uint16_t *t = RU; RU = RC; RC = t;
    }
}
static size_t dec_spec(lowpair *s, const uint8_t *hi, const uint8_t *in, size_t len, int key, uint8_t *lo) {
    const size_t n = (size_t)s->w * s->h; if (len < 5) return 0;
    const int mode = in[0]; const size_t pb = get32(in + 1); if (pb > len - 5 || (mode & ~5)) return 0;
    if (key) lowpair_reset(s); else if (!s->has_prev) return 0;
    if ((mode & 3) == 1) { for (size_t i = 0; i < n; i++) lo[i] = (uint8_t)(in[5 + i / 4] >> 2 * (i & 3) & 3); }
    else { activity(s, hi); const int elig = eligible(s, hi, key); if ((mode & 4) && !elig) return 0;
        rcd d; rcd_init(&d, in + 5, pb, s->recip);
        if (mode & 4) plane_fast(s, hi, lo, 1, key, &d); else plane_spec(s, hi, lo, key, &d);
        if (d.over) return 0; }
    remember(s, hi, lo); return 5 + pb;
}
static size_t dec_fast(lowpair *s, const uint8_t *hi, const uint8_t *in, size_t len, int key, uint8_t *lo) {
    const size_t n = (size_t)s->w * s->h; if (len < 5) return 0;
    const int mode = in[0]; const size_t pb = get32(in + 1); if (pb > len - 5 || (mode & ~5)) return 0;
    if (key) lowpair_reset(s); else if (!s->has_prev) return 0;
    if ((mode & 3) == 1) { for (size_t i = 0; i < n; i++) lo[i] = (uint8_t)(in[5 + i / 4] >> 2 * (i & 3) & 3); }
    else { activity(s, hi); const int elig = eligible(s, hi, key); if ((mode & 4) && !elig) return 0;
        rcd d; rcd_init(&d, in + 5, pb, s->recip); plane_fast(s, hi, lo, (mode & 4) != 0, key, &d); if (d.over) return 0; }
    remember(s, hi, lo); return 5 + pb;
}
int main(int argc, char **argv) {
    const uint32_t W = atoi(argv[1]), H = atoi(argv[2]); const int P = atoi(argv[4]), NFR = atoi(argv[5]); const size_t n = (size_t)W * H;
    FILE *f = fopen(argv[3], "rb"); char line[256]; if (!fgets(line, sizeof line, f)) return 1; uint16_t *buf = malloc(n * 6);
    RU = malloc(W * 2); RC = malloc(W * 2); H4 = malloc(W * 2); FI = malloc(W * 2); CI = malloc(W * 2);
    uint8_t *hi = malloc(n), *lo = malloc(n), *d1 = malloc(n), *d2 = malloc(n), *ab = malloc(lowpair_cap(W, H));
    lowpair *A = lowpair_create(W, H), *B = lowpair_create(W, H), *Cf = lowpair_create(W, H); double t1 = 0, t2 = 0, ta1 = 0;
    for (int t = 0; t < NFR; t++) {
        if (!fgets(line, sizeof line, f) || fread(buf, 2, n * 3, f) != n * 3) return 1;
        for (size_t i = 0; i < n; i++) { const uint16_t v = buf[P * n + i]; hi[i] = (uint8_t)(v >> 2); lo[i] = v & 3; }
        const int key = t == 0; const size_t L = lowpair_encode(A, hi, lo, key, ab);
        double t0 = now(); if (lowpair_decode(B, hi, ab, L, key, d1) != L) return 1; t1 += now() - t0;
        t0 = now(); activity(B, hi); ta1 += now() - t0;
        t0 = now(); if (dec_spec(Cf, hi, ab, L, key, d2) != L) { fprintf(stderr, "fast fail\n"); return 1; } t2 += now() - t0;
        if (memcmp(d1, lo, n) || memcmp(d2, lo, n)) { fprintf(stderr, "mismatch frame %d\n", t); return 1; }
    }
    printf("{\"file\":\"%s\",\"plane\":%d,\"decode_ns\":%.2f,\"spec_ns\":%.2f,\"activity_ns\":%.2f,\"identical\":true}\n", argv[3], P, 1e9 * t1 / (n * NFR), 1e9 * t2 / (n * NFR), 1e9 * ta1 / (n * NFR));
    return 0;
}
