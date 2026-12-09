/* unit + round-trip + fuzz tests for logos_pack */
#include "logos_pack.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define HDR_GUESS 16
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint32_t rng = 12345;
static uint32_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }

static void test_pack16(void) {
    for (int iter = 0; iter < 20000; iter++) {
        uint8_t v[16], a[16], b[16], pa[16], pb[16];
        int w = (int)(rnd() % 9);
        for (int i = 0; i < 16; i++) v[i] = (uint8_t)(rnd() & ((1u << w) - 1));
        lp_pack16(v, w, pa); lp_pack16_scalar(v, w, pb);
        CHECK(!memcmp(pa, pb, (size_t)2 * w), "simd/scalar pack differ w=%d", w);
        lp_unpack16(pa, w, a); lp_unpack16_scalar(pa, w, b);
        CHECK(!memcmp(a, v, 16) && !memcmp(b, v, 16), "unpack mismatch w=%d", w);
    }
}

static uint8_t canvas[512 * 512 * 3];
static void make_canvas(void) {
    for (int i = 0; i < 512 * 512 * 3; i++) canvas[i] = (uint8_t)(rnd() >> 3);
}
static void gen(uint8_t *f, int w, int h, int kind, int t) {
    if (kind >= 3) { /* 3: global pan of a random texture; 4: static texture + moving sprite */
        int ox = kind == 3 ? 40 + 3 * t : 40, oy = kind == 3 ? 60 - 5 * t : 60;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
                for (int c = 0; c < 3; c++) {
                    int sx = (x + ox) & 511, sy = (y + oy) & 511;
                    uint8_t v = canvas[((size_t)sy * 512 + sx) * 3 + c];
                    if (kind == 4) { int px = 7 + 6 * t, py = 3 + 4 * t;
                        if (x >= px && x < px + 24 && y >= py && y < py + 24) v = canvas[((size_t)(y - py + 300) * 512 + (x - px + 300)) * 3 + c]; }
                    f[((size_t)y * w + x) * 3 + c] = v;
                }
        return;
    }
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            for (int c = 0; c < 3; c++) {
                uint8_t v;
                switch (kind) {
                case 0: v = (uint8_t)rnd(); break;                                /* noise */
                case 1: v = (uint8_t)(x + y + c * 40 + t); break;                 /* moving gradient */
                default: v = (uint8_t)(((x / 8 + y / 8) & 1) ? 200 : 30);         /* static UI-ish */
                    if (x > 20 && x < 40 && y > 5 && y < 25) v = (uint8_t)(v ^ t); /* small changing patch */
                }
                f[((size_t)y * w + x) * 3 + c] = v;
            }
}

static void test_sad(void) {
    static uint8_t a[16 * 200], b[16 * 200];
    for (int i = 0; i < 16 * 200; i++) { a[i] = (uint8_t)rnd(); b[i] = (uint8_t)rnd(); }
    CHECK(lp_sad_tile(a, b, 200) == lp_sad_tile_scalar(a, b, 200), "sad simd/scalar differ");
    CHECK(lp_sad_tile(a, a, 200) == 0, "sad self");
}

static void test_motion_used(void) {
    /* pan: after the keyframe, most tiles must be motion copies, not coded */
    int w = 128, h = 96;
    lp_ctx *e = lp_create(w, h);
    uint8_t *f = malloc((size_t)w * h * 3), *buf = malloc(lp_max_frame_bytes(w, h));
    lp_stats st;
    size_t key = 0, n = 0;
    for (int t = 0; t < 3; t++) { gen(f, w, h, 3, t); n = lp_encode(e, f, buf, &st); if (!t) key = n; }
    CHECK(st.g0x == 3 && st.g0y == -5, "global vector (%d,%d) expected (3,-5)", st.g0x, st.g0y);
    CHECK(n * 8 < key, "pan frame %zu bytes vs key %zu", n, key);
    CHECK(st.kind_hist[LP_K_COPY] >= 30, "only %u of %u tiles were global-motion copies", st.kind_hist[LP_K_COPY], st.tiles);
    lp_destroy(e); free(f); free(buf);
}

static void test_roundtrip(int w, int h, int kind, int fast, int slices, int threads) {
    lp_config cfg = {8, 64, fast, slices, threads, 0, 0, 0, 0, 0};
    lp_ctx *e = lp_create_cfg(w, h, &cfg), *d = lp_create_cfg(w, h, &cfg), *fz = lp_create_cfg(w, h, &cfg);
    lp_ctx *dm = lp_create_cfg(w, h, &cfg);
    uint8_t *gd = calloc((size_t)w * h * 3, 1);
    size_t cap = lp_max_frame_bytes(w, h);
    uint8_t *f = malloc((size_t)w * h * 3), *g = malloc((size_t)w * h * 3), *buf = malloc(cap), *tmp = malloc(cap);
    for (int t = 0; t < 12; t++) {
        gen(f, w, h, kind, t);
        lp_stats st;
        size_t n = lp_encode(e, f, buf, &st);
        CHECK(n <= cap, "overflow");
        size_t m = lp_decode(d, buf, n, g);
        CHECK(m == n, "consumed %zu of %zu (%dx%d kind %d t %d)", m, n, w, h, kind, t);
        CHECK(!memcmp(f, g, (size_t)w * h * 3), "pixel mismatch %dx%d kind %d t %d", w, h, kind, t);
        if (t == 7) { /* a failed frame must not leave the damage buffer assumed valid */
            CHECK(lp_decode_damage(dm, buf, HDR_GUESS, gd) == 0, "truncated frame accepted");
            lp_decode(dm, buf, n, gd); /* plain decode in between: the next damage call writes everything */
        } else
            CHECK(lp_decode_damage(dm, buf, n, gd) == n, "damage decode consumed (%dx%d k%d t%d)", w, h, kind, t);
        CHECK(!memcmp(f, gd, (size_t)w * h * 3), "damage decode pixels %dx%d kind %d t %d", w, h, kind, t);
        if (t == 7) memset(gd, 0x5A, (size_t)w * h * 3); /* scribble: the next damage call must rewrite it all */
        /* fuzz: truncated / bit-flipped key and P frames into a lockstep decoder; must never crash */
        for (int k = 0; k < 40; k++) {
            memcpy(tmp, buf, n);
            if (k & 1) tmp[rnd() % n] ^= (uint8_t)(1u << (rnd() % 8));
            lp_decode(fz, tmp, (k & 1) ? n : rnd() % n, g);
        }
        lp_decode(fz, buf, n, g); /* resync */
    }
    lp_destroy(e); lp_destroy(d); lp_destroy(fz); lp_destroy(dm); free(f); free(g); free(buf); free(tmp); free(gd);
}

/* frame-parallel batches: mixed with serial calls, a key frame mid-sequence (lp_reset), batch / serial decode
   of the same stream, corrupted frames inside a batch (must return, never hang) */
static void test_batch(int w, int h, int kind, int slices, int threads, int panel) {
    enum { N = 24 };
    lp_config cfg = {8, 64, 0, slices, threads, 0, 0, 0, panel, 0}; /* panel -1: frame-parallel batches (a panel codes serially) */
    lp_ctx *e = lp_create_cfg(w, h, &cfg), *a = lp_create_cfg(w, h, &cfg), *b = lp_create_cfg(w, h, &cfg);
    const size_t fb = (size_t)w * h * 3, cap = lp_max_frame_bytes(w, h);
    uint8_t *src = malloc(fb * N), *enc = malloc(cap * N), *dec = malloc(fb * N);
    const uint8_t *in[N]; uint8_t *out[N], *dst[N]; size_t len[N];
    for (int t = 0; t < N; t++) { gen(src + fb * t, w, h, kind, t); in[t] = src + fb * t; out[t] = enc + cap * t; dst[t] = dec + fb * t; }
    for (int t = 0; t < 3; t++) len[t] = lp_encode(e, in[t], out[t], NULL);
    lp_encode_frames(e, in + 3, 7, out + 3, len + 3, NULL);
    lp_reset(e);
    lp_encode_frames(e, in + 10, 6, out + 10, len + 10, NULL);
    len[16] = lp_encode(e, in[16], out[16], NULL);
    lp_encode_frames(e, in + 17, N - 17, out + 17, len + 17, NULL);
    CHECK(out[10][3] & 1, "frame 10 should be a key frame");
    for (int t = 0; t < N; t++) {
        CHECK(lp_decode(a, out[t], len[t], dst[t]) == len[t], "serial decode of batch stream: frame %d (%dx%d k%d)", t, w, h, kind);
        CHECK(!memcmp(dst[t], in[t], fb), "serial decode of batch stream: pixels, frame %d (%dx%d k%d)", t, w, h, kind);
    }
    memset(dec, 0, fb * N);
    const uint8_t *ein[N];
    for (int t = 0; t < N; t++) ein[t] = out[t];
    CHECK(lp_decode_frames(b, ein, len, 14, dst) == 14, "batch decode 0..13");
    CHECK(lp_decode(b, out[14], len[14], dst[14]) == len[14], "serial decode after batch");
    CHECK(lp_decode_frames(b, ein + 15, len + 15, N - 15, dst + 15) == N - 15, "batch decode 15..");
    for (int t = 0; t < N; t++) CHECK(!memcmp(dst[t], in[t], fb), "batch decode pixels, frame %d (%dx%d k%d)", t, w, h, kind);
    /* corruption inside a batch: flip bits / truncate one frame; must return with the frames before it intact */
    for (int k = 0; k < 6; k++) {
        lp_ctx *z = lp_create_cfg(w, h, &cfg);
        uint8_t *bad = malloc(len[5] + 1);
        size_t bl[N];
        memcpy(bl, len, sizeof bl);
        memcpy(bad, out[5], len[5]);
        if (k & 1) bl[5] = rnd() % len[5]; else bad[HDR_GUESS + rnd() % (len[5] - HDR_GUESS)] ^= (uint8_t)(1u << (rnd() % 8));
        ein[5] = bad;
        memset(dec, 0, fb * N);
        const int got = lp_decode_frames(z, ein, bl, N, dst);
        CHECK(got >= 0 && got <= N, "batch decode with corrupt frame returned %d", got);
        for (int t = 0; t < 5 && t < got; t++) CHECK(!memcmp(dst[t], in[t], fb), "frames before the corrupt one, frame %d", t);
        ein[5] = out[5];
        free(bad); lp_destroy(z);
    }
    lp_destroy(e); lp_destroy(a); lp_destroy(b); free(src); free(enc); free(dec);
}

/* v0.9 tile history: screens that come back after other screens (beyond motion search), a scroll away and
   back, mixed serial / batch calls, a mid-stream key frame, small stores (eviction), damage + batch decode,
   fuzzed frames; HIST tiles must actually be used */
static void gen_hist(uint8_t *f, int w, int h, int t) {
    static const int scr[] = {0, 1, 2, 0, 3, 1, 0, 4, 2, 0, 1, 3, 0, 5, 1, 0, 2, 6, 0, 1, 3, 0, 2, 1};
    const int s = scr[t % 24];
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            for (int c = 0; c < 3; c++) {
                int ox = 97 * s, oy = 61 * s;
                if (y >= h / 2) { ox = 0; oy = (t % 8 < 4 ? 40 * (t % 8) : 40 * (8 - t % 8)); } /* lower half: scroll away and back */
                f[((size_t)y * w + x) * 3 + c] = canvas[((size_t)((y + oy) & 511) * 512 + ((x + ox) & 511)) * 3 + c];
            }
}
static void test_hist(int w, int h, int slices, int threads, int hl) {
    enum { N = 24 };
    lp_config cfg = {8, 64, 0, slices, threads, hl, 0, 0, 0, 0}, dcfg = {8, 64, 0, slices, threads, 0, 0, 0, 0, 0};
    lp_ctx *e = lp_create_cfg(w, h, &cfg), *a = lp_create_cfg(w, h, &dcfg), *b = lp_create_cfg(w, h, &dcfg);
    lp_ctx *dm = lp_create_cfg(w, h, &dcfg), *fz = lp_create_cfg(w, h, &dcfg);
    const size_t fb = (size_t)w * h * 3, cap = lp_max_frame_bytes(w, h);
    uint8_t *src = malloc(fb * N), *enc = malloc(cap * N), *dec = malloc(fb * N), *gd = calloc(fb, 1), *tmp = malloc(cap), *g = malloc(fb);
    const uint8_t *in[N], *ein[N]; uint8_t *out[N], *dst[N]; size_t len[N];
    lp_stats st[N]; memset(st, 0, sizeof st);
    for (int t = 0; t < N; t++) { gen_hist(src + fb * t, w, h, t); in[t] = src + fb * t; out[t] = enc + cap * t; dst[t] = dec + fb * t; ein[t] = out[t]; }
    for (int t = 0; t < 6; t++) len[t] = lp_encode(e, in[t], out[t], &st[t]);
    lp_encode_frames(e, in + 6, 6, out + 6, len + 6, st + 6);
    lp_reset(e);
    for (int t = 12; t < N; t++) len[t] = lp_encode(e, in[t], out[t], &st[t]);
    unsigned hits = 0;
    for (int t = 0; t < N; t++) { hits += st[t].kind_hist[LP_K_HIST]; CHECK(((out[t][3] >> 1) & 31) == hl, "store size not signalled"); }
    CHECK(out[12][3] & 1, "frame 12 should be a key frame");
    CHECK(hits > 0, "no HIST tiles used (%dx%d hl %d)", w, h, hl);
    for (int t = 0; t < N; t++) {
        CHECK(lp_decode(a, out[t], len[t], dst[t]) == len[t], "hist serial decode frame %d (%dx%d hl %d)", t, w, h, hl);
        CHECK(!memcmp(dst[t], in[t], fb), "hist serial decode pixels frame %d (%dx%d hl %d)", t, w, h, hl);
        CHECK(lp_decode_damage(dm, out[t], len[t], gd) == len[t], "hist damage decode frame %d", t);
        CHECK(!memcmp(gd, in[t], fb), "hist damage decode pixels frame %d", t);
        for (int k = 0; k < 20; k++) { /* fuzz into a lockstep decoder: never crash */
            memcpy(tmp, out[t], len[t]);
            if (k & 1) tmp[rnd() % len[t]] ^= (uint8_t)(1u << (rnd() % 8));
            lp_decode(fz, tmp, (k & 1) ? len[t] : rnd() % len[t], g);
        }
        lp_decode(fz, out[t], len[t], g);
    }
    memset(dec, 0, fb * N);
    CHECK(lp_decode_frames(b, ein, len, N, dst) == N, "hist batch-call decode");
    for (int t = 0; t < N; t++) CHECK(!memcmp(dst[t], in[t], fb), "hist batch-call pixels frame %d", t);
    lp_destroy(e); lp_destroy(a); lp_destroy(b); lp_destroy(dm); lp_destroy(fz);
    free(src); free(enc); free(dec); free(gd); free(tmp); free(g);
}

/* v0.10 value map: sparse channels coded as ranks; a new value that still fits extends that channel's map in an
   ordinary frame (BRK), values beyond VMAP_MAX drop it (DRP) */
static void test_vmap(int w, int h, int kind, int threads) {
    enum { N = 16, BRK = 9, DRP = 13 };
    lp_config cfg = {8, 64, 0, 0, threads, (w * h > 4000) * 10, 0, 1, 0, 0}; /* with and without the tile store; 1 = always map */
    lp_ctx *e = lp_create_cfg(w, h, &cfg), *a = lp_create_cfg(w, h, &cfg), *b = lp_create_cfg(w, h, &cfg);
    lp_ctx *dm = lp_create_cfg(w, h, &cfg), *fz = lp_create_cfg(w, h, &cfg);
    const size_t fb = (size_t)w * h * 3, cap = lp_max_frame_bytes(w, h);
    uint8_t *src = malloc(fb * N), *enc = malloc(cap * N), *dec = malloc(fb * N), *gd = malloc(fb), *tmp = malloc(cap), *g = malloc(fb);
    const uint8_t *in[N], *ein[N]; uint8_t *out[N], *dst[N]; size_t len[N];
    for (int t = 0; t < N; t++) {
        uint8_t *f = src + fb * t;
        gen(f, w, h, kind, t);
        for (size_t i = 0; i < fb; i += 3) { f[i] &= 0xF0; f[i + 1] &= 0xF8; f[i + 2] &= 0xF0; } /* 16 / 32 / 16 values */
        if (!t) for (int i = 0; i < 32; i++) { f[3 * i] = f[3 * i + 2] = (uint8_t)(i << 4 & 0xF0); f[3 * i + 1] = (uint8_t)(i << 3); }
        if (t >= BRK) f[fb / 2 / 3 * 3] = 1;                               /* one new R value from frame BRK on */
        if (t >= DRP) for (size_t i = 0; i < fb; i += 3) f[i] = (uint8_t)(i / 3);       /* R uses all 256 values */
        in[t] = f; out[t] = enc + cap * t; dst[t] = dec + fb * t; ein[t] = out[t];
    }
    lp_encode_frames(e, in, N, out, len, NULL);
    CHECK((out[0][3] & 0x81) == 0x81 && out[0][20] == 7, "keyframe maps all channels (flags %02x mask %02x)", out[0][3], out[0][20]);
    for (int t = 1; t < N; t++) CHECK(!(out[t][3] & 1) && !!(out[t][3] & 0x80) == (t == BRK || t == DRP), "frame %d flags %02x", t, out[t][3]);
    CHECK(out[BRK][20] == (7 | 1 << 3), "new value extends R (mask %02x)", out[BRK][20]);
    CHECK(out[DRP][20] == (w * h > 233 ? 6 : 7 | 1 << 3), "overflow drops R only (mask %02x)", out[DRP][20]); /* 17x9: 153 values still fit */
    for (int t = 0; t < N; t++) {
        CHECK(lp_decode(a, out[t], len[t], dst[t]) == len[t], "vmap decode frame %d (%dx%d k%d)", t, w, h, kind);
        CHECK(!memcmp(dst[t], in[t], fb), "vmap pixels frame %d (%dx%d k%d)", t, w, h, kind);
        CHECK(lp_decode_damage(dm, out[t], len[t], gd) == len[t] && !memcmp(gd, in[t], fb), "vmap damage frame %d", t);
        for (int k = 0; k < 20; k++) {
            memcpy(tmp, out[t], len[t]);
            if (k & 1) tmp[rnd() % len[t]] ^= (uint8_t)(1u << (rnd() % 8));
            lp_decode(fz, tmp, (k & 1) ? len[t] : rnd() % len[t], g);
        }
        lp_decode(fz, out[t], len[t], g);
    }
    memset(dec, 0, fb * N);
    CHECK(lp_decode_frames(b, ein, len, N, dst) == N, "vmap batch-call decode");
    for (int t = 0; t < N; t++) CHECK(!memcmp(dst[t], in[t], fb), "vmap batch-call pixels frame %d", t);
    lp_destroy(e); lp_destroy(a); lp_destroy(b); lp_destroy(dm); lp_destroy(fz);
    free(src); free(enc); free(dec); free(gd); free(tmp); free(g);
}

/* A1 integrity: every single-bit flip anywhere in a frame is rejected before any state changes (CRC-32C), the
   same decoder then takes the intact frame; batch decode stops at the corrupted frame */
static void test_integrity(int w, int h, int kind, int panel) {
    enum { N = 8 };
    lp_config cfg = {8, 64, 0, 0, 4, 0, 0, 0, panel, 0}; /* panel -1: the frame-parallel batch decoder (a live panel decodes serially) */
    lp_ctx *e = lp_create_cfg(w, h, &cfg), *d = lp_create_cfg(w, h, &cfg), *b = lp_create_cfg(w, h, &cfg), *dm = lp_create_cfg(w, h, &cfg);
    const size_t fb = (size_t)w * h * 3, cap = lp_max_frame_bytes(w, h);
    uint8_t *src = malloc(fb * N), *enc = malloc(cap * N), *dec = malloc(fb * N), *tmp = malloc(cap), *g = malloc(fb);
    const uint8_t *in[N], *ein[N]; uint8_t *out[N], *dst[N]; size_t len[N];
    for (int t = 0; t < N; t++) { gen(src + fb * t, w, h, kind, t); in[t] = src + fb * t; out[t] = enc + cap * t; dst[t] = dec + fb * t; ein[t] = out[t]; }
    for (int t = 0; t < N; t++) len[t] = lp_encode(e, in[t], out[t], NULL);
    int missed = 0;
    for (int t = 0; t < N; t++) {
        for (int k = 0; k < 64; k++) {
            memcpy(tmp, out[t], len[t]);
            const size_t bit = k < 8 ? (size_t)k * 8 * len[t] / 8 + (size_t)k : rnd() % (len[t] * 8); /* spread + random */
            tmp[(bit / 8) % len[t]] ^= (uint8_t)(1u << (bit & 7));
            missed += lp_decode(d, tmp, len[t], g) != 0;
            missed += lp_decode_damage(dm, tmp, len[t], g) != 0;
        }
        CHECK(lp_decode(d, out[t], len[t], dst[t]) == len[t] && !memcmp(dst[t], in[t], fb), "resync after rejected copies, frame %d", t);
        CHECK(lp_decode_damage(dm, out[t], len[t], g) == len[t] && !memcmp(g, in[t], fb), "damage resync, frame %d", t);
    }
    CHECK(!missed, "%d corrupted frames accepted (%dx%d k%d)", missed, w, h, kind);
    memcpy(tmp, out[5], len[5]); tmp[len[5] / 2] ^= 0x10; ein[5] = tmp;
    CHECK(lp_decode_frames(b, ein, len, N, dst) == 5, "batch decode must stop at the corrupted frame 5");
    lp_destroy(e); lp_destroy(d); lp_destroy(b); lp_destroy(dm); free(src); free(enc); free(dec); free(tmp); free(g);
}

/* panel 32, content that repeats only every 20 frames (fresh noise otherwise): the only usable reference is t-20, coded
   with the long-distance prefix (0xD0 d, d >= 18); round trip must be exact and the repeats must actually be cheap */
static void test_far_ref(void) {
    enum { W = 64, H = 48, N = 64, PER = 20 };
    lp_config cfg = {8, 64, 0, 0, 1, 0, 0, 0, 32, 0};
    lp_ctx *e = lp_create_cfg(W, H, &cfg), *d = lp_create_cfg(W, H, &cfg);
    const size_t fb = (size_t)W * H * 3, cap = lp_max_frame_bytes(W, H);
    uint8_t *f = malloc(fb), *enc = malloc(cap), *g = malloc(fb);
    size_t late = 0; int bad = 0;
    for (int t = 0; t < N; t++) {
        uint32_t r = 0x9E3779B9u * (uint32_t)(t % PER + 1);
        for (size_t i = 0; i < fb; i++) { r ^= r << 13; r ^= r >> 17; r ^= r << 5; f[i] = (uint8_t)r; }
        const size_t n = lp_encode(e, f, enc, NULL);
        bad += !n || lp_decode(d, enc, n, g) != n || memcmp(g, f, fb);
        if (t >= N - 16) late += n;
    }
    CHECK(!bad, "far-reference round trip: %d bad frames", bad);
    CHECK(late * 10 < 16 * fb, "repeats at distance %d not found through the panel (%zu bytes for 16 frames)", PER, late);
    lp_destroy(e); lp_destroy(d); free(f); free(enc); free(g);
}

/* intra block copy: a fresh random texture every frame, tiled with a period of 40 pixels (not a multiple of the tile), so
   tiles repeat only inside the frame, at arbitrary offsets. Key and P frames must use IBC; serial / slices / threaded /
   batch / damage decode must be exact; fuzzed frames (corrupted vectors) must never crash */
static void test_ibc(int w, int h, int slices, int threads) {
    enum { N = 10, P = 40 };
    lp_config cfg = {8, 64, 0, slices, threads, 0, 0, 0, 0, 0};
    lp_ctx *e = lp_create_cfg(w, h, &cfg), *a = lp_create_cfg(w, h, &cfg), *b = lp_create_cfg(w, h, &cfg);
    lp_ctx *dm = lp_create_cfg(w, h, &cfg), *fz = lp_create_cfg(w, h, &cfg);
    const size_t fb = (size_t)w * h * 3, cap = lp_max_frame_bytes(w, h);
    uint8_t *src = malloc(fb * N), *enc = malloc(cap * N), *dec = malloc(fb * N), *gd = calloc(fb, 1), *tmp = malloc(cap), *g = malloc(fb);
    const uint8_t *in[N], *ein[N]; uint8_t *out[N], *dst[N]; size_t len[N];
    uint8_t tex[P * P * 3];
    for (int t = 0; t < N; t++) {
        for (int i = 0; i < P * P * 3; i++) tex[i] = (uint8_t)rnd();
        uint8_t *f = src + fb * t;
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) memcpy(f + ((size_t)y * w + x) * 3, tex + ((y % P) * P + x % P) * 3, 3);
        in[t] = f; out[t] = enc + cap * t; dst[t] = dec + fb * t; ein[t] = out[t];
    }
    unsigned ik = 0, ip = 0;
    for (int t = 0; t < N; t++) { lp_stats st; len[t] = lp_encode(e, in[t], out[t], &st); *(t ? &ip : &ik) += st.kind_hist[LP_K_IBC]; }
    const int big = w >= 3 * P && h >= 2 * P;
    CHECK(!big || (ik > 0 && ip > 0), "IBC not used (%dx%d s%d: key %u, P %u tiles)", w, h, slices, ik, ip);
    for (int t = 0; t < N; t++) {
        CHECK(lp_decode(a, out[t], len[t], dst[t]) == len[t] && !memcmp(dst[t], in[t], fb), "ibc decode frame %d (%dx%d s%d)", t, w, h, slices);
        CHECK(lp_decode_damage(dm, out[t], len[t], gd) == len[t] && !memcmp(gd, in[t], fb), "ibc damage decode frame %d", t);
        for (int k = 0; k < 40; k++) {
            memcpy(tmp, out[t], len[t]);
            if (k & 1) tmp[rnd() % len[t]] ^= (uint8_t)(1u << (rnd() % 8));
            lp_decode(fz, tmp, (k & 1) ? len[t] : rnd() % len[t], g);
        }
        lp_decode(fz, out[t], len[t], g);
    }
    memset(dec, 0, fb * N);
    CHECK(lp_decode_frames(b, ein, len, N, dst) == N, "ibc batch-call decode");
    for (int t = 0; t < N; t++) CHECK(!memcmp(dst[t], in[t], fb), "ibc batch-call pixels frame %d", t);
    lp_destroy(e); lp_destroy(a); lp_destroy(b); lp_destroy(dm); lp_destroy(fz);
    free(src); free(enc); free(dec); free(gd); free(tmp); free(g);
}

/* split tiles: two textures panning with different vectors, interleaved as an 8x8 checkerboard aligned to the tile
   quarters, so every tile needs two vectors. P frames must use split tiles; all decode paths exact; fuzz never crashes */
static void test_split(int w, int h, int slices, int threads, int alt) {
    enum { N = 10 };
    lp_config cfg = {8, 64, 0, slices, threads, 0, 0, 0, 0, 0};
    lp_ctx *e = lp_create_cfg(w, h, &cfg), *a = lp_create_cfg(w, h, &cfg), *b = lp_create_cfg(w, h, &cfg);
    lp_ctx *dm = lp_create_cfg(w, h, &cfg), *fz = lp_create_cfg(w, h, &cfg);
    const size_t fb = (size_t)w * h * 3, cap = lp_max_frame_bytes(w, h);
    uint8_t *src = malloc(fb * N), *enc = malloc(cap * N), *dec = malloc(fb * N), *gd = calloc(fb, 1), *tmp = malloc(cap), *g = malloc(fb);
    const uint8_t *in[N], *ein[N]; uint8_t *out[N], *dst[N]; size_t len[N];
    for (int t = 0; t < N; t++) {
        uint8_t *f = src + fb * t;
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
            /* alt: layer L (3 of 4 quarters) flips between two sources every frame, so t-2 predicts it (panel quarters) */
            const int L = alt ? !((x >> 3) & (y >> 3) & 1) : ((x >> 3) ^ (y >> 3)) & 1, o = alt && (t & 1) ? 256 : 0;
            const int sx = L ? x + (alt ? 0 : 3 * t) + o : x - 2 * t + 200, sy = L ? y + (alt ? 0 : t) + o / 2 : y + 2 * t + 100;
            memcpy(f + ((size_t)y * w + x) * 3, canvas + ((size_t)(sy & 511) * 512 + (sx & 511)) * 3, 3);
        }
        in[t] = f; out[t] = enc + cap * t; dst[t] = dec + fb * t; ein[t] = out[t];
    }
    unsigned sp = 0, spn = 0;
    for (int t = 0; t < N; t++) { lp_stats st; len[t] = lp_encode(e, in[t], out[t], &st); if (t) { sp += st.split_tiles; spn += st.split_pan; } }
    CHECK(w < 64 || h < 48 || sp > 0, "split tiles not used (%dx%d s%d)", w, h, slices);
    CHECK(!alt || w < 64 || h < 48 || spn > 0, "panel quarters not used (%dx%d s%d)", w, h, slices);
    for (int t = 0; t < N; t++) {
        CHECK(lp_decode(a, out[t], len[t], dst[t]) == len[t] && !memcmp(dst[t], in[t], fb), "split decode frame %d (%dx%d s%d)", t, w, h, slices);
        CHECK(lp_decode_damage(dm, out[t], len[t], gd) == len[t] && !memcmp(gd, in[t], fb), "split damage decode frame %d", t);
        for (int k = 0; k < 40; k++) {
            memcpy(tmp, out[t], len[t]);
            if (k & 1) tmp[rnd() % len[t]] ^= (uint8_t)(1u << (rnd() % 8));
            lp_decode(fz, tmp, (k & 1) ? len[t] : rnd() % len[t], g);
        }
        lp_decode(fz, out[t], len[t], g);
    }
    memset(dec, 0, fb * N);
    CHECK(lp_decode_frames(b, ein, len, N, dst) == N, "split batch-call decode");
    for (int t = 0; t < N; t++) CHECK(!memcmp(dst[t], in[t], fb), "split batch-call pixels frame %d", t);
    lp_destroy(e); lp_destroy(a); lp_destroy(b); lp_destroy(dm); lp_destroy(fz);
    free(src); free(enc); free(dec); free(gd); free(tmp); free(g);
}


/* decoder memory cap: the count matches lp_decode_mem exactly (serial decoder), a budget below a stream's declaration
   refuses its keyframe before allocating (LP_E_MEMLIMIT, count unchanged), the encoder shapes the stream to its budget,
   batch decoding keeps fewer frames in flight under a budget, and lp_frame_info reads the declaration */
static void test_memcap(int w, int h, int hist, int panel, int threads) {
    enum { N = 8 };
    lp_config cfg = {8, 64, 0, 0, threads, hist, 0, 0, panel, 0};
    lp_ctx *e = lp_create_cfg(w, h, &cfg);
    const size_t fb = (size_t)w * h * 3, cap = lp_max_frame_bytes(w, h);
    uint8_t *src = malloc(fb * N), *enc = malloc(cap * N), *dec = malloc(fb * N);
    const uint8_t *in[N]; uint8_t *dst[N]; size_t len[N];
    for (int t = 0; t < N; t++) { gen(src + fb * t, w, h, 4, t); len[t] = lp_encode(e, src + fb * t, enc + cap * t, NULL); in[t] = enc + cap * t; dst[t] = dec + fb * t; }
    lp_frameinfo fi;
    CHECK(lp_frame_info(in[0], len[0], &fi) && fi.key && fi.width == w && fi.height == h, "frame info of the keyframe");
    const int P = fi.panel, hl = fi.hist;
    CHECK(hl == hist && (panel < 0 ? P == 0 : P > 0), "declared hist %d panel %d (asked %d, %d)", hl, P, hist, panel);
    CHECK(fi.mem == lp_decode_mem(w, h, hl, P), "frame info mem");
    CHECK(lp_frame_info(in[1], len[1], &fi) && !fi.key && fi.panel == -1, "frame info of a P frame");
    { /* serial decoder: exact count */
        lp_config dc = {8, 64, 0, 0, 1, 0, 0, 0, 0, 0};
        lp_ctx *d = lp_create_cfg(w, h, &dc);
        int ok = 1;
        for (int t = 0; t < N; t++) ok &= lp_decode(d, in[t], len[t], dst[t]) == len[t] && !memcmp(dst[t], src + fb * t, fb);
        CHECK(ok && lp_error(d) == LP_OK, "serial decode %dx%d h%d p%d", w, h, hist, panel);
        CHECK(lp_mem_used(d) == lp_decode_mem(w, h, hl, P), "count %zu != lp_decode_mem %zu (%dx%d h%d P%d)", lp_mem_used(d), lp_decode_mem(w, h, hl, P), w, h, hl, P);
        lp_destroy(d);
    }
    if (hl || P) { /* budget one byte short: keyframe refused, nothing allocated for it, later frames refused too */
        lp_config dc = {8, 64, 0, 0, 1, 0, 0, 0, 0, lp_decode_mem(w, h, hl, P) - 1};
        lp_ctx *d = lp_create_cfg(w, h, &dc);
        CHECK(d != NULL, "create under a budget that fits the frame buffers");
        if (d) {
            CHECK(lp_decode(d, in[0], len[0], dst[0]) == 0 && lp_error(d) == LP_E_MEMLIMIT, "keyframe over budget refused (err %d)", lp_error(d));
            CHECK(lp_mem_used(d) <= dc.mem_limit, "count %zu past budget %zu", lp_mem_used(d), dc.mem_limit);
            CHECK(lp_decode(d, in[1], len[1], dst[1]) == 0 && lp_error(d) == LP_E_DATA, "P frame after a refused keyframe");
            lp_destroy(d);
        }
        /* encoder with that budget: a stream that fits it, decoded exactly within it */
        lp_config ec = cfg; ec.mem_limit = dc.mem_limit;
        lp_ctx *e2 = lp_create_cfg(w, h, &ec), *d2 = lp_create_cfg(w, h, &dc);
        int ok = 1; size_t l0 = 0;
        for (int t = 0; t < N; t++) { const size_t l = lp_encode(e2, src + fb * t, enc + cap * t, NULL); if (!t) l0 = l; ok &= l && lp_decode(d2, enc + cap * t, l, dst[t]) == l && !memcmp(dst[t], src + fb * t, fb); }
        CHECK(ok, "stream shaped to the budget decodes under it");
        CHECK(lp_frame_info(enc, l0, &fi) && fi.mem <= dc.mem_limit && lp_mem_used(d2) <= dc.mem_limit, "shaped stream needs %zu, budget %zu", fi.mem, dc.mem_limit);
        lp_destroy(e2); lp_destroy(d2);
    }
    if (!hl && !P && threads > 1) { /* batch: budget for the parent + 2 slots, then for none */
        const size_t one = lp_decode_mem(w, h, 0, 0);
        for (int k = 3; k >= 1; k -= 2) {
            lp_config dc = {8, 64, 0, 0, threads, 0, 0, 0, 0, one * (size_t)k + one / 2};
            lp_ctx *d = lp_create_cfg(w, h, &dc);
            const int r = lp_decode_frames(d, in, len, N, dst);
            int ok = r == N;
            for (int t = 0; t < N; t++) ok &= !memcmp(dst[t], src + fb * t, fb);
            CHECK(ok, "batch decode under a budget of %d contexts", k);
            CHECK(lp_mem_used(d) <= dc.mem_limit, "batch count %zu past budget %zu", lp_mem_used(d), dc.mem_limit);
            lp_destroy(d);
        }
    }
    CHECK(lp_decode_mem(w, h, 21, 0) == 0 && lp_decode_mem(w, h, 0, 33) == 0, "lp_decode_mem rejects out-of-range declarations");
    { lp_config tiny = {8, 64, 0, 0, 1, 0, 0, 0, 0, 1000}; CHECK(lp_create_cfg(w, h, &tiny) == NULL, "create past the budget fails"); }
    lp_destroy(e); free(src); free(enc); free(dec);
}

int main(void) {
    make_canvas();
    test_pack16();
    test_sad();
    test_motion_used();
    int sizes[][2] = {{16, 16}, {17, 9}, {64, 48}, {300, 200}, {33, 100}};
    for (unsigned s = 0; s < sizeof sizes / sizeof *sizes; s++)
        for (int k = 0; k < 5; k++) {
            test_roundtrip(sizes[s][0], sizes[s][1], k, 0, 0, 1);
            test_roundtrip(sizes[s][0], sizes[s][1], k, 1, 0, 1);
            test_roundtrip(sizes[s][0], sizes[s][1], k, 0, 3, 4); /* forced slices, threaded decoder */
        }
    for (unsigned s = 0; s < sizeof sizes / sizeof *sizes; s++)
        for (int k = 0; k < 5; k++) {
            test_batch(sizes[s][0], sizes[s][1], k, 1, 4, 0);
            test_batch(sizes[s][0], sizes[s][1], k, 1, 4, -1);
            test_batch(sizes[s][0], sizes[s][1], k, 0, 3, -1);
        }
    for (unsigned s = 2; s < sizeof sizes / sizeof *sizes; s++) {
        test_hist(sizes[s][0], sizes[s][1], 0, 1, 17);
        test_hist(sizes[s][0], sizes[s][1], 3, 4, 8);  /* tiny store: eviction; threaded slices */
    }
    for (unsigned s = 0; s < sizeof sizes / sizeof *sizes; s++)
        for (int k = 0; k < 5; k++) test_vmap(sizes[s][0], sizes[s][1], k, k & 1 ? 4 : 1);
    for (int k = 0; k < 5; k++) { test_integrity(64, 48, k, 0); test_integrity(300, 200, k, 0); test_integrity(64, 48, k, -1); }
    test_far_ref();
    for (unsigned s = 0; s < sizeof sizes / sizeof *sizes; s++) { test_ibc(sizes[s][0], sizes[s][1], 1, 1); test_ibc(sizes[s][0], sizes[s][1], 3, 4); }
    test_ibc(256, 144, 0, 4);
    for (unsigned s = 0; s < sizeof sizes / sizeof *sizes; s++) for (int alt = 0; alt < 2; alt++) {
        test_split(sizes[s][0], sizes[s][1], 1, 1, alt); test_split(sizes[s][0], sizes[s][1], 3, 4, alt); }
    test_split(256, 144, 0, 4, 0); test_split(256, 144, 0, 4, 1);
    for (unsigned s = 0; s < sizeof sizes / sizeof *sizes; s++) {
        test_memcap(sizes[s][0], sizes[s][1], 0, -1, 4); test_memcap(sizes[s][0], sizes[s][1], 0, 4, 1);
        test_memcap(sizes[s][0], sizes[s][1], 10, -1, 1); test_memcap(sizes[s][0], sizes[s][1], 12, 8, 1);
    }
    printf(fails ? "%d FAILURES\n" : "all tests passed\n", fails);
    return fails != 0;
}
