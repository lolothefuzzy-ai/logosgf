/* lowpair4 (spec §77): round trips at odd sizes with band heights 16, 32 and the default; content with kernel tiles
   (zero, previous frame, top 8 bits >> 6), gradients and noise (raw fallback); restarts; bands decoded in reverse
   order; lowpair4_copy; cut records refused; every byte of records flipped in turn decodes without fault, and a
   restart recovers */
#include "lowpair4.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c, m) do { if (!(c)) { fprintf(stderr, "FAIL %s (line %d)\n", m, __LINE__); fails++; } } while (0)
static uint32_t rs = 1;
static uint32_t rnd(void) { rs = rs * 1103515245u + 12345u; return rs >> 16; }

/* frame t: regions of different kinds, moving with t */
static void make(uint32_t w, uint32_t h, int t, int kind, uint8_t *hi, uint8_t *lo, const uint8_t *plo) {
    for (uint32_t y = 0; y < h; y++) for (uint32_t x = 0; x < w; x++) {
        const size_t i = (size_t)y * w + x; uint32_t v;
        const uint32_t reg = kind == 3 ? 4 : ((x / 13 + y / 11 + (uint32_t)t) % 5);
        switch (kind == 2 ? 3 : reg) {
        case 0: v = ((x * 3 + y * 2 + (uint32_t)t) % 256) * 4; break;                        /* low pair zero */
        case 1: { const uint32_t a = (x + y * 5 + (uint32_t)t * 3) % 256; v = a * 4 + (a >> 6); } break;   /* hi >> 6 */
        case 2: v = ((x * 7 + y) % 256) * 4 + (plo && t ? plo[i] : (x ^ y) & 3); break;     /* previous frame */
        case 3: v = (x * 5 + y * 9 + (uint32_t)t * 11 + (rnd() & 7)) % 1024; break;          /* gradient + noise */
        default: v = rnd() & 1023;                                                           /* noise */
        }
        hi[i] = (uint8_t)(v >> 2); lo[i] = (uint8_t)(v & 3);
    }
}

static void run(uint32_t w, uint32_t h, uint32_t bh, int kind, int nf, int restart_every, int fuzz) {
    const size_t n = (size_t)w * h;
    uint8_t *hi = malloc(n * nf), *lo = malloc(n * nf), *dl = malloc(n), *rec = malloc(lowpair4_cap(w, h) * nf);
    size_t *len = malloc(sizeof(size_t) * nf), *off = malloc(sizeof(size_t) * nf);
    lowpair4 *e = lowpair4_create(w, h), *d = lowpair4_create(w, h), *d2 = lowpair4_create(w, h), *t2 = lowpair4_create(w, h);
    CHECK(e && d && d2 && t2, "create");
    lowpair4_set_band_rows(e, bh);
    size_t o = 0;
    for (int t = 0; t < nf; t++) {
        make(w, h, t, kind, hi + n * t, lo + n * t, t ? lo + n * (t - 1) : NULL);
        const int rst = t % restart_every == 0;
        if (t >= 2) {   /* the copy (taken before frame 2) encodes the same bytes as the original, frame 2 and on */
            if (t == 2) CHECK(lowpair4_copy(t2, e), "copy");
            uint8_t *r2 = malloc(lowpair4_cap(w, h));
            const size_t a = lowpair4_encode(t2, hi + n * t, lo + n * t, rst, r2);
            len[t] = lowpair4_encode(e, hi + n * t, lo + n * t, rst, rec + o);
            CHECK(a == len[t] && !memcmp(r2, rec + o, a), "copied state encodes alike");
            free(r2);
        } else len[t] = lowpair4_encode(e, hi + n * t, lo + n * t, rst, rec + o);
        CHECK(len[t] && len[t] <= lowpair4_cap(w, h), "encode");
        off[t] = o; o += len[t];
    }
    for (int t = 0; t < nf; t++) {   /* d: plain decode; d2: bands in reverse order */
        const int rst = t % restart_every == 0;
        memset(dl, 0xEE, n);
        CHECK(lowpair4_decode(d, hi + n * t, rec + off[t], len[t], rst, dl) == len[t] && !memcmp(dl, lo + n * t, n), "round trip");
        memset(dl, 0xEE, n);
        const int nb = lowpair4_begin(d2, hi + n * t, rec + off[t], len[t], rst, dl);
        int ok = nb >= 0;
        for (int b = nb - 1; ok && b >= 0; b--) ok = lowpair4_band(d2, hi + n * t, b, dl);
        CHECK(ok && lowpair4_end(d2, dl) == len[t] && !memcmp(dl, lo + n * t, n), "bands in reverse order");
        CHECK(lowpair4_band(d2, hi + n * t, nb, dl) == 0 && lowpair4_band(d2, hi + n * t, -1, dl) == 0, "band out of range refused");
    }
    { lowpair4 *x = lowpair4_create(w, h);   /* cut records; a frame inside a chunk without the frame before */
      CHECK(lowpair4_decode(x, hi, rec, len[0] - 1, 1, dl) == 0, "cut record refused");
      if (nf > 1 && 1 % restart_every) CHECK(lowpair4_decode(x, hi + n, rec + off[1], len[1], 0, dl) == 0, "frame inside a chunk without the one before refused");
      lowpair4_destroy(x); }
    if (fuzz) {   /* every byte of frames 0 and 1 flipped in turn (stride for large records): no fault; restart recovers */
        uint8_t *bad = malloc(len[0] > len[1] ? len[0] : len[1]);
        for (int t = 0; t < 2 && t < nf; t++)
            for (size_t b = 0; b < len[t]; b += 1 + len[t] / 600) {
                lowpair4_restart(d);
                if (t) lowpair4_decode(d, hi, rec + off[0], len[0], 1, dl);
                memcpy(bad, rec + off[t], len[t]); bad[b] ^= (uint8_t)(1 + rnd() % 255);
                lowpair4_decode(d, hi + n * t, bad, len[t], t == 0 || t % restart_every == 0, dl);
                CHECK(lowpair4_decode(d, hi, rec + off[0], len[0], 1, dl) == len[0] && !memcmp(dl, lo, n), "restart recovers after damage");
            }
        free(bad);
    }
    lowpair4_destroy(e); lowpair4_destroy(d); lowpair4_destroy(d2); lowpair4_destroy(t2);
    free(hi); free(lo); free(dl); free(rec); free(len); free(off);
}

int main(void) {
    static const uint32_t S[][2] = {{1, 1}, {7, 3}, {83, 51}, {129, 97}, {300, 40}, {64, 64}};
    for (unsigned s = 0; s < sizeof S / sizeof S[0]; s++)
        for (int bh = 0; bh < 3; bh++)
            for (int kind = 0; kind < 4; kind++)
                run(S[s][0], S[s][1], bh == 0 ? 16 : bh == 1 ? 32 : 0, kind, 6, kind == 1 ? 3 : 100, s == 2 || s == 3);
    run(640, 480, 0, 0, 4, 100, 0);   /* default bands: 2 */
    run(640, 480, 48, 2, 4, 2, 0);
    if (!fails) printf("lowpair4: all checks passed\n");
    return fails != 0;
}
