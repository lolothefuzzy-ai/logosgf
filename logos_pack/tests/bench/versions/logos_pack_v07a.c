/* logos_pack.c — reference implementation v0.7, see include/logos_pack.h */
#include "logos_pack.h"

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#if defined(__SSE2__)
#include <emmintrin.h>
#endif
#if defined(__SSSE3__)
#include <tmmintrin.h>
#define LP_HAVE_SSSE3 1
#endif
#if defined(__AVX2__)
#include <immintrin.h>
#define LP_HAVE_AVX2 1
#endif

#define T 16
#define TP (T * T)
#define TROW (T * 3)          /* bytes per tile row */
#define HDR_BYTES 16
#define MAGIC0 'L'
#define MAGIC1 'P'
#define VERSION 7
#define LP_K_REPEAT 6         /* header stream only: repeat previous entry */
static void init_tabs(void);

struct lp_ctx {
    int w, h, pw, ph, tx, ty;
    size_t stride;
    uint8_t *cur, *ref;       /* padded RGB24 */
    int16_t *mvx, *mvy;       /* per-tile vector of the frame being coded */
    uint16_t *hist;           /* 256x256 vector histogram (encoder) */
    uint8_t *hbuf, *mbuf, *lbuf; /* encoder stream scratch: headers, MSB (rANS), LSB (raw) */
    uint32_t *sym; size_t nsym, msz; /* encoder: queued MSB symbols (cum | freq << 16) */
    uint8_t (*rowres)[3][TP]; int nrow; /* residuals of the payload tiles of the current tile row */
    int have_ref;
    int dom_x, dom_y;         /* dominant vector of previous frame (encoder) */
    uint32_t cnt[108][16];     /* v0.7 model: symbol counts per context */
    uint16_t freq[108][16], cum[108][17], cost[108][16];
    uint8_t slot0[108][64];    /* decoder: first symbol whose range reaches slot block (slot >> 6) */
    uint8_t dirty[108];
    uint8_t *pkind, *ckind;   /* encoder: per-tile base kind of the previous / current frame (fast mode) */
    int frame_no, cc_prev_pct; /* encoder: frames coded since key; % of payload tiles cross-channel last frame */
    lp_config cfg;
};

#if defined(__GNUC__) || defined(__clang__)
static inline int bitlen8(unsigned v) { return v ? 32 - __builtin_clz(v) : 0; }
#else
static inline int bitlen8(unsigned v) { int n = 0; while (v) { n++; v >>= 1; } return n; }
#endif
static inline uint8_t unzz(uint8_t z) { return (uint8_t)((z >> 1) ^ (uint8_t)(-(int)(z & 1))); }
static inline int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

/* ---------------- 16-value bitplane pack ---------------- */
void lp_pack16_scalar(const uint8_t v[16], int w, uint8_t *out) {
    for (int b = 0; b < w; b++) {
        unsigned m = 0;
        for (int i = 0; i < 16; i++) m |= (unsigned)((v[i] >> b) & 1u) << i;
        out[2 * b] = (uint8_t)m;
        out[2 * b + 1] = (uint8_t)(m >> 8);
    }
}
void lp_unpack16_scalar(const uint8_t *in, int w, uint8_t v[16]) {
    memset(v, 0, 16);
    for (int b = 0; b < w; b++) {
        unsigned m = in[2 * b] | (unsigned)in[2 * b + 1] << 8;
        for (int i = 0; i < 16; i++) v[i] |= (uint8_t)(((m >> i) & 1u) << b);
    }
}
#ifdef LP_HAVE_SSSE3
void lp_pack16(const uint8_t v[16], int w, uint8_t *out) {
    __m128i x = _mm_loadu_si128((const __m128i *)v);
    for (int b = 0; b < w; b++) {
        int m = _mm_movemask_epi8(_mm_slli_epi64(x, 7 - b)); /* bit b of each byte -> MSB */
        out[2 * b] = (uint8_t)m;
        out[2 * b + 1] = (uint8_t)(m >> 8);
    }
}
void lp_unpack16(const uint8_t *in, int w, uint8_t v[16]) {
    const __m128i spread = _mm_setr_epi8(0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1);
    const __m128i sel = _mm_setr_epi8(1, 2, 4, 8, 16, 32, 64, (char)128, 1, 2, 4, 8, 16, 32, 64, (char)128);
    __m128i acc = _mm_setzero_si128();
    for (int b = 0; b < w; b++) {
        int m = in[2 * b] | in[2 * b + 1] << 8;
        __m128i y = _mm_shuffle_epi8(_mm_set1_epi16((short)m), spread);
        y = _mm_cmpeq_epi8(_mm_and_si128(y, sel), sel);
        acc = _mm_or_si128(acc, _mm_and_si128(y, _mm_set1_epi8((char)(1 << b))));
    }
    _mm_storeu_si128((__m128i *)v, acc);
}
#else
void lp_pack16(const uint8_t v[16], int w, uint8_t *out) { lp_pack16_scalar(v, w, out); }
void lp_unpack16(const uint8_t *in, int w, uint8_t v[16]) { lp_unpack16_scalar(in, w, v); }
#endif

/* ---------------- SAD of a 16x16 RGB tile (48 bytes x 16 rows) ---------------- */
unsigned lp_sad_tile_scalar(const uint8_t *a, const uint8_t *b, size_t stride) {
    unsigned s = 0;
    for (int y = 0; y < T; y++, a += stride, b += stride)
        for (int i = 0; i < TROW; i++) s += (unsigned)abs(a[i] - b[i]);
    return s;
}
#ifdef LP_HAVE_AVX2
unsigned lp_sad_tile(const uint8_t *a, const uint8_t *b, size_t stride) {
    __m256i acc = _mm256_setzero_si256();
    __m128i acc2 = _mm_setzero_si128();
    for (int y = 0; y < T; y++, a += stride, b += stride) {
        acc = _mm256_add_epi64(acc, _mm256_sad_epu8(_mm256_loadu_si256((const __m256i *)a),
                                                    _mm256_loadu_si256((const __m256i *)b)));
        acc2 = _mm_add_epi64(acc2, _mm_sad_epu8(_mm_loadu_si128((const __m128i *)(a + 32)),
                                                _mm_loadu_si128((const __m128i *)(b + 32))));
    }
    __m128i s = _mm_add_epi64(_mm_add_epi64(_mm256_castsi256_si128(acc), _mm256_extracti128_si256(acc, 1)), acc2);
    return (unsigned)(_mm_cvtsi128_si64(s) + _mm_extract_epi64(s, 1));
}
#else
unsigned lp_sad_tile(const uint8_t *a, const uint8_t *b, size_t stride) { return lp_sad_tile_scalar(a, b, stride); }
#endif

/* ---------------- context ---------------- */
lp_ctx *lp_create_cfg(int width, int height, const lp_config *cfg) {
    if (width <= 0 || height <= 0 || width > 65535 || height > 65535) return NULL;
    init_tabs();
    lp_ctx *c = (lp_ctx *)calloc(1, sizeof *c);
    if (!c) return NULL;
    c->w = width; c->h = height;
    c->pw = (width + T - 1) / T * T; c->ph = (height + T - 1) / T * T;
    c->tx = c->pw / T; c->ty = c->ph / T;
    c->stride = (size_t)c->pw * 3;
    size_t n = c->stride * c->ph, nt = (size_t)c->tx * c->ty;
    c->cur = (uint8_t *)malloc(n + 32); /* +32: SIMD loads may read past last row end */
    c->ref = (uint8_t *)malloc(n + 32);
    c->mvx = (int16_t *)calloc(nt, sizeof *c->mvx);
    c->mvy = (int16_t *)calloc(nt, sizeof *c->mvy);
    c->hist = (uint16_t *)calloc(256 * 256, sizeof *c->hist);
    c->pkind = (uint8_t *)malloc(nt); c->ckind = (uint8_t *)malloc(nt);
    if (c->pkind) memset(c->pkind, 0xFF, nt);
    c->cc_prev_pct = 50;
    c->hbuf = (uint8_t *)malloc(nt * 3 + 16);
    c->msz = nt * (3 * TP + 48) * 2 + 64;
    c->mbuf = (uint8_t *)malloc(c->msz);
    c->lbuf = (uint8_t *)malloc(nt * 3 * TP + 16);
    c->sym = (uint32_t *)malloc(nt * (3 * TP + 48) * sizeof *c->sym);
    c->rowres = malloc((size_t)c->tx * sizeof *c->rowres);
    if (!c->cur || !c->ref || !c->mvx || !c->mvy || !c->hist || !c->pkind || !c->ckind || !c->hbuf || !c->mbuf || !c->lbuf || !c->sym || !c->rowres) { lp_destroy(c); return NULL; }
    memset(c->cur + n, 0, 32); memset(c->ref + n, 0, 32);
    c->cfg.search_range = 8; c->cfg.global_range = 64;
    if (cfg) c->cfg = *cfg;
    if (c->cfg.search_range > 32) c->cfg.search_range = 32;
    if (c->cfg.global_range > 512) c->cfg.global_range = 512;
    return c;
}
lp_ctx *lp_create(int width, int height) { return lp_create_cfg(width, height, NULL); }
void lp_destroy(lp_ctx *c) {
    if (!c) return;
    free(c->cur); free(c->ref); free(c->mvx); free(c->mvy); free(c->hist); free(c->pkind); free(c->ckind);
    free(c->hbuf); free(c->mbuf); free(c->lbuf); free(c->sym); free(c->rowres); free(c);
}
void lp_reset(lp_ctx *c) { c->have_ref = 0; c->dom_x = c->dom_y = 0; }

size_t lp_max_frame_bytes(int width, int height) {
    size_t tiles = (size_t)((width + T - 1) / T) * ((height + T - 1) / T);
    return HDR_BYTES + (tiles + 7) / 8 + 8 + tiles * (3 + (3 * TP + 48) * 2 + 3 * TP) + 64;
}

static void load_padded(lp_ctx *c, const uint8_t *rgb) {
    for (int y = 0; y < c->ph; y++) {
        int sy = y < c->h ? y : c->h - 1;
        uint8_t *d = c->cur + (size_t)y * c->stride;
        memcpy(d, rgb + (size_t)sy * c->w * 3, (size_t)c->w * 3);
        for (int x = c->w; x < c->pw; x++) memcpy(d + x * 3, d + (c->w - 1) * 3, 3);
    }
}

/* motion-compensated fetch of a 16x16 tile from ref at pixel (X,Y) (may be out of frame -> clamp) */
static void fetch(const lp_ctx *c, int X, int Y, uint8_t blk[T * TROW]) {
    if (X >= 0 && Y >= 0 && X + T <= c->pw && Y + T <= c->ph) {
        for (int y = 0; y < T; y++) memcpy(blk + y * TROW, c->ref + (size_t)(Y + y) * c->stride + (size_t)X * 3, TROW);
        return;
    }
    for (int y = 0; y < T; y++) {
        const uint8_t *row = c->ref + (size_t)clampi(Y + y, 0, c->ph - 1) * c->stride;
        for (int x = 0; x < T; x++) memcpy(blk + y * TROW + x * 3, row + (size_t)clampi(X + x, 0, c->pw - 1) * 3, 3);
    }
}

static int tile_eq_blk(const lp_ctx *c, int x0, int y0, const uint8_t *blk) {
    for (int y = 0; y < T; y++)
        if (memcmp(c->cur + (size_t)(y0 + y) * c->stride + (size_t)x0 * 3, blk + y * TROW, TROW)) return 0;
    return 1;
}

/* deinterleave the tile (with a zero/neighbour border for MED/LEFT) and its co-located reference */
static void tile_planes(const lp_ctx *c, int x0, int y0, uint8_t P[3][17][17], uint8_t Rf[3][TP]) {
    for (int y = -1; y < T; y++) {
        int Y = y0 + y;
        for (int x = -1; x < T; x++) {
            int X = x0 + x;
            int in = X >= 0 && Y >= 0;
            const uint8_t *s = in ? c->cur + (size_t)Y * c->stride + (size_t)X * 3 : NULL;
            for (int ch = 0; ch < 3; ch++) P[ch][y + 1][x + 1] = in ? s[ch] : 0;
            if (x >= 0 && y >= 0)
                for (int ch = 0; ch < 3; ch++) Rf[ch][y * T + x] = c->ref[(size_t)Y * c->stride + (size_t)X * 3 + ch];
        }
    }
}

static void mc_residual(const lp_ctx *c, int x0, int y0, const uint8_t *blk, uint8_t r[3][TP]) {
    for (int y = 0; y < T; y++) {
        const uint8_t *s = c->cur + (size_t)(y0 + y) * c->stride + (size_t)x0 * 3, *b = blk + y * TROW;
        for (int x = 0; x < T; x++)
            for (int ch = 0; ch < 3; ch++) r[ch][y * T + x] = (uint8_t)(s[x * 3 + ch] - b[x * 3 + ch]);
    }
}

static inline uint8_t zz8(uint8_t d) { return (uint8_t)((uint8_t)(d << 1) ^ (uint8_t)((int8_t)d >> 7)); }

/* branch-free residuals over planes; MED = median(a, b, a+b-c) */
static void residual_planes(int op, uint8_t P[3][17][17], uint8_t Rf[3][TP], uint8_t r[3][TP]) {
    for (int ch = 0; ch < 3; ch++)
        for (int y = 0; y < T; y++)
            for (int x = 0; x < T; x++) {
                int v = P[ch][y + 1][x + 1], o;
                switch (op) {
                case LP_OP_TSUB: o = (uint8_t)(v - Rf[ch][y * T + x]); break;
                case LP_OP_TXOR: o = v ^ Rf[ch][y * T + x]; break;
                case LP_OP_LEFT: o = (uint8_t)(v - P[ch][y + 1][x]); break;
                default: {
                    int a = P[ch][y + 1][x], b = P[ch][y][x + 1], cc = P[ch][y][x];
                    int mn = a < b ? a : b, mx = a < b ? b : a, g = a + b - cc;
                    int pr = g < mn ? mn : (g > mx ? mx : g);
                    o = (uint8_t)(v - pr);
                }
                }
                r[ch][y * T + x] = (uint8_t)o;
            }
}


/* ---------------- bit writer / reader for the width stream (LSB first) ---------------- */
typedef struct { uint8_t *p; uint64_t acc; int n; } bw_t;
static inline void bw_put(bw_t *b, unsigned v, int bits) { /* bits <= 25 */
    b->acc |= (uint64_t)v << b->n; b->n += bits;
    if (b->n >= 32) { const uint32_t w = (uint32_t)b->acc; memcpy(b->p, &w, 4); b->p += 4; b->acc >>= 32; b->n -= 32; }
}
static inline void bw_flush(bw_t *b) { while (b->n > 0) { *b->p++ = (uint8_t)b->acc; b->acc >>= 8; b->n -= 8; } b->acc = 0; b->n = 0; }
typedef struct { const uint8_t *p, *end; uint64_t acc; int n; int bad; } br_t;
static inline void br_fill(br_t *b) { /* top up to >= 56 bits when 8 bytes are available */
    if (b->n < 32 && b->end - b->p >= 8) {
        uint64_t w; memcpy(&w, b->p, 8);
        const int take = (63 - b->n) >> 3;
        b->acc |= (w & (~0ull >> (64 - 8 * take))) << b->n;
        b->p += take; b->n += 8 * take;
    }
}
static inline unsigned br_get(br_t *b, int bits) {
    if (b->n < bits && b->end - b->p >= 8) {
        uint64_t w; memcpy(&w, b->p, 8);
        const int take = (63 - b->n) >> 3;
        b->acc |= (take == 8 ? w : (w & ((1ull << (8 * take)) - 1))) << b->n;
        b->p += take; b->n += 8 * take;
    }
    while (b->n < bits) {
        if (b->p >= b->end) { b->bad = 1; return 0; }
        b->acc |= (uint64_t)*b->p++ << b->n; b->n += 8;
    }
    unsigned v = (unsigned)(b->acc & ((1u << bits) - 1));
    b->acc >>= bits; b->n -= bits;
    return v;
}

#ifdef LP_DUMP
#include <stdio.h>
FILE *lp_resf, *lp_candf; int lp_dump_frame; int lp_cand[24]; uint8_t lp_dump_hdr[12]; /* frame lo/hi, tx lo/hi, ty lo/hi, kind, arg */
#endif
#ifdef LP_DUMP
#define CAND(i, v) do { if ((int)(v) < lp_cand[i]) lp_cand[i] = (int)(v); } while (0)
#else
#define CAND(i, v) ((void)0)
#endif
/* ---------------- v0.7 payload: MSB/LSB deinterleave + heat-context rANS ----------------
   Per value v (zigzag residual byte; raw XOR byte for TXOR), b = bit length of v:
     MSB stream : symbol s (16-ary): v=0 -> 0, v=1 -> 1, b>=2 -> 2(b-1) + bit (b-2) of v; plus one binary
                  zero flag per 4x4 block and channel (values of zero blocks are not coded).
                  rANS, 8 interleaved 32-bit states, 12-bit probabilities, one table per context.
     LSB stream : the b-2 bits of v below that, raw (LSB-first bit writer), decoded as a separate pass.
   Value context = heat q x base: q = heatq(m[left] + m[top] + m[topleft]/2) within the tile and channel,
   base = 0 for G, 1 + min(bitlen(m_G at the same pixel), 4) for R and B, where m = magnitude implied by the
   MSB symbol alone ((value with raw bits zero + 1) >> 1). 96 value contexts + 12 flag contexts.
   Tables are never transmitted: symbol counts per context are reset to a fixed prior on keyframes,
   halved at the start of every other frame, and renormalised at the end of every tile row, identically
   in encoder and decoder. Payload tiles of a row are coded in groups of KT = 4 (see code_group), so the
   decoder runs independent context chains per tile. */
#define NQ 16
#define NB 6
#define NCTXV (NQ * NB)  /* value contexts */
#define NCTX (NCTXV + 12) /* + zero-block flag contexts */
#define NS 16
#define PSCALE 12
#define PTOT (1u << PSCALE)
#define RANS_L (1u << 23)
#define NST 8                /* interleaved rANS states */
#define KT 4                 /* payload tiles of a tile row coded in lockstep */

static uint8_t hq_tab[512], bq_tab[256], sym_tab[256], nraw_tab[256], snr_tab[NS], sbase_tab[NS], msym_tab[NS], mv_tab[256];
static int tabs_ready;
static void init_tabs(void) {
    if (tabs_ready) return;
    for (unsigned a = 0; a < 512; a++) {
        int q = 0;
        if (a) { int b = bitlen8(a); q = 2 * b - 1 + (b >= 2 ? (int)((a >> (b - 2)) & 1) : 0); if (q > NQ - 1) q = NQ - 1; }
        hq_tab[a] = (uint8_t)q;
    }
    for (int v = 0; v < 256; v++) {
        int b = bitlen8((unsigned)v), m = (v + 1) >> 1, bm = bitlen8((unsigned)m);
        sym_tab[v] = (uint8_t)(b < 2 ? b : 2 * (b - 1) + ((v >> (b - 2)) & 1));
        nraw_tab[v] = (uint8_t)(b < 2 ? 0 : b - 2);
        bq_tab[v] = (uint8_t)(1 + (bm > 4 ? 4 : bm)); /* indexed by m (0..128) */
    }
    for (int s = 0; s < NS; s++) {
        snr_tab[s] = (uint8_t)(s < 2 ? 0 : s / 2 - 1);
        sbase_tab[s] = (uint8_t)(s < 2 ? s : (2 | (s & 1)) << (s / 2 - 1));
        msym_tab[s] = (uint8_t)((sbase_tab[s] + 1) >> 1);
    }
    for (int v = 0; v < 256; v++) mv_tab[v] = msym_tab[sym_tab[v]];
    tabs_ready = 1;
}
static inline int sym_bits(int s) { return s < 2 ? s : s / 2 + 1; } /* bit length of the symbol's values */

static void model_prior(lp_ctx *c) {
    for (int ctx = NCTXV; ctx < NCTX; ctx++) {
        for (int s = 0; s < NS; s++) c->cnt[ctx][s] = s < 2 ? 16 : 1;
        c->dirty[ctx] = 1;
    }
    for (int ctx = 0; ctx < NCTXV; ctx++) {
        int bh = (ctx % NQ + 1) / 2; /* heat q ~ 2*bitlen - 1 */
        for (int s = 0; s < NS; s++) {
            int d = sym_bits(s) - bh; d = d < 0 ? -d : d;
            int w = 64 >> (2 * d > 6 ? 6 : 2 * d);
            if (s >= 2) w >>= 1;
            c->cnt[ctx][s] = (uint32_t)(w ? w : 1);
        }
        c->dirty[ctx] = 1;
    }
}
static void model_renorm(lp_ctx *c, int enc) {
    for (int ctx = 0; ctx < NCTX; ctx++) {
        uint32_t *n = c->cnt[ctx];
        uint64_t tot = 0;
        for (int s = 0; s < NS; s++) tot += n[s];
        if (tot > (1u << 16)) { tot = 0; for (int s = 0; s < NS; s++) { n[s] = (n[s] + 1) >> 1; tot += n[s]; } }
        uint32_t f[NS], sum = 0; int mx = 0;
        for (int s = 0; s < NS; s++) {
            f[s] = (uint32_t)((uint64_t)n[s] * PTOT / tot);
            if (!f[s]) f[s] = 1;
            sum += f[s];
            if (f[s] > f[mx]) mx = s;
        }
        f[mx] = f[mx] + PTOT - sum; /* f[mx] >= PTOT/NS > NS, stays >= 1 */
        uint16_t *cu = c->cum[ctx];
        cu[0] = 0;
        for (int s = 0; s < NS; s++) { c->freq[ctx][s] = (uint16_t)f[s]; cu[s + 1] = (uint16_t)(cu[s] + f[s]); }
        for (int b = 0, s = 0; b < 64; b++) { while (cu[s + 1] <= (unsigned)b << 6) s++; c->slot0[ctx][b] = (uint8_t)s; }
        if (enc)
            for (int s = 0; s < NS; s++) /* encoder cost in 1/16 bit: -log2(p) + raw bits */
                c->cost[ctx][s] = (uint16_t)(16.0 * (PSCALE - log2((double)f[s])) + 0.5) + (uint16_t)(16 * (s < 2 ? 0 : s / 2 - 1));
    }
}
static void model_frame_start(lp_ctx *c, int key, int enc) {
    if (key) model_prior(c);
    else
        for (int ctx = 0; ctx < NCTX; ctx++) {
            for (int s = 0; s < NS; s++) c->cnt[ctx][s] = (c->cnt[ctx][s] + 1) >> 1;
            c->dirty[ctx] = 1;
        }
    model_renorm(c, enc);
}

/* Magnitudes m = msym(s) live in a 17x17 array with a zero top row / left column (index MP(i)), so the
   heat neighbourhood is branch-free. */
#define MS 17
#define MP(i) (((i) >> 4) * MS + ((i) & 15) + MS + 1)
#define BI(b, j) (((((b) >> 2) * 4 + ((j) >> 2)) << 4) + ((b) & 3) * 4 + ((j) & 3)) /* block b, pixel j -> raster */
typedef uint8_t mag_t[MS * MS];
static inline int ctx_p(const uint8_t *m, int base, int p) {
    return base * NQ + hq_tab[m[p - 1] + m[p - MS] + (m[p - MS - 1] >> 1)];
}
/* zero-block flag context: left / top flag of this channel (1 outside the tile) x G's flag (R, B) or none (G) */
static inline int fctx(const uint8_t *z, const uint8_t *gz, int b) {
    const int L = (b & 3) ? z[b - 1] : 1, U = b >= 4 ? z[b - 4] : 1;
    return NCTXV + (L + 2 * U) * 3 + (gz ? gz[b] : 2);
}
static inline void mag_fill(uint8_t *m, const uint8_t *v) {
    memset(m, 0, MS);
    for (int y = 0; y < T; y++) {
        uint8_t *row = m + (y + 1) * MS;
        row[0] = 0;
        for (int x = 0; x < T; x++) row[x + 1] = mv_tab[v[y * T + x]];
    }
}
static inline void zero_flags(const uint8_t *v, uint8_t *z) {
    for (int by = 0; by < 4; by++)
        for (int bx = 0; bx < 4; bx++) {
            unsigned o = 0;
            for (int y = 0; y < 4; y++) { uint32_t w; memcpy(&w, v + (by * 4 + y) * T + bx * 4, 4); o |= w; }
            z[by * 4 + bx] = o == 0;
        }
}
/* encoder cost (1/16 bit) of one tile channel: zero-block flags + symbols + raw bits of non-zero blocks */
static int chan_cost(const lp_ctx *c, const uint8_t *v, const uint8_t *mg, const uint8_t *gz, uint8_t *m, uint8_t *z) {
    mag_fill(m, v);
    zero_flags(v, z);
    const uint16_t *ct = &c->cost[0][0];
    int cost = 0;
    for (int b = 0; b < 16; b++) cost += ct[fctx(z, gz, b) * NS + z[b]];
    uint16_t a[TP];
    for (int y = 0; y < T; y++) {
        const uint8_t *l = m + (y + 1) * MS, *u = m + y * MS + 1, *ul = m + y * MS;
        for (int x = 0; x < T; x++) a[y * T + x] = (uint16_t)(l[x] + u[x] + (ul[x] >> 1));
    }
    for (int y = 0; y < T; y++) {
        const uint8_t *g = mg ? mg + (y + 1) * MS + 1 : NULL;
        for (int bx = 0; bx < 4; bx++) {
            if (z[(y >> 2) * 4 + bx]) continue;
            for (int x = bx * 4; x < bx * 4 + 4; x++) {
                const int i = y * T + x;
                cost += ct[((g ? bq_tab[g[x]] : 0) * NQ + hq_tab[a[i]]) * NS + sym_tab[v[i]]];
            }
        }
    }
    return cost;
}

/* Branch-and-bound candidate evaluation with the real coder's cost: finish the residual and add the cost
   channel by channel (G first; R/B use G for cross-channel and for context). Abandon once off + partial >= best. */
static int eval_bounded(const lp_ctx *c, uint8_t d[3][TP], int is_xor, int cc, uint8_t out[3][TP], int off, int best) {
    static const int ord[3] = {1, 0, 2};
    mag_t m[3];
    uint8_t z[3][16];
    int tot = off;
    for (int oi = 0; oi < 3; oi++) {
        const int ch = ord[oi];
        if (is_xor) memcpy(out[ch], d[ch], TP);
        else if (ch == 1) for (int i = 0; i < TP; i++) out[1][i] = zz8(d[1][i]);
        else for (int i = 0; i < TP; i++) out[ch][i] = zz8((uint8_t)(d[ch][i] - (cc ? d[1][i] : 0)));
        tot += ch == 1 ? chan_cost(c, out[1], NULL, NULL, m[1], z[1]) : chan_cost(c, out[ch], m[1], z[1], m[ch], z[ch]);
        if (tot >= best) return INT_MAX;
    }
    return tot;
}

/* Symbol order of a group of k <= KT payload tiles of one tile row (tiles t = 0..k-1, blocks b = 0..15 in
   raster order, pixels j = 0..15 of a block in raster order -- block-raster order keeps left/top causal):
     1. G flags      : for b, for t
     2. G values     : for b, for j, for t with G block b non-zero
     3. R, B flags   : for b, for t: R, B
     4. R, B values  : for b, for j, for t: R (if R block non-zero), B (if B block non-zero)
   rANS state of a symbol: G and R of tile t -> state t, B of tile t -> state 4 + t (8 states).
   LSB stream: raw low bits of every value in the order of 2 then 4 (values of zero blocks have none). */
#define QSYM(CTX, S, ST) do { const int q_ = (CTX), s_ = (S); \
        c->sym[c->nsym++] = (uint32_t)c->cum[q_][s_] | (uint32_t)c->freq[q_][s_] << 12 | (uint32_t)(ST) << 25; \
        c->cnt[q_][s_]++; } while (0)
static inline void put_lsb(bw_t *lb, unsigned v) { const int nr = nraw_tab[v]; bw_put(lb, v & ((1u << nr) - 1), nr); }
static void code_group(lp_ctx *c, uint8_t (*r)[3][TP], int k, bw_t *lb) {
    mag_t m[KT][3];
    uint8_t z[KT][3][16];
    for (int t = 0; t < k; t++)
        for (int ch = 0; ch < 3; ch++) { mag_fill(m[t][ch], r[t][ch]); zero_flags(r[t][ch], z[t][ch]); }
    for (int b = 0; b < 16; b++)
        for (int t = 0; t < k; t++) QSYM(fctx(z[t][1], NULL, b), z[t][1][b], t);
    for (int b = 0; b < 16; b++)
        for (int j = 0; j < 16; j++)
            for (int t = 0; t < k; t++)
                if (!z[t][1][b]) { const int i = BI(b, j); QSYM(ctx_p(m[t][1], 0, MP(i)), sym_tab[r[t][1][i]], t); }
    for (int b = 0; b < 16; b++)
        for (int t = 0; t < k; t++) {
            QSYM(fctx(z[t][0], z[t][1], b), z[t][0][b], t);
            QSYM(fctx(z[t][2], z[t][1], b), z[t][2][b], 4 + t);
        }
    for (int b = 0; b < 16; b++)
        for (int j = 0; j < 16; j++)
            for (int t = 0; t < k; t++) {
                const int i = BI(b, j), p = MP(i), bq = bq_tab[m[t][1][p]];
                if (!z[t][0][b]) QSYM(ctx_p(m[t][0], bq, p), sym_tab[r[t][0][i]], t);
                if (!z[t][2][b]) QSYM(ctx_p(m[t][2], bq, p), sym_tab[r[t][2][i]], 4 + t);
            }
    for (int b = 0; b < 16; b++)
        for (int j = 0; j < 16; j++)
            for (int t = 0; t < k; t++) put_lsb(lb, r[t][1][BI(b, j)]);
    for (int b = 0; b < 16; b++)
        for (int j = 0; j < 16; j++)
            for (int t = 0; t < k; t++) { const int i = BI(b, j); put_lsb(lb, r[t][0][i]); put_lsb(lb, r[t][2][i]); }
}
static void code_row(lp_ctx *c, bw_t *lb) {
    for (int g = 0; g < c->nrow; g += KT) code_group(c, c->rowres + g, c->nrow - g < KT ? c->nrow - g : KT, lb);
    c->nrow = 0;
}

/* encoder: rANS-encode the queued symbols backwards into buf[0..cap), return start pointer */
static uint8_t *rans_encode(const uint32_t *sym, size_t n, uint8_t *buf, size_t cap) {
    uint8_t *ptr = buf + cap;
    uint32_t x[NST];
    for (int k = 0; k < NST; k++) x[k] = RANS_L;
    for (size_t j = n; j-- > 0;) {
        const uint32_t e = sym[j], st = e & 0xFFF, fr = (e >> 12) & 0x1FFF;
        uint32_t *xs = &x[e >> 25];
        const uint32_t xmax = ((RANS_L >> PSCALE) << 8) * fr;
        while (*xs >= xmax) { *--ptr = (uint8_t)*xs; *xs >>= 8; }
        *xs = ((*xs / fr) << PSCALE) + (*xs % fr) + st;
    }
    for (int k = NST - 1; k >= 0; k--) { ptr -= 4; ptr[0] = (uint8_t)x[k]; ptr[1] = (uint8_t)(x[k] >> 8); ptr[2] = (uint8_t)(x[k] >> 16); ptr[3] = (uint8_t)(x[k] >> 24); }
    return ptr;
}

typedef struct { const uint8_t *p, *end; uint32_t x[NST]; int bad; } rd_t;
static int rd_init(rd_t *d, const uint8_t *p, const uint8_t *end) {
    d->bad = 0;
    for (int k = 0; k < NST; k++) {
        if (end - p < 4) return 0;
        d->x[k] = (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
        p += 4;
    }
    d->p = p; d->end = end;
    return 1;
}
static inline int find_sym(const uint16_t *cu, uint32_t slot, int s0) {
#if defined(__SSE2__)
    /* s = number of cum[1..15] <= slot (cum[16] = PTOT > slot): two 8x16-bit compares + popcount */
    const __m128i sl = _mm_set1_epi16((short)(slot + 1));
    const __m128i a = _mm_loadu_si128((const __m128i *)(cu + 1)), b = _mm_loadu_si128((const __m128i *)(cu + 9));
    const unsigned ma = (unsigned)_mm_movemask_epi8(_mm_cmpgt_epi16(sl, a));
    const unsigned mb = (unsigned)_mm_movemask_epi8(_mm_cmpgt_epi16(sl, b)) & 0x3FFF;
    (void)s0;
    return (__builtin_popcount(ma) + __builtin_popcount(mb)) >> 1;
#else
    int s = s0;
    while (cu[s + 1] <= slot) s++;
    return s;
#endif
}
/* one MSB symbol; 'checked' = 0 only when the caller guaranteed >= 2 readable bytes per symbol */
#if defined(__GNUC__) || defined(__clang__)
#define LP_INLINE static inline __attribute__((always_inline))
#else
#define LP_INLINE static inline
#endif
LP_INLINE int dsym(lp_ctx *c, uint32_t *x, const uint8_t **mpp, const uint8_t *end, int *bad, int ctx, const int checked) {
    const uint16_t *cu = c->cum[ctx];
    uint32_t X = *x;
    const uint32_t sl = X & (PTOT - 1);
    const int s = find_sym(cu, sl, c->slot0[ctx][sl >> 6]);
    const uint8_t *mp = *mpp;
    X = (uint32_t)(cu[s + 1] - cu[s]) * (X >> PSCALE) + sl - cu[s];
    if (!checked) {
        const uint32_t n1 = X < RANS_L; X = (X << (8 * n1)) | (mp[0] & (0u - n1)); mp += n1;
        const uint32_t n2 = X < RANS_L; X = (X << (8 * n2)) | (mp[0] & (0u - n2)); mp += n2;
    } else
        while (X < RANS_L) {
            if (mp >= end) { *bad = 1; break; }
            X = (X << 8) | *mp++;
        }
    *mpp = mp; *x = X;
    c->cnt[ctx][s]++;
    return s;
}
/* decoder: MSB symbols of a group (order as code_group); r receives symbols (0 in zero blocks) */
LP_INLINE int decode_group_impl(lp_ctx *c, rd_t *d, uint8_t (*r)[3][TP], int k, const int checked) {
    mag_t m[KT][3];
    uint8_t z[KT][3][16];
    uint32_t x[NST];
    memcpy(x, d->x, sizeof x);
    const uint8_t *mp = d->p, *end = d->end;
    int bad = 0;
    memset(m, 0, sizeof m);
    memset(r, 0, (size_t)k * sizeof *r);
    for (int b = 0; b < 16; b++)
        for (int t = 0; t < k; t++) { const int s = dsym(c, &x[t], &mp, end, &bad, fctx(z[t][1], NULL, b), checked); z[t][1][b] = (uint8_t)(s != 0); bad |= s > 1; }
    for (int b = 0; b < 16; b++)
        for (int j = 0; j < 16; j++) {
            const int i = BI(b, j), p = MP(i);
            for (int t = 0; t < k; t++)
                if (!z[t][1][b]) { const int s = dsym(c, &x[t], &mp, end, &bad, ctx_p(m[t][1], 0, p), checked); r[t][1][i] = (uint8_t)s; m[t][1][p] = msym_tab[s]; }
        }
    for (int b = 0; b < 16; b++)
        for (int t = 0; t < k; t++) {
            const int s0 = dsym(c, &x[t], &mp, end, &bad, fctx(z[t][0], z[t][1], b), checked);
            z[t][0][b] = (uint8_t)(s0 != 0);
            const int s2 = dsym(c, &x[4 + t], &mp, end, &bad, fctx(z[t][2], z[t][1], b), checked);
            z[t][2][b] = (uint8_t)(s2 != 0);
            bad |= (s0 | s2) > 1;
        }
    for (int b = 0; b < 16; b++)
        for (int j = 0; j < 16; j++) {
            const int i = BI(b, j), p = MP(i);
            for (int t = 0; t < k; t++) {
                const int bq = bq_tab[m[t][1][p]];
                if (!z[t][0][b]) { const int s = dsym(c, &x[t], &mp, end, &bad, ctx_p(m[t][0], bq, p), checked); r[t][0][i] = (uint8_t)s; m[t][0][p] = msym_tab[s]; }
                if (!z[t][2][b]) { const int s = dsym(c, &x[4 + t], &mp, end, &bad, ctx_p(m[t][2], bq, p), checked); r[t][2][i] = (uint8_t)s; m[t][2][p] = msym_tab[s]; }
            }
        }
    memcpy(d->x, x, sizeof x);
    d->p = mp;
    d->bad |= bad;
    return !d->bad;
}
static int decode_group(lp_ctx *c, rd_t *d, uint8_t (*r)[3][TP], int k) {
    if (d->end - d->p >= 2 * k * (3 * TP + 48) + 8) return decode_group_impl(c, d, r, k, 0);
    return decode_group_impl(c, d, r, k, 1);
}
/* LSB pass over a decoded group (order as code_group): symbols -> values */
static int lsb_pass(br_t *lb, uint8_t (*r)[3][TP], int k) {
    for (int b = 0; b < 16; b++)
        for (int j = 0; j < 16; j++) {
            const int i = BI(b, j);
            br_fill(lb);
            for (int t = 0; t < k; t++) { const int s = r[t][1][i]; r[t][1][i] = (uint8_t)(sbase_tab[s] | br_get(lb, snr_tab[s])); }
        }
    for (int b = 0; b < 16; b++)
        for (int j = 0; j < 16; j++) {
            const int i = BI(b, j);
            br_fill(lb);
            for (int t = 0; t < k; t++) {
                const int s0 = r[t][0][i], s2 = r[t][2][i];
                r[t][0][i] = (uint8_t)(sbase_tab[s0] | br_get(lb, snr_tab[s0]));
                r[t][2][i] = (uint8_t)(sbase_tab[s2] | br_get(lb, snr_tab[s2]));
            }
        }
    return !lb->bad;
}

/* ---------------- header stream with persistence (run of repeated entries) ---------------- */
typedef struct { uint8_t *p; uint8_t last[3]; int last_len, run; } hw_t;
static void hw_flush(hw_t *h) {
    while (h->run > 0) {
        int n = h->run > 271 ? 271 : h->run;
        if (n <= 15) *h->p++ = (uint8_t)(LP_K_REPEAT << 4 | (n - 1));
        else { *h->p++ = (uint8_t)(LP_K_REPEAT << 4 | 15); *h->p++ = (uint8_t)(n - 16); }
        h->run -= n;
    }
}
static void hw_put(hw_t *h, const uint8_t *e, int len) {
    if (h->last_len == len && !memcmp(h->last, e, (size_t)len)) { h->run++; return; }
    hw_flush(h);
    memcpy(h->p, e, (size_t)len); h->p += len;
    memcpy(h->last, e, (size_t)len); h->last_len = len;
}
typedef struct { const uint8_t *p, *end; uint8_t last[3]; int last_len, rep; } hr_t;
static int entry_len(uint8_t b) { int k = (b >> 4) & 7; return (k == LP_K_COPYMV || k == LP_K_MCRESMV) ? 3 : 1; }
static const uint8_t *hr_next(hr_t *h) {
    if (h->rep > 0) { h->rep--; return h->last; }
    if (h->p >= h->end) return NULL;
    if (*h->p >> 4 == LP_K_REPEAT) {
        int n = (*h->p & 15) + 1;
        h->p++;
        if (n == 16) { if (h->p >= h->end) return NULL; n = 16 + *h->p++; }
        if (!h->last_len) return NULL;
        h->rep = n - 1;
        return h->last;
    }
    int len = entry_len(*h->p);
    if (h->end - h->p < len) return NULL;
    memcpy(h->last, h->p, (size_t)len); h->last_len = len; h->p += len;
    return h->last;
}

/* ---------------- global motion: row/column brightness profiles (G channel) ---------------- */
static int best_shift(const int64_t *a, const int64_t *b, int n, int R) {
    int best = 0;
    double bestc = -1, c0 = -1;
    for (int s = -R; s <= R; s++) {
        int lo = s < 0 ? -s : 0, hi = s > 0 ? n - s : n;
        if (hi - lo < n / 2) continue;
        int64_t acc = 0;
        for (int i = lo; i < hi; i++) { int64_t d = a[i] - b[i + s]; acc += d < 0 ? -d : d; }
        double cst = (double)acc / (hi - lo);
        if (s == 0) c0 = cst;
        if (bestc < 0 || cst < bestc) { bestc = cst; best = s; }
    }
    return (c0 >= 0 && bestc < 0.9 * c0) ? best : 0;
}
static void global_motion(const lp_ctx *c, int *gx, int *gy) {
    int64_t *rc = (int64_t *)calloc((size_t)2 * (c->ph + c->pw), sizeof(int64_t));
    if (!rc) { *gx = *gy = 0; return; }
    int64_t *rr = rc + c->ph, *cc = rr + c->ph, *cr = cc + c->pw;
    for (int y = 0; y < c->ph; y++) {
        const uint8_t *a = c->cur + (size_t)y * c->stride + 1, *b = c->ref + (size_t)y * c->stride + 1;
        for (int x = 0; x < c->pw; x++) { rc[y] += a[x * 3]; rr[y] += b[x * 3]; cc[x] += a[x * 3]; cr[x] += b[x * 3]; }
    }
    /* cur(y) ~ ref(y + s) -> vector s */
    *gy = best_shift(rc, rr, c->ph, c->cfg.global_range);
    *gx = best_shift(cc, cr, c->pw, c->cfg.global_range);
    free(rc);
}

static inline void put16(uint8_t *p, int v) { p[0] = (uint8_t)v; p[1] = (uint8_t)((unsigned)v >> 8); }
static inline int get16s(const uint8_t *p) { return (int16_t)(uint16_t)(p[0] | p[1] << 8); }

/* SAD of the tile at (x0,y0) against ref displaced by (dx,dy); UINT_MAX if not codable */
static unsigned sad_at(const lp_ctx *c, const uint8_t *src, int x0, int y0, int dx, int dy) {
    if (dx < -127 || dx > 127 || dy < -127 || dy > 127) return UINT_MAX;
    int X = x0 + dx, Y = y0 + dy;
    if (X < 0 || Y < 0 || X + T > c->pw || Y + T > c->ph) return UINT_MAX;
    return lp_sad_tile(src, c->ref + (size_t)Y * c->stride + (size_t)X * 3, c->stride);
}

/* candidate vectors for tile t */
static void candidates(const lp_ctx *c, int tx, int ty, const int g[4], int cx[4], int cy[4]) {
    int t = ty * c->tx + tx;
    cx[0] = g[0]; cy[0] = g[1];
    cx[1] = g[2]; cy[1] = g[3];
    cx[2] = tx ? c->mvx[t - 1] : 0; cy[2] = tx ? c->mvy[t - 1] : 0;
    cx[3] = ty ? c->mvx[t - c->tx] : 0; cy[3] = ty ? c->mvy[t - c->tx] : 0;
}

size_t lp_encode(lp_ctx *c, const uint8_t *rgb, uint8_t *out, lp_stats *st) {
    load_padded(c, rgb);
    const int ntiles = c->tx * c->ty, key = !c->have_ref, R = c->cfg.search_range;
    int g[4] = {0, 0, c->dom_x, c->dom_y};
    if (!key) global_motion(c, &g[0], &g[1]);
    uint8_t *p = out;
    p[0] = MAGIC0; p[1] = MAGIC1; p[2] = VERSION; p[3] = (uint8_t)key;
    put16(p + 4, c->w); put16(p + 6, c->h);
    for (int i = 0; i < 4; i++) put16(p + 8 + 2 * i, g[i]);
    p += HDR_BYTES;
    uint8_t *skipmap = p;
    memset(skipmap, 0, (size_t)(ntiles + 7) / 8);
    model_frame_start(c, key, 1);
    c->nsym = 0; c->nrow = 0;
    p += (ntiles + 7) / 8;
    hw_t hw = {c->hbuf, {0, 0, 0}, 0, 0};
    bw_t lb = {c->lbuf, 0, 0};
    if (st) { memset(st, 0, sizeof *st); st->g0x = g[0]; st->g0y = g[1]; st->g1x = g[2]; st->g1y = g[3]; }
    memset(c->hist, 0, 256 * 256 * sizeof *c->hist);

    uint8_t res[3][TP], best_res[3][TP], raw[3][TP], blk[T * TROW];
    unsigned npay = 0, ncc = 0;
    for (int ty = 0; ty < c->ty; ty++)
        for (int tx = 0; tx < c->tx; tx++) {
            const int t = ty * c->tx + tx, x0 = tx * T, y0 = ty * T;
            if (ty && !tx) { code_row(c, &lb); model_renorm(c, 1); } /* tables follow the counts, once per tile row */
            c->mvx[t] = c->mvy[t] = 0;
            if (st) st->tiles++;
#ifdef LP_DUMP
            for (int q = 0; q < 24; q++) lp_cand[q] = INT_MAX;
            lp_cand[22] = 0;
#endif
            if (!key) {
                size_t o = (size_t)y0 * c->stride + (size_t)x0 * 3;
                unsigned cosad = lp_sad_tile(c->cur + o, c->ref + o, c->stride);
                CAND(20, cosad);
                if (cosad == 0) {
                    c->ckind[t] = LP_K_SKIP;
#ifdef LP_DUMP
                    if (lp_candf) { int16_t h[4] = {(int16_t)lp_dump_frame, (int16_t)tx, (int16_t)ty, (int16_t)(LP_K_SKIP << 8)}; fwrite(h, 8, 1, lp_candf); fwrite(lp_cand, sizeof lp_cand, 1, lp_candf); }
#endif
                    skipmap[t >> 3] |= (uint8_t)(1u << (t & 7));
                    if (st) { st->skipped++; st->kind_hist[LP_K_SKIP]++; }
                    continue;
                }
            }
            int cx[4], cy[4], kind = -1, arg = 0, mvx = 0, mvy = 0;
            if (!key) {
                candidates(c, tx, ty, g, cx, cy);
                for (int i = 0; i < 4 && kind < 0; i++) {
                    if (!cx[i] && !cy[i]) continue;
                    fetch(c, x0 + cx[i], y0 + cy[i], blk);
                    if (tile_eq_blk(c, x0, y0, blk)) { kind = LP_K_COPY; arg = i; mvx = cx[i]; mvy = cy[i]; CAND(18, 0); }
                }
            }
            /* fast mode (encoder-only, bitstream unchanged): lightweight checks from the previous frame's decisions.
               cc gate: skip the cross-channel variant that was used by <10% (or >90%) of last frame's payload tiles.
               MV gate: run the explicit vector search only if the best cost so far exceeds ~1 bit/value or the
               co-located (previous frame) or left tile used an explicit vector. Every 8th frame is a full search. */
            const int fast = c->cfg.fast && !key && (c->frame_no & 7);
            const int try_cc0 = !(fast && c->cc_prev_pct > 90), try_cc1 = !(fast && c->cc_prev_pct < 10);
            if (kind < 0) {
                int bestcost = INT_MAX;
                uint8_t P[3][17][17], Rf[3][TP];
                tile_planes(c, x0, y0, P, Rf);
                /* kind 0: intra / temporal operators */
                for (int op = 0; op < (key ? 2 : 4); op++) {
                    residual_planes(op, P, Rf, raw);
                    for (int cc = 0; cc <= (op != LP_OP_TXOR); cc++) {
                        if (op != LP_OP_TXOR && !(cc ? try_cc1 : try_cc0)) continue;
                        int cost = eval_bounded(c, raw, op == LP_OP_TXOR, cc, res, 128, bestcost);
                        if (cost == INT_MAX) continue;
                        CAND(op * 2 + cc, cost);
                        if (cost < bestcost) { bestcost = cost; kind = LP_K_CODED | cc << 3; arg = op << 2; memcpy(best_res, res, sizeof res); }
                    }
                }
                if (!key) {
                    /* kind 2: MC residual from candidate vectors */
                    for (int i = 0; i < 4; i++) {
                        if (!cx[i] && !cy[i]) continue;
                        int dup = 0;
                        for (int j = 0; j < i; j++) dup |= cx[j] == cx[i] && cy[j] == cy[i];
                        if (dup) continue;
                        fetch(c, x0 + cx[i], y0 + cy[i], blk);
                        mc_residual(c, x0, y0, blk, raw);
                        for (int cc = 0; cc <= 1; cc++) {
                            if (!(cc ? try_cc1 : try_cc0)) continue;
                            int cost = eval_bounded(c, raw, 0, cc, res, 128, bestcost);
                            if (cost == INT_MAX) continue;
                            CAND(8 + i + 4 * cc, cost);
                            if (cost < bestcost) {
                                bestcost = cost; kind = LP_K_MCRES | cc << 3; arg = i << 2; mvx = cx[i]; mvy = cy[i];
                                memcpy(best_res, res, sizeof res);
                            }
                        }
                    }
                    /* kinds 3/4: explicit vector. Seeded diamond search: start from the best of
                       {0, G0, G1, left, top}, then refine with steps R/2 .. 1 (in-frame positions only). */
                    const int pk_ = c->pkind[t], lk_ = tx ? c->ckind[t - 1] : 0xFF;
                    const int mv_gate = !fast || c->cfg.fast < 2 || bestcost > 768 * 8 * 16 || pk_ == LP_K_COPYMV || pk_ == LP_K_MCRESMV ||
                                        lk_ == LP_K_COPYMV || lk_ == LP_K_MCRESMV;
                    if (R > 0 && mv_gate) {
                        const uint8_t *src = c->cur + (size_t)y0 * c->stride + (size_t)x0 * 3;
                        unsigned bsad = UINT_MAX, csad;
                        int bx = 0, by = 0, sx[5] = {0, cx[0], cx[1], cx[2], cx[3]}, sy[5] = {0, cy[0], cy[1], cy[2], cy[3]};
                        int ccx = 0, ccy = 0;
                        csad = UINT_MAX;
                        for (int i = 0; i < 5; i++) {
                            unsigned s0 = sad_at(c, src, x0, y0, sx[i], sy[i]);
#ifdef LP_DUMP
                            lp_cand[22]++;
#endif
                            if (s0 < csad) { csad = s0; ccx = sx[i]; ccy = sy[i]; }
                        }
                        if (ccx || ccy) { bsad = csad; bx = ccx; by = ccy; }
                        for (int step = R / 2 > 0 ? R / 2 : 1; step >= 1 && csad; step /= 2) {
                            for (int moved = 1, it = 0; moved && it < 16; it++) {
                                static const int dd[8][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}, {1, 1}, {-1, -1}, {1, -1}, {-1, 1}};
                                moved = 0;
                                for (int k = 0; k < (step == 1 ? 8 : 4); k++) {
                                    int dx = ccx + dd[k][0] * step, dy = ccy + dd[k][1] * step;
                                    unsigned s1 = sad_at(c, src, x0, y0, dx, dy);
#ifdef LP_DUMP
                                    lp_cand[22]++;
#endif
                                    if (s1 < csad) { csad = s1; ccx = dx; ccy = dy; moved = 1; }
                                }
                                if (moved && (ccx || ccy) && csad < bsad) { bsad = csad; bx = ccx; by = ccy; }
                            }
                        }
                        CAND(21, bsad);
                        if (bsad == 0) {
                            CAND(19, 0);
                            kind = LP_K_COPYMV; arg = 0; mvx = bx; mvy = by; bestcost = 2;
                        } else if (bsad != UINT_MAX) {
                            fetch(c, x0 + bx, y0 + by, blk);
                            mc_residual(c, x0, y0, blk, raw);
                            for (int cc = 0; cc <= 1; cc++) {
                                if (!(cc ? try_cc1 : try_cc0)) continue;
                                int cost = eval_bounded(c, raw, 0, cc, res, 384, bestcost);
                                if (cost == INT_MAX) continue;
                                CAND(16 + cc, cost);
                                if (cost < bestcost) {
                                    bestcost = cost; kind = LP_K_MCRESMV | cc << 3; arg = 0; mvx = bx; mvy = by;
                                    memcpy(best_res, res, sizeof res);
                                }
                            }
                        }
                    }
                }
            }
            const int base = kind & 7, cc = kind >> 3;
            c->ckind[t] = (uint8_t)base;
            if (base == LP_K_CODED || base == LP_K_MCRES || base == LP_K_MCRESMV) { npay++; ncc += cc; }
#ifdef LP_DUMP
            if (lp_candf) { int16_t h[4] = {(int16_t)lp_dump_frame, (int16_t)tx, (int16_t)ty, (int16_t)(kind << 8 | arg)}; fwrite(h, 8, 1, lp_candf); fwrite(lp_cand, sizeof lp_cand, 1, lp_candf); }
#endif
            const int has_payload = base == LP_K_CODED || base == LP_K_MCRES || base == LP_K_MCRESMV;
            uint8_t e[3] = {(uint8_t)(kind << 4 | arg), (uint8_t)(int8_t)mvx, (uint8_t)(int8_t)mvy};
            hw_put(&hw, e, (base == LP_K_COPYMV || base == LP_K_MCRESMV) ? 3 : 1);
            if (has_payload) {
#ifdef LP_DUMP
                lp_dump_hdr[0] = (uint8_t)lp_dump_frame; lp_dump_hdr[1] = (uint8_t)(lp_dump_frame >> 8);
                lp_dump_hdr[2] = (uint8_t)tx; lp_dump_hdr[3] = (uint8_t)(tx >> 8); lp_dump_hdr[4] = (uint8_t)ty; lp_dump_hdr[5] = (uint8_t)(ty >> 8);
                lp_dump_hdr[6] = (uint8_t)kind; lp_dump_hdr[7] = (uint8_t)arg;
                lp_dump_hdr[8] = (uint8_t)mvx; lp_dump_hdr[9] = (uint8_t)(mvx >> 8); lp_dump_hdr[10] = (uint8_t)mvy; lp_dump_hdr[11] = (uint8_t)(mvy >> 8);
#endif
                memcpy(c->rowres[c->nrow++], best_res, sizeof best_res);
#ifdef LP_DUMP
                if (lp_resf) { /* record: hdr, estimated payload bits of this tile, residuals */
                    uint32_t bits = 0;
                    fwrite(lp_dump_hdr, 12, 1, lp_resf); fwrite(&bits, 4, 1, lp_resf); fwrite(best_res, sizeof best_res, 1, lp_resf);
                }
#endif
            }
            c->mvx[t] = (int16_t)mvx; c->mvy[t] = (int16_t)mvy;
            if (st) {
                st->kind_hist[base]++;
                st->cc_tiles += (uint32_t)cc;
                if (base == LP_K_CODED) st->mode_hist[arg]++;
            }
            if ((mvx || mvy) && mvx >= -128 && mvx < 128 && mvy >= -128 && mvy < 128)
                c->hist[(mvy + 128) * 256 + (mvx + 128)]++;
        }
    /* fast-mode state for the next frame */
    { uint8_t *tk = c->pkind; c->pkind = c->ckind; c->ckind = tk; }
    c->cc_prev_pct = npay ? (int)(100 * ncc / npay) : 50;
    c->frame_no = key ? 1 : c->frame_no + 1;
    /* dominant vector of this frame becomes G1 of the next */
    unsigned bestn = 0;
    c->dom_x = c->dom_y = 0;
    for (int i = 0; i < 256 * 256; i++)
        if (c->hist[i] > bestn) { bestn = c->hist[i]; c->dom_x = i % 256 - 128; c->dom_y = i / 256 - 128; }
    hw_flush(&hw);
    code_row(c, &lb);
    bw_flush(&lb);
    const uint8_t *ms = rans_encode(c->sym, c->nsym, c->mbuf, c->msz);
    size_t hl = (size_t)(hw.p - c->hbuf), wl = (size_t)(c->mbuf + c->msz - ms), pl = (size_t)(lb.p - c->lbuf);
    put16(p, (int)(hl & 0xFFFF)); put16(p + 2, (int)(hl >> 16)); put16(p + 4, (int)(wl & 0xFFFF)); put16(p + 6, (int)(wl >> 16));
    p += 8;
    memcpy(p, c->hbuf, hl); p += hl;
    memcpy(p, ms, wl); p += wl;
    memcpy(p, c->lbuf, pl); p += pl;
    if (st) {
        st->side_bytes = HDR_BYTES + (uint64_t)(ntiles + 7) / 8 + 8;
        st->header_bytes = hl; st->width_bytes = wl; st->payload_bytes = pl;
    }
    uint8_t *tmp = c->ref; c->ref = c->cur; c->cur = tmp; c->have_ref = 1;
    return (size_t)(p - out);
}

size_t lp_decode(lp_ctx *c, const uint8_t *in, size_t in_len, uint8_t *rgb) {
    const int ntiles = c->tx * c->ty;
    const size_t stride = c->stride;
    if (in_len < HDR_BYTES || in[0] != MAGIC0 || in[1] != MAGIC1 || in[2] != VERSION) return 0;
    int key = in[3] & 1, w = in[4] | in[5] << 8, h = in[6] | in[7] << 8;
    if (w != c->w || h != c->h || (!key && !c->have_ref)) return 0;
    int g[4];
    for (int i = 0; i < 4; i++) g[i] = get16s(in + 8 + 2 * i);
    const uint8_t *p = in + HDR_BYTES, *end = in + in_len;
    const uint8_t *skipmap = p;
    if ((size_t)(end - p) < (size_t)(ntiles + 7) / 8) return 0;
    p += (ntiles + 7) / 8;
    if (end - p < 8) return 0;
    size_t hl = (size_t)(p[0] | p[1] << 8) | (size_t)(p[2] | p[3] << 8) << 16;
    size_t wl = (size_t)(p[4] | p[5] << 8) | (size_t)(p[6] | p[7] << 8) << 16;
    p += 8;
    if ((size_t)(end - p) < hl || (size_t)(end - p) - hl < wl) return 0;
    hr_t hr = {p, p + hl, {0, 0, 0}, 0, 0};
    rd_t md;
    if (!rd_init(&md, p + hl, p + hl + wl)) return 0;
    br_t lr = {p + hl + wl, end, 0, 0, 0};
    model_frame_start(c, key, 0);
    uint8_t (*rowhdr)[3] = (uint8_t (*)[3])c->hbuf; /* decoder: header entries of the current tile row */
    int ri = 0;

    uint8_t res[3][TP], blk[T * TROW];
    for (int ty = 0; ty < c->ty; ty++)
        for (int tx = 0; tx < c->tx; tx++) {
            const int t = ty * c->tx + tx, x0 = tx * T, y0 = ty * T;
            if (!tx) { /* row start: parse the row's headers, entropy-decode its payload residuals */
                if (ty) model_renorm(c, 0);
                int np = 0;
                for (int u = 0; u < c->tx; u++) {
                    const int tu = t + u;
                    if (skipmap[tu >> 3] >> (tu & 7) & 1) continue;
                    const uint8_t *e = hr_next(&hr);
                    if (!e) return 0;
                    memcpy(rowhdr[u], e, 3);
                    const int k = (e[0] >> 4) & 7;
                    np += k == LP_K_CODED || k == LP_K_MCRES || k == LP_K_MCRESMV;
                }
                for (int g0 = 0; g0 < np; g0 += KT) {
                    const int kk = np - g0 < KT ? np - g0 : KT;
                    if (!decode_group(c, &md, c->rowres + g0, kk)) return 0;
                    if (!lsb_pass(&lr, c->rowres + g0, kk)) return 0;
                }
                ri = 0;
            }
            c->mvx[t] = c->mvy[t] = 0;
            if (skipmap[t >> 3] >> (t & 7) & 1) {
                if (key) return 0;
                for (int y = 0; y < T; y++) {
                    size_t o = (size_t)(y0 + y) * stride + (size_t)x0 * 3;
                    memcpy(c->cur + o, c->ref + o, TROW);
                }
                continue;
            }
            const uint8_t *e = rowhdr[tx];
            int kind = (e[0] >> 4) & 7, cc = e[0] >> 7, arg = e[0] & 15;
            if (kind > LP_K_MCRESMV || (key && kind != LP_K_CODED)) return 0;
            if (cc && kind != LP_K_CODED && kind != LP_K_MCRES && kind != LP_K_MCRESMV) return 0;
            if (kind == LP_K_CODED) {
                int op = arg >> 2;
                if ((key && op >= LP_OP_TSUB) || (cc && op == LP_OP_TXOR) || (arg & 3)) return 0;
                memcpy(res, c->rowres[ri++], sizeof res);
                for (int y = 0; y < T; y++) {
                    int Y = y0 + y;
                    for (int x = 0; x < T; x++) {
                        int X = x0 + x, i = y * T + x;
                        size_t o = (size_t)Y * stride + (size_t)X * 3;
                        if (op == LP_OP_TXOR) {
                            for (int ch = 0; ch < 3; ch++) c->cur[o + ch] = (uint8_t)(c->ref[o + ch] ^ res[ch][i]);
                            continue;
                        }
                        uint8_t ev[3] = {unzz(res[0][i]), unzz(res[1][i]), unzz(res[2][i])};
                        if (cc) { ev[0] = (uint8_t)(ev[0] + ev[1]); ev[2] = (uint8_t)(ev[2] + ev[1]); }
                        for (int ch = 0; ch < 3; ch++) {
                            size_t q = o + ch;
                            int pr;
                            if (op == LP_OP_TSUB) pr = c->ref[q];
                            else if (op == LP_OP_LEFT) pr = X ? c->cur[q - 3] : 0;
                            else {
                                int a = X ? c->cur[q - 3] : 0, b = Y ? c->cur[q - stride] : 0;
                                int cn = (X && Y) ? c->cur[q - stride - 3] : 0;
                                int mx = a > b ? a : b, mn = a < b ? a : b;
                                pr = cn >= mx ? mn : (cn <= mn ? mx : a + b - cn);
                            }
                            c->cur[q] = (uint8_t)(pr + ev[ch]);
                        }
                    }
                }
                continue;
            }
            int mvx, mvy;
            if (kind == LP_K_COPY || kind == LP_K_MCRES) {
                int cx[4], cy[4], i = kind == LP_K_COPY ? arg : arg >> 2;
                if (i > 3) return 0;
                if (kind == LP_K_MCRES && (arg & 3)) return 0;
                candidates(c, tx, ty, g, cx, cy);
                mvx = cx[i]; mvy = cy[i];
            } else {
                if (arg) return 0;
                mvx = (int8_t)e[1]; mvy = (int8_t)e[2];
            }
            fetch(c, x0 + mvx, y0 + mvy, blk);
            if (kind == LP_K_COPY || kind == LP_K_COPYMV) {
                for (int y = 0; y < T; y++) memcpy(c->cur + (size_t)(y0 + y) * stride + (size_t)x0 * 3, blk + y * TROW, TROW);
            } else {
                memcpy(res, c->rowres[ri++], sizeof res);
                for (int y = 0; y < T; y++) {
                    uint8_t *d = c->cur + (size_t)(y0 + y) * stride + (size_t)x0 * 3;
                    const uint8_t *b = blk + y * TROW;
                    for (int x = 0; x < T; x++) {
                        int i = y * T + x;
                        uint8_t ev[3] = {unzz(res[0][i]), unzz(res[1][i]), unzz(res[2][i])};
                        if (cc) { ev[0] = (uint8_t)(ev[0] + ev[1]); ev[2] = (uint8_t)(ev[2] + ev[1]); }
                        for (int ch = 0; ch < 3; ch++) d[x * 3 + ch] = (uint8_t)(b[x * 3 + ch] + ev[ch]);
                    }
                }
            }
            c->mvx[t] = (int16_t)mvx; c->mvy[t] = (int16_t)mvy;
        }
    for (int y = 0; y < c->h; y++) memcpy(rgb + (size_t)y * c->w * 3, c->cur + (size_t)y * stride, (size_t)c->w * 3);
    uint8_t *tmp = c->ref; c->ref = c->cur; c->cur = tmp; c->have_ref = 1;
    return (size_t)(lr.p - in);
}
