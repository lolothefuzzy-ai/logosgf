#define _POSIX_C_SOURCE 200809L
/* Spec §75: kernel tiles (8x8: zero / previous frame / hi >> 6, flashed before the sample loop, skipped as runs) on top of
   static tables + speculative contexts. Build with -DUSEK=0|1 -I logos_pack/src -I logos_pack/include.
   fair static test: same contexts (fine >= 64 samples else coarse, resolved per fine context), speculative next context,
   per-frame two-pass tables with total 4096 (range >> 12), no updates. Compared with the adaptive decoder as built and
   with the adaptive decoder + speculative contexts. One plane, frames 1..N-1 (previous pair available), no copy flags.
   Usage: fair W H y4m plane frames */
#include "lowpair.c"
#include <stdio.h>
#include <math.h>
#include <time.h>
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static inline int medi(int a, int b, int c) { const int mx = a > b ? a : b, mn = a < b ? a : b, g = a + b - c, t = g < mx ? g : mx; return t > mn ? t : mn; }
static inline int clamp7(int r) { return r < 0 ? 0 : r > 7 ? 7 : r; }
static tab4 ST[NF];   /* static resolved tables: entries sum to 4096 */
static uint16_t *H4, *RU, *RC, *FI;
static inline int rcd_get4s(rcd *d, tab4 c) {   /* total 4096: r = range >> 12 */
    const uint32_t r = d->range >> 12;
    uint32_t b[5]; b[0] = 0; b[1] = r * e4(c, 0); b[2] = b[1] + r * e4(c, 1); b[3] = b[2] + r * e4(c, 2); b[4] = b[3] + r * e4(c, 3);
    const int s = (d->code >= b[1]) + (d->code >= b[2]) + (d->code >= b[3]);
    d->code -= b[s]; d->range = b[s + 1] - b[s]; rcd_norm(d); return s;
}
/* row prep shared by encoder and decoders: fine index base per sample (k*32 + pp*8) */
static void prep(const lowpair *s, const uint8_t *hr, const uint8_t *pl, uint32_t y) {
    const uint8_t *tk = s->tk + (size_t)(y / TS) * s->tw;
    for (uint32_t x = 0; x < s->w; x++) { H4[x] = (uint16_t)(hr[x] << 2); FI[x] = (uint16_t)(tk[x / TS] * 32 + pl[x] * 8); }
}
#define KB 8
static uint8_t *KM; static uint32_t KW, KH;   /* kernel per 8x8 tile: 0 coded, 1 zero, 2 previous frame, 3 hi >> 6 */
static void kmap(const uint8_t *hi, const uint8_t *lo, const uint8_t *pl, uint32_t W, uint32_t H) {
    KW = (W + KB - 1) / KB; KH = (H + KB - 1) / KB;
    for (uint32_t ty = 0; ty < KH; ty++) for (uint32_t tx = 0; tx < KW; tx++) { int z = 1, pv = 1, rp = 1;
        for (uint32_t y = ty * KB; y < (ty + 1) * KB && y < H; y++) for (uint32_t x = tx * KB; x < (tx + 1) * KB && x < W; x++) { const size_t i = (size_t)y * W + x;
            z &= lo[i] == 0; pv &= lo[i] == pl[i]; rp &= lo[i] == (hi[i] >> 6); }
        KM[ty * KW + tx] = (uint8_t)(z ? 1 : pv ? 2 : rp ? 3 : 0); }
}
static void flash(const uint8_t *hi, const uint8_t *pl, uint8_t *lo, uint32_t W, uint32_t H) {   /* fill kernel tiles (vectorisable rows) */
    for (uint32_t ty = 0; ty < KH; ty++) for (uint32_t tx = 0; tx < KW; tx++) { const int k = KM[ty * KW + tx]; if (!k) continue;
        const uint32_t x0 = tx * KB, n = x0 + KB <= W ? KB : W - x0;
        for (uint32_t y = ty * KB; y < (ty + 1) * KB && y < H; y++) { const size_t o = (size_t)y * W + x0;
            if (k == 1) memset(lo + o, 0, n); else if (k == 2) memcpy(lo + o, pl + o, n); else for (uint32_t i = 0; i < n; i++) lo[o + i] = hi[o + i] >> 6; } }
}
static inline int dec_one(rcd *d, int x, int r, uint32_t w, uint8_t *lr, int *rn) {   /* coded sample x; returns symbol, *rn = r of x+1 */
    uint32_t R = 0;
    if ((uint32_t)x + 1 < w) { const int b = RU[x + 1], c = RU[x], hn = H4[x + 1] - 2, h0 = H4[x];
        R = (uint32_t)clamp7(medi(h0, b, c) - hn) | (uint32_t)clamp7(medi(h0 | 1, b, c) - hn) << 4 | (uint32_t)clamp7(medi(h0 | 2, b, c) - hn) << 8 | (uint32_t)clamp7(medi(h0 | 3, b, c) - hn) << 12; }
    const int sy = rcd_get4s(d, ST[FI[x] + r]); lr[x] = (uint8_t)sy; RC[x] = (uint16_t)(H4[x] | sy); *rn = (int)(R >> 4 * sy) & 7; return sy;
}
static void dec_static(lowpair *s, const uint8_t *hi, const uint8_t *pl0, uint8_t *lo, rcd *d) {
    const uint32_t w = s->w, h = s->h;
    for (uint32_t y = 0; y < h; y++) {
        const size_t o = (size_t)y * w; uint8_t *lr = lo + o; const uint8_t *km = KM + (size_t)(y / KB) * KW;
        int allk = 1; for (uint32_t t = 0; t < KW; t++) allk &= km[t] != 0;
        if (allk) { for (uint32_t x = 0; x < w; x++) RC[x] = (uint16_t)(hi[o + x] << 2 | lr[x]); uint16_t *t = RU; RU = RC; RC = t; continue; }   /* whole row flashed */
        prep(s, hi + o, pl0 + o, y);
        if (!y) { int a = 0; for (uint32_t x = 0; x < w; x++) { const int r = clamp7((x ? a : 0) - H4[x] + 2); const int sy = km[x / KB] ? lr[x] : rcd_get4s(d, ST[FI[x] + r]); lr[x] = (uint8_t)sy; a = H4[x] | sy; RC[x] = (uint16_t)a; } }
        else {
            int r = clamp7(RU[0] - H4[0] + 2);
            for (uint32_t t = 0; t < KW; t++) {
                const uint32_t x0 = t * KB, x1 = x0 + KB < w ? x0 + KB : w;
                if (km[t]) {   /* flashed run: rebuild the 10-bit row, then the context of the sample after it */
                    for (uint32_t x = x0; x < x1; x++) RC[x] = (uint16_t)(H4[x] | lr[x]);
                    if (x1 < w) r = clamp7(medi(RC[x1 - 1], RU[x1], RU[x1 - 1]) - H4[x1] + 2);
                    continue;
                }
                for (uint32_t x = x0; x < x1; x++) dec_one(d, (int)x, r, w, lr, &r);
            }
        }
        uint16_t *t = RU; RU = RC; RC = t;
    }
}
int main(int argc, char **argv) {
    const uint32_t W = atoi(argv[1]), H = atoi(argv[2]); const int P = atoi(argv[4]), NFR = atoi(argv[5]); const size_t n = (size_t)W * H;
    FILE *f = fopen(argv[3], "rb"); char line[256]; if (!fgets(line, sizeof line, f)) return 1; uint16_t *buf = malloc(n * 6);
    H4 = malloc(W * 2); RU = malloc(W * 2); RC = malloc(W * 2); FI = malloc(W * 2);
    uint8_t *hi = malloc(n), *lo = malloc(n), *pl = malloc(n), *dl = malloc(n), *ab = malloc(lowpair_cap(W, H)), *ob = malloc(n + 64);
    lowpair *A = lowpair_create(W, H), *B = lowpair_create(W, H); double ta = 0, ts = 0, flagbits = 0; size_t kcov = 0, ktiles = 0; KM = calloc((size_t)((W + 7) / 8) * ((H + 7) / 8), 1); size_t cnt = 0, sa = 0, ss = 0;
    for (int t = 0; t < NFR; t++) {
        if (!fgets(line, sizeof line, f) || fread(buf, 2, n * 3, f) != n * 3) return 1;
        for (size_t i = 0; i < n; i++) { hi[i] = (uint8_t)(buf[P * n + i] >> 2); lo[i] = buf[P * n + i] & 3; }
        const size_t L = lowpair_encode(A, hi, lo, t == 0, ab);
        double t0 = now(); if (lowpair_decode(B, hi, ab, L, t == 0, dl) != L || memcmp(dl, lo, n)) return 2; const double tad = now() - t0;
        if (t == 0) { memcpy(pl, lo, n); continue; }
        ta += tad; sa += L;
        /* two-pass counts with the same contexts, resolved fine/coarse, quantised to 4096 */
        static uint32_t fc[NF][4]; static double cc[NC][4]; memset(fc, 0, sizeof fc); memset(cc, 0, sizeof cc);
        activity(B, hi); if (USEK) kmap(hi, lo, pl, W, H); else { KW = (W + KB - 1) / KB; KH = (H + KB - 1) / KB; memset(KM, 0, (size_t)KW * KH); }
        for (uint32_t y = 0; y < H; y++) { const size_t o = (size_t)y * W; prep(B, hi + o, pl + o, y);
            for (uint32_t x = 0; x < W; x++) { int p; if (!y) p = x ? (H4[x - 1] | lo[o + x - 1]) : 0; else if (!x) p = hi[o - W] << 2 | lo[o - W];
                else p = medi(H4[x - 1] | lo[o + x - 1], hi[o - W + x] << 2 | lo[o - W + x], hi[o - W + x - 1] << 2 | lo[o - W + x - 1]);
                if (!KM[(y / KB) * KW + x / KB]) fc[FI[x] + clamp7(p - H4[x] + 2)][lo[o + x]]++; } }
        for (int i = 0; i < NF; i++) if (fc[i][0] + fc[i][1] + fc[i][2] + fc[i][3] < 64) { const int c = ((i / 32 >> 3) * 4 + ((i / 8) & 3)) * 8 + (i & 7); for (int s = 0; s < 4; s++) cc[c][s] += fc[i][s]; }
        for (int i = 0; i < NF; i++) { double tt[4]; const uint32_t m = fc[i][0] + fc[i][1] + fc[i][2] + fc[i][3]; const int c = ((i / 32 >> 3) * 4 + ((i / 8) & 3)) * 8 + (i & 7);
            for (int s = 0; s < 4; s++) tt[s] = m >= 64 ? fc[i][s] : cc[c][s];
            const double sm = tt[0] + tt[1] + tt[2] + tt[3]; int q[4], su = 0, mx = 0;
            for (int s = 0; s < 4; s++) { q[s] = sm > 0 ? (int)floor(tt[s] * 4096 / sm + .5) : 1024; if (q[s] < 1) q[s] = 1; su += q[s]; if (q[s] > q[mx]) mx = s; }
            q[mx] += 4096 - su; ST[i] = (tab4)q[0] | (tab4)q[1] << 16 | (tab4)q[2] << 32 | (tab4)q[3] << 48; }
        /* encode raster with the static tables (contexts from the true values) */
        rce e; rce_init(&e, ob, n, A->recip);
        for (uint32_t y = 0; y < H; y++) { const size_t o = (size_t)y * W; prep(B, hi + o, pl + o, y);
            for (uint32_t x = 0; x < W; x++) { int p; if (!y) p = x ? (H4[x - 1] | lo[o + x - 1]) : 0; else if (!x) p = hi[o - W] << 2 | lo[o - W];
                else p = medi(H4[x - 1] | lo[o + x - 1], hi[o - W + x] << 2 | lo[o - W + x], hi[o - W + x - 1] << 2 | lo[o - W + x - 1]);
                if (!KM[(y / KB) * KW + x / KB]) rce_put4(&e, ST[FI[x] + clamp7(p - H4[x] + 2)], lo[o + x]); } }
        rce_flush(&e); const size_t sl = (size_t)(e.p - ob); ss += sl;
        if (USEK) { double fcnt[4][4] = {{0}}; for (uint32_t ty = 0; ty < KH; ty++) for (uint32_t tx = 0; tx < KW; tx++) fcnt[tx ? KM[ty * KW + tx - 1] : 0][KM[ty * KW + tx]]++;
            double fb = 4 * 4 * 12; for (int a = 0; a < 4; a++) { double m = 0; for (int b = 0; b < 4; b++) m += fcnt[a][b]; for (int b = 0; b < 4; b++) if (fcnt[a][b] > 0) fb += fcnt[a][b] * -log2(fcnt[a][b] / m); }
            flagbits += fb; for (size_t i = 0; i < (size_t)KW * KH; i++) kcov += KM[i] != 0; ktiles += (size_t)KW * KH; }
        /* static decode (timed, includes activity) */
        memset(dl, 0xFF, n); t0 = now(); rcd d; rcd_init(&d, ob, sl, A->recip); if (USEK) flash(hi, pl, dl, W, H); { int allp = USEK; for (size_t i = 0; allp && i < (size_t)KW * KH; i++) allp = KM[i] != 0; if (!allp) { activity(B, hi); dec_static(B, hi, pl, dl, &d); } } ts += now() - t0;
        if (memcmp(dl, lo, n) || d.over) { fprintf(stderr, "static mismatch\n"); return 3; }
        cnt += n; memcpy(pl, lo, n);
    }
    printf("{\"clip\":\"%s\",\"kernels\":%d,\"adaptive_ns\":%.2f,\"static_spec_ns\":%.2f,\"adaptive_bits\":%.4f,\"static_bits_no_table\":%.4f,\"kernel_tiles\":%.4f}\n", argv[6], USEK, 1e9 * ta / cnt, 1e9 * ts / cnt, 8.0 * sa / cnt, (8.0 * ss + flagbits) / cnt, ktiles ? (double)kcov / ktiles : 0);
    return 0;
}
