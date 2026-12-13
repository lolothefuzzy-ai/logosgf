#define _POSIX_C_SOURCE 200809L
/* isolate the low-pair decoder's cost: one 1080p plane (frame 1, previous pair from frame 0), ns per sample.
   ctx      contexts only (lo known: no decode chain), sum kept
   rc_fix   range decode with one fixed table (no contexts, no updates): the coder alone
   rc_ad1   range decode, one adaptive table (updates, no contexts)
   full     lowpair_decode (as built)  */
#include "lowpair.c"
#include <stdio.h>
#include <time.h>
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

/* branch-free variant of rcd_get4 + rcd_norm: same symbols, same state. Input must have >= 2 zero bytes of padding;
   a read past the end is detected by the caller (p > end). range >= 2^11 after any symbol, so at most 2 bytes. */
typedef struct { uint32_t range, code; const uint8_t *p; const uint32_t *rc; } rcb;
static inline int rcb_get4(rcb *d, tab4 c) {
    const uint32_t r = rdiv(d->rc, d->range, tot4(c));
    const uint32_t f0 = r * e4(c, 0), f1 = r * e4(c, 1), f2 = r * e4(c, 2), f3 = r * e4(c, 3);
    const uint32_t b1 = f0, b2 = b1 + f1, b3 = b2 + f2, v = d->code;
    const uint32_t g1 = 0u - (v >= b1), g2 = 0u - (v >= b2), g3 = 0u - (v >= b3);
    const uint32_t lo = (b1 & g1) + (f1 & g2) + (f2 & g3);
    const uint32_t fr = (f0 & ~g1) + (f1 & (g1 & ~g2)) + (f2 & (g2 & ~g3)) + (f3 & g3);
    uint32_t code = v - lo, range = fr;
    const int n = (range < (1u << 24)) + (range < (1u << 16));
    const uint32_t two = (uint32_t)d->p[0] << 8 | d->p[1];
    const uint32_t bytes = n == 2 ? two : n == 1 ? (two >> 8) : 0;
    const int sh = 8 * n;
    code = (uint32_t)(((uint64_t)code << sh) | bytes); range = (uint32_t)((uint64_t)range << sh);
    d->p += n; d->code = code; d->range = range;
    return (int)(g1 & 1) + (int)(g2 & 1) + (int)(g3 & 1);
}
int main(int argc, char **argv) {
    const uint32_t W = atoi(argv[1]), H = atoi(argv[2]); const int P = atoi(argv[4]); const size_t n = (size_t)W * H;
    FILE *f = fopen(argv[3], "rb"); char line[256]; if (!fgets(line, sizeof line, f)) return 1; uint16_t *buf = malloc(n * 6);
    uint8_t *hi[2], *lo[2], *dl = malloc(n), *ab = malloc(lowpair_cap(W, H)), *ob = malloc(n);
    for (int t = 0; t < 2; t++) { hi[t] = malloc(n); lo[t] = malloc(n); if (!fgets(line, sizeof line, f) || fread(buf, 2, n * 3, f) != n * 3) return 1;
        for (size_t i = 0; i < n; i++) { hi[t][i] = (uint8_t)(buf[P * n + i] >> 2); lo[t][i] = buf[P * n + i] & 3; } }
    lowpair *A = lowpair_create(W, H), *B = lowpair_create(W, H);
    size_t L = lowpair_encode(A, hi[0], lo[0], 1, ab); lowpair_decode(B, hi[0], ab, L, 1, dl);
    L = lowpair_encode(A, hi[1], lo[1], 0, ab);
    double best[4] = {1e9, 1e9, 1e9, 1e9}; volatile uint64_t sink = 0; double bestq = 1e9, bestb = 1e9;
    for (int rep = 0; rep < 5; rep++) {
        /* full */
        lowpair *C = lowpair_create(W, H); { const size_t l0 = lowpair_encode(lowpair_create(W, H), hi[0], lo[0], 1, ob); lowpair_decode(C, hi[0], ob, l0, 1, dl); }
        double t0 = now(); if (lowpair_decode(C, hi[1], ab, L, 0, dl) != L || memcmp(dl, lo[1], n)) return 2; double tf = now() - t0; lowpair_destroy(C);
        if (tf < best[3]) best[3] = tf;
        /* ctx only */
        t0 = now(); uint64_t acc = 0; activity(B, hi[1]);
        for (uint32_t y = 1; y < H; y++) { const size_t o = (size_t)y * W; const uint8_t *hr = hi[1] + o, *hu = hr - W, *lr = lo[1] + o, *lu = lr - W, *pl = lo[0] + o, *tk = B->tk + (size_t)(y / TS) * B->tw;
            for (uint32_t x = 1; x < W; x++) { const int p = med(hr[x - 1] << 2 | lr[x - 1], hu[x] << 2 | lu[x], hu[x - 1] << 2 | lu[x - 1]); int r = p - (hr[x] << 2) + 2; r = r < 0 ? 0 : r > 7 ? 7 : r;
                acc += (uint64_t)((tk[x / TS] * 4 + pl[x]) * 8 + r); } }
        double tc = now() - t0; sink += acc; if (tc < best[0]) best[0] = tc;
        /* coder alone, fixed table from the plane's histogram */
        uint32_t hst[4] = {1, 1, 1, 1}; for (size_t i = 0; i < n; i++) hst[lo[1][i]]++;
        tab4 fx = 0; { uint32_t tot = hst[0] + hst[1] + hst[2] + hst[3], q[4], s = 0; for (int i = 0; i < 4; i++) { q[i] = hst[i] * 4000ull / tot + 1; s += q[i]; } for (int i = 0; i < 4; i++) fx |= (tab4)q[i] << 16 * i; }
        rce e; rce_init(&e, ob, n, A->recip); for (size_t i = 0; i < n; i++) rce_put4(&e, fx, lo[1][i]); rce_flush(&e);
        rcd d; rcd_init(&d, ob, (size_t)(e.p - ob), A->recip); t0 = now(); for (size_t i = 0; i < n; i++) dl[i] = (uint8_t)rcd_get4(&d, fx); double tr = now() - t0;
        if (memcmp(dl, lo[1], n)) return 3; if (tr < best[1]) best[1] = tr;
        { const size_t ln = (size_t)(e.p - ob); uint8_t *pad = calloc(ln + 8, 1); memcpy(pad, ob, ln);
          rcb q; q.rc = A->recip; q.p = pad; q.range = 0xFFFFFFFFu; q.code = 0; for (int i = 0; i < 5; i++) q.code = q.code << 8 | *q.p++;
          t0 = now(); for (size_t i = 0; i < n; i++) dl[i] = (uint8_t)rcb_get4(&q, fx); double tq = now() - t0;
          if (memcmp(dl, lo[1], n)) return 6; if (tq < bestb) bestb = tq; free(pad); }
        { rcd q; rcd_init(&q, ob, (size_t)(e.p - ob), A->recip); t0 = now(); for (size_t i = 0; i < n; i++) dl[i] = (uint8_t)rcd_get4(&q, fx); double tq = now() - t0;
          if (memcmp(dl, lo[1], n)) return 5; if (tq < bestq) bestq = tq; }
        /* coder + one adaptive table */
        tab4 a1 = ONES; rce_init(&e, ob, n, A->recip); for (size_t i = 0; i < n; i++) { rce_put4(&e, a1, lo[1][i]); upd4(&a1, lo[1][i]); } rce_flush(&e);
        a1 = ONES; rcd_init(&d, ob, (size_t)(e.p - ob), A->recip); t0 = now(); for (size_t i = 0; i < n; i++) { const int s = rcd_get4(&d, a1); upd4(&a1, s); dl[i] = (uint8_t)s; } double ta = now() - t0;
        if (memcmp(dl, lo[1], n)) return 4; if (ta < best[2]) best[2] = ta;
    }
    printf("{\"clip\":\"%s\",\"ctx_ns\":%.2f,\"rc_fixed_ns\":%.2f,\"rc_adaptive1_ns\":%.2f,\"full_ns\":%.2f,\"rc_fixed_local_ns\":%.2f,\"rc_fixed_branchfree_ns\":%.2f}\n", argv[5], 1e9 * best[0] / n, 1e9 * best[1] / n, 1e9 * best[2] / n, 1e9 * best[3] / n, 1e9 * bestq / n, 1e9 * bestb / n);
    return 0;
}
