#define _POSIX_C_SOURCE 200809L
/* microbench: static-table range decoding of the low pair vs the adaptive decoder, one plane, same contexts.
   Static: per fine context a resolved 12-bit table (fine if >= 64 samples, else its coarse table), r = range >> 12.
   Usage: sdec W H y4m plane frames */
#include "lowpair.c"   /* build with -I logos_pack/src -I logos_pack/include */
#include <stdio.h>
#include <time.h>
#include <math.h>
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
typedef struct { uint16_t c[4]; } cum4;   /* c[s] = cumulative below s; freq(s) = c[s+1]-c[s], c[4] implicit 4096 */
static cum4 TB[NF];
static void build(const uint32_t (*f)[4]) {
    static double cc[NC][4]; memset(cc, 0, sizeof cc);
    for (int i = 0; i < NF; i++) { uint32_t n = f[i][0] + f[i][1] + f[i][2] + f[i][3]; if (n < 64) { const int c = ((i / 32 >> 3) * 4 + ((i / 8) & 3)) * 8 + (i & 7); for (int s = 0; s < 4; s++) cc[c][s] += f[i][s]; } }
    for (int i = 0; i < NF; i++) {
        double t[4]; uint32_t n = f[i][0] + f[i][1] + f[i][2] + f[i][3];
        if (n >= 64) for (int s = 0; s < 4; s++) t[s] = f[i][s]; else { const int c = ((i / 32 >> 3) * 4 + ((i / 8) & 3)) * 8 + (i & 7); for (int s = 0; s < 4; s++) t[s] = cc[c][s]; }
        double m = t[0] + t[1] + t[2] + t[3]; int q[4], sum = 0, mx = 0;
        for (int s = 0; s < 4; s++) { q[s] = m > 0 ? (int)floor(t[s] * 4096 / m + .5) : 1024; if (q[s] < 1) q[s] = 1; sum += q[s]; if (q[s] > q[mx]) mx = s; }
        q[mx] += 4096 - sum; TB[i].c[0] = 0; for (int s = 1; s < 4; s++) TB[i].c[s] = (uint16_t)(TB[i].c[s - 1] + q[s - 1]);
    }
}
static inline int ctxi(const uint8_t *hr, const uint8_t *hu, const uint8_t *lr, const uint8_t *lu, const uint8_t *pl, const uint8_t *tk, uint32_t x, uint32_t y) {
    int p; if (!y) p = x ? (hr[x - 1] << 2 | lr[x - 1]) : 0; else if (!x) p = hu[0] << 2 | lu[0];
    else p = med(hr[x - 1] << 2 | lr[x - 1], hu[x] << 2 | lu[x], hu[x - 1] << 2 | lu[x - 1]);
    int r = p - (hr[x] << 2) + 2; r = r < 0 ? 0 : r > 7 ? 7 : r;
    return (tk[x / TS] * 4 + (pl ? pl[x] : 0)) * 8 + r;
}

static double tk_[4];
static inline int step(rcd *d, const cum4 *c) {
    const uint32_t r = d->range >> 12, b1 = r * c->c[1], b2 = r * c->c[2], b3 = r * c->c[3];
    const int s = (d->code >= b1) + (d->code >= b2) + (d->code >= b3);
    const uint32_t lo_ = s == 0 ? 0 : s == 1 ? b1 : s == 2 ? b2 : b3, hi_ = s == 0 ? b1 : s == 1 ? b2 : s == 2 ? b3 : r * 4096u;
    d->code -= lo_; d->range = hi_ - lo_; rcd_norm(d); return s;
}
static inline __attribute__((always_inline)) void decK(const int K, uint8_t **ob, size_t *ol, const uint8_t *hi, uint8_t *dl, const uint8_t *pl, lowpair *C, uint32_t W, uint32_t H, const uint32_t *rc) {
    rcd D[8]; for (int j = 0; j < K; j++) rcd_init(&D[j], ob[j], ol[j], rc);
    for (uint32_t g = 0; g < H; g += K) {
        const int rows = H - g < (uint32_t)K ? (int)(H - g) : K;
        for (uint32_t x = 0; x < W + K - 1; x++) {
            #pragma GCC unroll 8
            for (int j = 0; j < K; j++) {
                const int64_t xx = (int64_t)x - j; if (j >= rows || xx < 0 || xx >= W) continue;
                const uint32_t y = g + j; const size_t o = (size_t)y * W; uint8_t *lr = dl + o;
                lr[xx] = (uint8_t)step(&D[j], &TB[ctxi(hi + o, y ? hi + o - W : NULL, lr, y ? lr - W : NULL, pl + o, C->tk + (size_t)(y / TS) * C->tw, (uint32_t)xx, y)]);
            }
        }
    }
}
int main(int argc, char **argv) {
    const uint32_t W = atoi(argv[1]), H = atoi(argv[2]); const int P = atoi(argv[4]), NFR = atoi(argv[5]); const size_t n = (size_t)W * H;
    FILE *f = fopen(argv[3], "rb"); char line[256]; if (!fgets(line, sizeof line, f)) return 1; uint16_t *buf = malloc(n * 6);
    uint8_t *hi = malloc(n), *lo = malloc(n), *ph = malloc(n), *pl = malloc(n), *out = malloc(n), *dl = malloc(n);
    lowpair *A = lowpair_create(W, H), *B = lowpair_create(W, H); uint8_t *ab = malloc(lowpair_cap(W, H));
    double ta = 0, ts = 0; size_t sa = 0, ss = 0, cnt = 0;
    for (int t = 0; t < NFR; t++) {
        if (!fgets(line, sizeof line, f) || fread(buf, 2, n * 3, f) != n * 3) return 1;
        for (size_t i = 0; i < n; i++) { const uint16_t v = buf[P * n + i]; hi[i] = (uint8_t)(v >> 2); lo[i] = v & 3; }
        /* adaptive: encode with A, decode with B (timed) */
        const size_t L = lowpair_encode(A, hi, lo, t == 0, ab); double t0 = now();
        if (lowpair_decode(B, hi, ab, L, t == 0, dl) != L || memcmp(dl, lo, n)) { fprintf(stderr, "adaptive mismatch\n"); return 1; }
        ta += now() - t0; sa += L;
        if (t == 0) { memcpy(ph, hi, n); memcpy(pl, lo, n); continue; }   /* static: frames 1.. (previous pair available), no copy flags */
        static uint32_t fc[NF][4]; memset(fc, 0, sizeof fc);
        lowpair *C = B; activity(C, hi);   /* tk of this frame (B already holds it from the decode) */
        for (uint32_t y = 0; y < H; y++) { const size_t o = (size_t)y * W;
            for (uint32_t x = 0; x < W; x++) fc[ctxi(hi + o, y ? hi + o - W : NULL, lo + o, y ? lo + o - W : NULL, pl + o, C->tk + (size_t)(y / TS) * C->tw, x, y)][lo[o + x]]++; }
        build(fc);
        rce e; rce_init(&e, out, n, A->recip);
        for (uint32_t y = 0; y < H; y++) { const size_t o = (size_t)y * W;
            for (uint32_t x = 0; x < W; x++) { const cum4 *c = &TB[ctxi(hi + o, y ? hi + o - W : NULL, lo + o, y ? lo + o - W : NULL, pl + o, C->tk + (size_t)(y / TS) * C->tw, x, y)]; const int s = lo[o + x];
                rce_put(&e, c->c[s], (s < 3 ? c->c[s + 1] : 4096u) - c->c[s], 4096); } }
        rce_flush(&e); const size_t sl = (size_t)(e.p - out); ss += sl + (NF + 36 * NF) / 8;   /* upper-bound table */
        /* K row coders on a diagonal: row y coded by coder y % K; decode group g (rows gK..gK+K-1) with row j lagging one column per j */
        for (int ki = 0; ki < 4; ki++) { const int K = 1 << ki;
            uint8_t *ob[8]; size_t ol[8]; rce E[8];
            for (int j = 0; j < K; j++) { ob[j] = malloc(n / K + 4096); rce_init(&E[j], ob[j], n / K + 4096, A->recip); }
            for (uint32_t y = 0; y < H; y++) { const size_t o = (size_t)y * W; rce *e2 = &E[y % K];
                for (uint32_t x = 0; x < W; x++) { const cum4 *c = &TB[ctxi(hi + o, y ? hi + o - W : NULL, lo + o, y ? lo + o - W : NULL, pl + o, C->tk + (size_t)(y / TS) * C->tw, x, y)]; const int s = lo[o + x];
                    rce_put(e2, c->c[s], (s < 3 ? c->c[s + 1] : 4096u) - c->c[s], 4096); } }
            for (int j = 0; j < K; j++) { rce_flush(&E[j]); ol[j] = (size_t)(E[j].p - ob[j]); }
            memset(dl, 0, n); t0 = now(); activity(C, hi);
            switch (K) { case 1: decK(1, ob, ol, hi, dl, pl, C, W, H, A->recip); break; case 2: decK(2, ob, ol, hi, dl, pl, C, W, H, A->recip); break;
                         case 4: decK(4, ob, ol, hi, dl, pl, C, W, H, A->recip); break; default: decK(8, ob, ol, hi, dl, pl, C, W, H, A->recip); }
            tk_[ki] += now() - t0;
            if (memcmp(dl, lo, n)) { fprintf(stderr, "K=%d mismatch frame %d\n", K, t); return 1; }
            for (int j = 0; j < K; j++) free(ob[j]);
        }
        t0 = now(); { rcd d; rcd_init(&d, out, sl, A->recip); activity(C, hi);
        for (uint32_t y = 0; y < H; y++) { const size_t o = (size_t)y * W; const uint8_t *hr = hi + o, *hu = y ? hr - W : NULL, *pp = pl + o, *tk = C->tk + (size_t)(y / TS) * C->tw; uint8_t *lr = dl + o; const uint8_t *lu = y ? lr - W : NULL;
            for (uint32_t x = 0; x < W; x++) { lr[x] = (uint8_t)step(&d, &TB[ctxi(hr, hu, lr, lu, pp, tk, x, y)]); } } }
        ts += now() - t0; cnt += n;
        if (memcmp(dl, lo, n)) { fprintf(stderr, "static mismatch frame %d\n", t); return 1; }
        memcpy(ph, hi, n); memcpy(pl, lo, n);
    }
    printf("{\"K1\":%.2f,\"K2\":%.2f,\"K4\":%.2f,\"K8\":%.2f,", 1e9*tk_[0]/cnt, 1e9*tk_[1]/cnt, 1e9*tk_[2]/cnt, 1e9*tk_[3]/cnt); printf("{\"file\":\"%s\",\"plane\":%d,\"adaptive_ns\":%.2f,\"static_ns\":%.2f,\"adaptive_bits\":%.4f,\"static_bits_per_frame_table\":%.4f}\n", argv[3], P, 1e9 * ta / (n * NFR), 1e9 * ts / cnt, 8.0 * sa / (n * NFR), 8.0 * ss / cnt);
    return 0;
}
