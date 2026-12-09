/* logos_pack.c — reference implementation v0.2, see include/logos_pack.h */
#include "logos_pack.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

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
#define VERSION 6
#define LP_K_REPEAT 6         /* header stream only: repeat previous entry */

struct lp_ctx {
    int w, h, pw, ph, tx, ty;
    size_t stride;
    uint8_t *cur, *ref;       /* padded RGB24 */
    int16_t *mvx, *mvy;       /* per-tile vector of the frame being coded */
    uint16_t *hist;           /* 256x256 vector histogram (encoder) */
    uint8_t *hbuf, *wbuf, *pbuf; /* encoder stream scratch */
    int have_ref;
    int dom_x, dom_y;         /* dominant vector of previous frame (encoder) */
    uint8_t pk[3][16];        /* k vectors of the previous payload tile (side-info persistence) */
    uint8_t *pkind, *ckind;   /* encoder: per-tile base kind of the previous / current frame (fast mode) */
    int frame_no, cc_prev_pct; /* encoder: frames coded since key; % of payload tiles cross-channel last frame */
    lp_config cfg;
};

static void init_binom(void);
static uint16_t perm[4][TP]; /* shape -> (group*16 + i) -> raster index y*16+x */
static int perm_ready;

static void init_perm(void) {
    if (perm_ready) return;
    for (int g = 0; g < 16; g++)
        for (int i = 0; i < 16; i++) {
            int k = g * 16 + i;
            perm[LP_SH_ROW][k] = (uint16_t)(g * 16 + i);
            perm[LP_SH_COL][k] = (uint16_t)(i * 16 + g);
            perm[LP_SH_BLK4][k] = (uint16_t)(((g / 4) * 4 + i / 4) * 16 + (g % 4) * 4 + i % 4);
            perm[LP_SH_BLK8x2][k] = (uint16_t)(((g / 2) * 2 + i / 8) * 16 + (g % 2) * 8 + i % 8);
        }
    init_binom();
    perm_ready = 1;
}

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
    init_perm();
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
    c->wbuf = (uint8_t *)malloc(nt * (26 + 7 + 48 * 16) + 16);
    c->pbuf = (uint8_t *)malloc(nt * 3 * 2 * 8 * 16 + 16);
    if (!c->cur || !c->ref || !c->mvx || !c->mvy || !c->hist || !c->pkind || !c->ckind || !c->hbuf || !c->wbuf || !c->pbuf) { lp_destroy(c); return NULL; }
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
    free(c->hbuf); free(c->wbuf); free(c->pbuf); free(c);
}
void lp_reset(lp_ctx *c) { c->have_ref = 0; c->dom_x = c->dom_y = 0; }

size_t lp_max_frame_bytes(int width, int height) {
    size_t tiles = (size_t)((width + T - 1) / T) * ((height + T - 1) / T);
    return HDR_BYTES + (tiles + 7) / 8 + 8 + tiles * (3 + 26 + 7 + 48 * 16 + 3 * 2 * 8 * 16) + 16;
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

static inline uint64_t ld64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static inline unsigned fold8(uint64_t x) { x |= x >> 32; x |= x >> 16; x |= x >> 8; return (unsigned)(x & 0xFF); }

/* payload bytes for each of the 4 shapes of one residual plane (raster 16x16) */
static void shape_costs(const uint8_t r[TP], int cost[4]) {
    uint64_t lo[16], hi[16];
    for (int y = 0; y < 16; y++) { lo[y] = ld64(r + y * 16); hi[y] = ld64(r + y * 16 + 8); }
    int crow = 0, ccol = 0, c4 = 0, c82 = 0;
    uint64_t cl = 0, ch = 0;
    for (int y = 0; y < 16; y++) { crow += bitlen8(fold8(lo[y] | hi[y])); cl |= lo[y]; ch |= hi[y]; }
    for (int i = 0; i < 8; i++) ccol += bitlen8((unsigned)(cl >> (8 * i)) & 0xFF) + bitlen8((unsigned)(ch >> (8 * i)) & 0xFF);
    for (int q = 0; q < 4; q++) {           /* 4x4: OR 4 rows, then fold 4-byte halves */
        uint64_t l = lo[4 * q] | lo[4 * q + 1] | lo[4 * q + 2] | lo[4 * q + 3];
        uint64_t h = hi[4 * q] | hi[4 * q + 1] | hi[4 * q + 2] | hi[4 * q + 3];
        l |= l >> 16; l |= l >> 8; h |= h >> 16; h |= h >> 8;
        c4 += bitlen8((unsigned)l & 0xFF) + bitlen8((unsigned)(l >> 32) & 0xFF) +
              bitlen8((unsigned)h & 0xFF) + bitlen8((unsigned)(h >> 32) & 0xFF);
    }
    for (int q = 0; q < 8; q++)             /* 8x2: OR 2 rows, fold each 8-byte half */
        c82 += bitlen8(fold8(lo[2 * q] | lo[2 * q + 1])) + bitlen8(fold8(hi[2 * q] | hi[2 * q + 1]));
    cost[LP_SH_ROW] = 2 * crow; cost[LP_SH_COL] = 2 * ccol; cost[LP_SH_BLK4] = 2 * c4; cost[LP_SH_BLK8x2] = 2 * c82;
}

/* Branch-and-bound candidate evaluation: finish residual and add shape costs channel by channel (G first,
   R/B need G's raw residual for cross-channel). The partial minimum over shapes is a lower bound of the final
   cost, so a candidate is abandoned as soon as off + bound >= best (exact: never rejects a possible winner). */
static int eval_bounded(uint8_t d[3][TP], int is_xor, int cc, uint8_t out[3][TP], int *sh, int off, int best) {
    static const int ord[3] = {1, 0, 2};
    int tot[4] = {0, 0, 0, 0}, cs[4];
    for (int oi = 0; oi < 3; oi++) {
        const int ch = ord[oi];
        if (is_xor) memcpy(out[ch], d[ch], TP);
        else if (ch == 1) for (int i = 0; i < TP; i++) out[1][i] = zz8(d[1][i]);
        else for (int i = 0; i < TP; i++) out[ch][i] = zz8((uint8_t)(d[ch][i] - (cc ? d[1][i] : 0)));
        shape_costs(out[ch], cs);
        int m = INT_MAX;
        for (int s = 0; s < 4; s++) { tot[s] += cs[s]; if (tot[s] < m) m = tot[s]; }
        if (off + m >= best) return INT_MAX;
    }
    int b = 0;
    for (int s = 1; s < 4; s++) if (tot[s] < tot[b]) b = s;
    *sh = b;
    return off + tot[b];
}

/* ---------------- bit writer / reader for the width stream (LSB first) ---------------- */
typedef struct { uint8_t *p; uint64_t acc; int n; } bw_t;
static inline void bw_put(bw_t *b, unsigned v, int bits) {
    b->acc |= (uint64_t)v << b->n; b->n += bits;
    while (b->n >= 8) { *b->p++ = (uint8_t)b->acc; b->acc >>= 8; b->n -= 8; }
}
static inline void bw_flush(bw_t *b) { if (b->n > 0) { *b->p++ = (uint8_t)b->acc; b->acc = 0; b->n = 0; } }
typedef struct { const uint8_t *p, *end; uint64_t acc; int n; int bad; } br_t;
static inline unsigned br_get(br_t *b, int bits) {
    while (b->n < bits) {
        if (b->p >= b->end) { b->bad = 1; return 0; }
        b->acc |= (uint64_t)*b->p++ << b->n; b->n += 8;
    }
    unsigned v = (unsigned)(b->acc & ((1u << bits) - 1));
    b->acc >>= bits; b->n -= bits;
    return v;
}

/* ---------------- two-stage group package ----------------
   Stage 1 (base)  : low k bits of all 16 values as k bitplanes -> payload stream (2k bytes, SIMD)
   Stage 2 (patch) : values with bit length > k ("exceptions") get their high part (v >> k)
                     in hw = W - k bits, W = group max width -> side bitstream.
   v0.6 side coding of the 48 k values (channels in order G, R, B), one mode per channel:
     '0'  REPEAT  : k vector = same channel of the previous payload tile (persistence)
     '10' FLAT    : all 16 groups share one k, coded as e(k - pred0)
     '11' TRELLIS : per group one symbol, r = k - pred (pred = previous group's k):
                    '0' r=0 | '10's r=+-1 | '110' e(r) + exception | '1110's r=+-2 | '1111' k(4b)
     e(r) = '0' r=0 | '10's +-1 | '11' k(4b);  pred0 = G: previous tile's G group 0, R/B: this tile's G group 0
     REPEAT/FLAT then send 1 bit "any exception" (+16 flags if set).
     Each exception group (in group order): count ('0' 1 | '10'x 2-3 | '11' n-1 (4b)), hw ('00'..'10' 1-3 |
     '11' hw-4 (3b)), the index set as its combinatorial rank (ceil log2 C(16,n) bits), high parts (hw bits each).
   The encoder chooses k per channel by exact cost: trellis (Viterbi over 9 k states) vs flat vs repeat. */
typedef struct {
    uint8_t k[48], ne[48], hw[48];
    uint8_t idx[48][16], hi[48][16];
} tside_t;

static const uint8_t enum_bits[17] = {0, 4, 7, 10, 11, 13, 13, 14, 14, 14, 13, 13, 11, 10, 7, 4, 0};
static uint16_t binom[17][17];
static void init_binom(void) {
    for (int n = 0; n <= 16; n++) {
        binom[n][0] = 1;
        for (int j = 1; j <= n; j++) binom[n][j] = (uint16_t)(binom[n - 1][j - 1] + (j <= n - 1 ? binom[n - 1][j] : 0));
    }
}
static inline int cnt_bits(int ne) { return ne == 1 ? 1 : (ne < 4 ? 3 : 6); }
static inline int hw_bits(int hw) { return hw <= 3 ? 2 : 5; }
static inline int exc_bits(int ne, int hw) { return ne ? cnt_bits(ne) + hw_bits(hw) + enum_bits[ne] + ne * hw : 0; }

/* exact two-stage cost (bits) of a 16-value group given its bit-length histogram (k side info excluded) */
static int group_cost(const int hist[9]) {
    int W = 8;
    while (W > 0 && !hist[W]) W--;
    int best = 16 * W, above = 0;
    for (int k = W - 1; k >= 0; k--) {
        above += hist[k + 1];
        int c = 16 * k + exc_bits(above, W - k);
        if (c < best) best = c;
    }
    return best;
}
/* choose shape by exact two-stage cost */
static int best_shape_exact(uint8_t r[3][TP]) {
    int best = 0, bestc = INT_MAX;
    uint8_t bl[3][TP];
    for (int ch = 0; ch < 3; ch++)
        for (int i = 0; i < TP; i++) bl[ch][i] = (uint8_t)bitlen8(r[ch][i]);
    for (int s = 0; s < 4; s++) {
        int c = 0;
        for (int ch = 0; ch < 3; ch++)
            for (int g = 0; g < 16; g++) {
                int hist[9] = {0};
                const uint16_t *pm = perm[s] + g * 16;
                for (int i = 0; i < 16; i++) hist[bl[ch][pm[i]]]++;
                c += group_cost(hist);
                if (c >= bestc) break;
            }
        if (c < bestc) { bestc = c; best = s; }
    }
    return best;
}

static inline int iabs(int x) { return x < 0 ? -x : x; }
static inline int sym_len(int r, int exc) {
    int a = iabs(r);
    if (exc) return 3 + (a == 0 ? 1 : (a == 1 ? 3 : 6));
    return a == 0 ? 1 : (a == 1 ? 3 : (a == 2 ? 5 : 8));
}
static inline int e_len(int r) { int a = iabs(r); return a == 0 ? 1 : (a == 1 ? 3 : 6); }
static void put_e(bw_t *b, int r, int k) {
    if (!r) bw_put(b, 0, 1);
    else if (iabs(r) == 1) { bw_put(b, 1, 2); bw_put(b, r < 0, 1); }
    else { bw_put(b, 3, 2); bw_put(b, (unsigned)k, 4); }
}
static void put_sym(bw_t *b, int r, int k, int exc) {
    int a = iabs(r);
    if (exc) { bw_put(b, 3, 3); put_e(b, r, k); }     /* bits 1,1,0 */
    else if (!a) bw_put(b, 0, 1);
    else if (a == 1) { bw_put(b, 1, 2); bw_put(b, r < 0, 1); }   /* 1,0,s */
    else if (a == 2) { bw_put(b, 7, 4); bw_put(b, r < 0, 1); }   /* 1,1,1,0,s */
    else { bw_put(b, 15, 4); bw_put(b, (unsigned)k, 4); }        /* 1,1,1,1,k */
}
static void put_exc(bw_t *b, const uint8_t v[16], int k, int W) {
    int ne = 0, hw = W - k;
    uint8_t hi[16];
    unsigned rank = 0;
    for (int i = 0; i < 16; i++)
        if (v[i] >> k) { ne++; rank += binom[i][ne]; hi[ne - 1] = (uint8_t)(v[i] >> k); }
    if (ne == 1) bw_put(b, 0, 1);
    else if (ne < 4) { bw_put(b, 1, 2); bw_put(b, (unsigned)(ne - 2), 1); }
    else { bw_put(b, 3, 2); bw_put(b, (unsigned)(ne - 1), 4); }
    if (hw <= 3) bw_put(b, (unsigned)(hw - 1), 2);
    else { bw_put(b, 3, 2); bw_put(b, (unsigned)(hw - 4), 3); }
    bw_put(b, rank, enum_bits[ne]);
    for (int j = 0; j < ne; j++) bw_put(b, hi[j], hw);
}

#ifdef LP_DUMP
#include <stdio.h>
FILE *lp_dumpf, *lp_resf, *lp_candf; int lp_dump_frame; int lp_cand[24]; uint8_t lp_dump_hdr[12]; /* frame lo/hi, tx lo/hi, ty lo/hi, kind, arg */
#endif
#ifdef LP_DUMP
#define CAND(i, v) do { if ((int)(v) < lp_cand[i]) lp_cand[i] = (int)(v); } while (0)
#else
#define CAND(i, v) ((void)0)
#endif
static uint8_t *write_tile(lp_ctx *c, uint8_t *p, bw_t *b, uint8_t r[3][TP], int sh) {
    uint8_t v[48][16], W[48], k[48];
    int cost[48][9];
    for (int gi = 0; gi < 48; gi++) {
        const int ch = gi >> 4, g = gi & 15;
        int hist[9] = {0}, w = 0;
        for (int i = 0; i < 16; i++) {
            v[gi][i] = r[ch][perm[sh][g * 16 + i]];
            int l = bitlen8(v[gi][i]);
            hist[l]++; if (l > w) w = l;
        }
        W[gi] = (uint8_t)w;
        int above = 0;
        for (int kk = 8; kk >= 0; kk--) {
            if (kk < w) above += hist[kk + 1];
            cost[gi][kk] = 16 * kk + (kk < w ? exc_bits(above, w - kk) : 0);
        }
    }
    static const int order[3] = {1, 0, 2};
    uint8_t mode[3] = {0, 0, 0};
    (void)mode;
    for (int oi = 0; oi < 3; oi++) {
        const int ch = order[oi], g0 = ch * 16;
        const int pred0 = ch == 1 ? c->pk[1][0] : k[16];
        /* REPEAT */
        int crep = 1 + 1, anyr = 0;
        for (int g = 0; g < 16; g++) { crep += cost[g0 + g][c->pk[ch][g]]; anyr |= c->pk[ch][g] < W[g0 + g]; }
        crep += anyr ? 16 : 0;
        /* FLAT */
        int cflat = INT_MAX, kflat = 0;
        for (int kk = 0; kk <= 8; kk++) {
            int s = 2 + e_len(kk - pred0) + 1, any = 0;
            for (int g = 0; g < 16; g++) { s += cost[g0 + g][kk]; any |= kk < W[g0 + g]; }
            s += any ? 16 : 0;
            if (s < cflat) { cflat = s; kflat = kk; }
        }
        /* TRELLIS (Viterbi) */
        int dp[9], nd[9];
        uint8_t back[16][9];
        for (int kk = 0; kk <= 8; kk++) dp[kk] = 2 + sym_len(kk - pred0, kk < W[g0]) + cost[g0][kk];
        for (int g = 1; g < 16; g++) {
            int dmin = dp[0], amin = 0;
            for (int kp = 1; kp <= 8; kp++) if (dp[kp] < dmin) { dmin = dp[kp]; amin = kp; }
            for (int kk = 0; kk <= 8; kk++) {
                const int ex = kk < W[g0 + g];
                /* escape (raw k) costs the same from any predecessor: only the best one matters */
                int best = dmin + (ex ? 9 : 8), bk = amin;
                const int lo = kk - (ex ? 1 : 2) < 0 ? 0 : kk - (ex ? 1 : 2), hi = kk + (ex ? 1 : 2) > 8 ? 8 : kk + (ex ? 1 : 2);
                for (int kp = lo; kp <= hi; kp++) {
                    int s = dp[kp] + sym_len(kk - kp, ex);
                    if (s < best) { best = s; bk = kp; }
                }
                nd[kk] = best + cost[g0 + g][kk]; back[g][kk] = (uint8_t)bk;
            }
            memcpy(dp, nd, sizeof dp);
        }
        int ctr = INT_MAX, kl = 0;
        for (int kk = 0; kk <= 8; kk++) if (dp[kk] < ctr) { ctr = dp[kk]; kl = kk; }

        if (crep <= cflat && crep <= ctr) {
            bw_put(b, 0, 1); mode[ch] = 0;
            for (int g = 0; g < 16; g++) k[g0 + g] = c->pk[ch][g];
        } else if (cflat <= ctr) {
            bw_put(b, 1, 2); mode[ch] = 1;
            put_e(b, kflat - pred0, kflat);
            for (int g = 0; g < 16; g++) k[g0 + g] = (uint8_t)kflat;
        } else {
            bw_put(b, 3, 2); mode[ch] = 2;
            k[g0 + 15] = (uint8_t)kl;
            for (int g = 15; g > 0; g--) k[g0 + g - 1] = back[g][k[g0 + g]];
            for (int g = 0; g < 16; g++) {
                int pr = g ? k[g0 + g - 1] : pred0;
                put_sym(b, k[g0 + g] - pr, k[g0 + g], k[g0 + g] < W[g0 + g]);
            }
        }
        if (!(ctr < crep && ctr < cflat) ) { /* REPEAT / FLAT: exception flags */
            unsigned m = 0;
            for (int g = 0; g < 16; g++) m |= (unsigned)(k[g0 + g] < W[g0 + g]) << g;
            bw_put(b, m != 0, 1);
            if (m) bw_put(b, m, 16);
        }
        for (int g = 0; g < 16; g++)
            if (k[g0 + g] < W[g0 + g]) put_exc(b, v[g0 + g], k[g0 + g], W[g0 + g]);
    }
#ifdef LP_DUMP
    if (lp_dumpf) {
        uint8_t ne[48];
        for (int gi = 0; gi < 48; gi++) { int n = 0; for (int i = 0; i < 16; i++) n += (v[gi][i] >> k[gi]) != 0; ne[gi] = (uint8_t)n; }
        fwrite(lp_dump_hdr, 12, 1, lp_dumpf); fwrite(mode, 3, 1, lp_dumpf); fputc(sh, lp_dumpf);
        fwrite(k, 48, 1, lp_dumpf); fwrite(W, 48, 1, lp_dumpf); fwrite(ne, 48, 1, lp_dumpf);
    }
#endif
    for (int gi = 0; gi < 48; gi++) {
        lp_pack16(v[gi], k[gi], p); /* packs planes 0..k-1 only */
        p += 2 * k[gi];
        c->pk[gi >> 4][gi & 15] = k[gi];
    }
    return p;
}

static int get_e(br_t *b, int pred) {
    if (!br_get(b, 1)) return pred;
    if (!br_get(b, 1)) return br_get(b, 1) ? pred - 1 : pred + 1;
    return (int)br_get(b, 4);
}
static int read_side(lp_ctx *c, br_t *b, tside_t *ts) {
    static const int order[3] = {1, 0, 2};
    for (int oi = 0; oi < 3; oi++) {
        const int ch = order[oi], g0 = ch * 16;
        const int pred0 = ch == 1 ? c->pk[1][0] : ts->k[16];
        unsigned m = 0;
        if (!br_get(b, 1)) {                                   /* REPEAT */
            for (int g = 0; g < 16; g++) ts->k[g0 + g] = c->pk[ch][g];
            if (br_get(b, 1)) m = br_get(b, 16);
        } else if (!br_get(b, 1)) {                            /* FLAT */
            int kk = get_e(b, pred0);
            if (kk < 0 || kk > 8) return 0;
            for (int g = 0; g < 16; g++) ts->k[g0 + g] = (uint8_t)kk;
            if (br_get(b, 1)) m = br_get(b, 16);
        } else {                                               /* TRELLIS */
            int pr = pred0;
            for (int g = 0; g < 16; g++) {
                int kk;
                if (!br_get(b, 1)) kk = pr;
                else if (!br_get(b, 1)) kk = br_get(b, 1) ? pr - 1 : pr + 1;
                else if (!br_get(b, 1)) { kk = get_e(b, pr); m |= 1u << g; }
                else if (!br_get(b, 1)) kk = br_get(b, 1) ? pr - 2 : pr + 2;
                else kk = (int)br_get(b, 4);
                if (kk < 0 || kk > 8) return 0;
                ts->k[g0 + g] = (uint8_t)kk; pr = kk;
            }
        }
        if (b->bad) return 0;
        for (int g = 0; g < 16; g++) {
            const int gi = g0 + g;
            ts->ne[gi] = 0;
            if (!(m >> g & 1)) continue;
            int ne;
            if (!br_get(b, 1)) ne = 1;
            else if (!br_get(b, 1)) ne = 2 + (int)br_get(b, 1);
            else { ne = (int)br_get(b, 4) + 1; if (ne < 4) return 0; }
            int hw = (int)br_get(b, 2) + 1;
            if (hw == 4) hw = (int)br_get(b, 3) + 4;
            unsigned rank = br_get(b, enum_bits[ne]);
            if (b->bad || ts->k[gi] + hw > 8 || rank >= binom[16][ne]) return 0;
            for (int j = ne - 1, cmax = 15; j >= 0; j--) {     /* combinatorial unrank */
                int cc = cmax;
                while (binom[cc][j + 1] > rank) cc--;
                ts->idx[gi][j] = (uint8_t)cc; rank -= binom[cc][j + 1]; cmax = cc - 1;
            }
            for (int j = 0; j < ne; j++) ts->hi[gi][j] = (uint8_t)br_get(b, hw);
            ts->ne[gi] = (uint8_t)ne; ts->hw[gi] = (uint8_t)hw;
        }
        if (b->bad) return 0;
    }
    for (int gi = 0; gi < 48; gi++) c->pk[gi >> 4][gi & 15] = ts->k[gi];
    return 1;
}

static const uint8_t *read_groups(const uint8_t *p, const uint8_t *end, const tside_t *ts, uint8_t r[3][TP], int sh) {
    for (int ch = 0; ch < 3; ch++)
        for (int g = 0; g < 16; g++) {
            const int gi = ch * 16 + g, k = ts->k[gi];
            if (end - p < 2 * k) return NULL;
            uint8_t v[16];
            lp_unpack16(p, k, v);
            p += 2 * k;
            for (int j = 0; j < ts->ne[gi]; j++) v[ts->idx[gi][j]] |= (uint8_t)(ts->hi[gi][j] << k);
            for (int i = 0; i < 16; i++) r[ch][perm[sh][g * 16 + i]] = v[i];
        }
    return p;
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
    memset(c->pk, 0, sizeof c->pk);
    p += (ntiles + 7) / 8;
    hw_t hw = {c->hbuf, {0, 0, 0}, 0, 0};
    bw_t wb = {c->wbuf, 0, 0};
    uint8_t *pp = c->pbuf;
    if (st) { memset(st, 0, sizeof *st); st->g0x = g[0]; st->g0y = g[1]; st->g1x = g[2]; st->g1y = g[3]; }
    memset(c->hist, 0, 256 * 256 * sizeof *c->hist);

    uint8_t res[3][TP], best_res[3][TP], raw[3][TP], blk[T * TROW];
    unsigned npay = 0, ncc = 0;
    for (int ty = 0; ty < c->ty; ty++)
        for (int tx = 0; tx < c->tx; tx++) {
            const int t = ty * c->tx + tx, x0 = tx * T, y0 = ty * T;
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
                int bestcost = INT_MAX, sh = 0;
                uint8_t P[3][17][17], Rf[3][TP];
                tile_planes(c, x0, y0, P, Rf);
                /* kind 0: intra / temporal operators */
                for (int op = 0; op < (key ? 2 : 4); op++) {
                    residual_planes(op, P, Rf, raw);
                    for (int cc = 0; cc <= (op != LP_OP_TXOR); cc++) {
                        if (op != LP_OP_TXOR && !(cc ? try_cc1 : try_cc0)) continue;
                        int cost = eval_bounded(raw, op == LP_OP_TXOR, cc, res, &sh, 24, bestcost);
                        if (cost == INT_MAX) continue;
                        CAND(op * 2 + cc, cost);
                        if (cost < bestcost) { bestcost = cost; kind = LP_K_CODED | cc << 3; arg = op << 2 | sh; memcpy(best_res, res, sizeof res); }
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
                            int cost = eval_bounded(raw, 0, cc, res, &sh, 24, bestcost);
                            if (cost == INT_MAX) continue;
                            CAND(8 + i + 4 * cc, cost);
                            if (cost < bestcost) {
                                bestcost = cost; kind = LP_K_MCRES | cc << 3; arg = i << 2 | sh; mvx = cx[i]; mvy = cy[i];
                                memcpy(best_res, res, sizeof res);
                            }
                        }
                    }
                    /* kinds 3/4: explicit vector. Seeded diamond search: start from the best of
                       {0, G0, G1, left, top}, then refine with steps R/2 .. 1 (in-frame positions only). */
                    const int pk_ = c->pkind[t], lk_ = tx ? c->ckind[t - 1] : 0xFF;
                    const int mv_gate = !fast || c->cfg.fast < 2 || bestcost > 768 || pk_ == LP_K_COPYMV || pk_ == LP_K_MCRESMV ||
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
                                int cost = eval_bounded(raw, 0, cc, res, &sh, 26, bestcost);
                                if (cost == INT_MAX) continue;
                                CAND(16 + cc, cost);
                                if (cost < bestcost) {
                                    bestcost = cost; kind = LP_K_MCRESMV | cc << 3; arg = sh; mvx = bx; mvy = by;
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
            if (has_payload) arg = (arg & ~3) | best_shape_exact(best_res);
            uint8_t e[3] = {(uint8_t)(kind << 4 | arg), (uint8_t)(int8_t)mvx, (uint8_t)(int8_t)mvy};
            hw_put(&hw, e, (base == LP_K_COPYMV || base == LP_K_MCRESMV) ? 3 : 1);
            if (has_payload) {
#ifdef LP_DUMP
                lp_dump_hdr[0] = (uint8_t)lp_dump_frame; lp_dump_hdr[1] = (uint8_t)(lp_dump_frame >> 8);
                lp_dump_hdr[2] = (uint8_t)tx; lp_dump_hdr[3] = (uint8_t)(tx >> 8); lp_dump_hdr[4] = (uint8_t)ty; lp_dump_hdr[5] = (uint8_t)(ty >> 8);
                lp_dump_hdr[6] = (uint8_t)kind; lp_dump_hdr[7] = (uint8_t)arg;
                lp_dump_hdr[8] = (uint8_t)mvx; lp_dump_hdr[9] = (uint8_t)(mvx >> 8); lp_dump_hdr[10] = (uint8_t)mvy; lp_dump_hdr[11] = (uint8_t)(mvy >> 8);
                const uint8_t *pp0 = pp; const uint8_t *wp0 = wb.p; const int wn0 = wb.n;
                (void)pp0; (void)wp0; (void)wn0;
#endif
                pp = write_tile(c, pp, &wb, best_res, arg & 3);
#ifdef LP_DUMP
                if (lp_resf) { /* record: hdr, v0.6 cost in bits of this tile (payload + side), residuals */
                    uint32_t bits = (uint32_t)((pp - pp0) * 8 + ((wb.p - wp0) * 8 + wb.n - wn0));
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
    bw_flush(&wb);
    size_t hl = (size_t)(hw.p - c->hbuf), wl = (size_t)(wb.p - c->wbuf), pl = (size_t)(pp - c->pbuf);
    put16(p, (int)(hl & 0xFFFF)); put16(p + 2, (int)(hl >> 16)); put16(p + 4, (int)(wl & 0xFFFF)); put16(p + 6, (int)(wl >> 16));
    p += 8;
    memcpy(p, c->hbuf, hl); p += hl;
    memcpy(p, c->wbuf, wl); p += wl;
    memcpy(p, c->pbuf, pl); p += pl;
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
    br_t wr = {p + hl, p + hl + wl, 0, 0, 0};
    p += hl + wl; /* p now walks the payload stream */

    uint8_t res[3][TP], blk[T * TROW];
    tside_t ts;
    memset(c->pk, 0, sizeof c->pk);
    for (int ty = 0; ty < c->ty; ty++)
        for (int tx = 0; tx < c->tx; tx++) {
            const int t = ty * c->tx + tx, x0 = tx * T, y0 = ty * T;
            c->mvx[t] = c->mvy[t] = 0;
            if (skipmap[t >> 3] >> (t & 7) & 1) {
                if (key) return 0;
                for (int y = 0; y < T; y++) {
                    size_t o = (size_t)(y0 + y) * stride + (size_t)x0 * 3;
                    memcpy(c->cur + o, c->ref + o, TROW);
                }
                continue;
            }
            const uint8_t *e = hr_next(&hr);
            if (!e) return 0;
            int kind = (e[0] >> 4) & 7, cc = e[0] >> 7, arg = e[0] & 15;
            if (kind > LP_K_MCRESMV || (key && kind != LP_K_CODED)) return 0;
            if (cc && kind != LP_K_CODED && kind != LP_K_MCRES && kind != LP_K_MCRESMV) return 0;
            if (kind == LP_K_CODED) {
                int op = arg >> 2;
                if ((key && op >= LP_OP_TSUB) || (cc && op == LP_OP_TXOR)) return 0;
                if (!read_side(c, &wr, &ts) || !(p = read_groups(p, end, &ts, res, arg & 3))) return 0;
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
                candidates(c, tx, ty, g, cx, cy);
                mvx = cx[i]; mvy = cy[i];
            } else {
                mvx = (int8_t)e[1]; mvy = (int8_t)e[2];
            }
            fetch(c, x0 + mvx, y0 + mvy, blk);
            if (kind == LP_K_COPY || kind == LP_K_COPYMV) {
                for (int y = 0; y < T; y++) memcpy(c->cur + (size_t)(y0 + y) * stride + (size_t)x0 * 3, blk + y * TROW, TROW);
            } else {
                if (!read_side(c, &wr, &ts) || !(p = read_groups(p, end, &ts, res, arg & 3))) return 0;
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
    return (size_t)(p - in);
}
