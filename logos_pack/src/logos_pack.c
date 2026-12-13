/* logos_pack.c — reference implementation v0.10-dev (bitstream version 10), see include/logos_pack.h */
#if defined(__linux__) && !defined(_DEFAULT_SOURCE)
#define _DEFAULT_SOURCE /* posix_memalign, madvise (the tile store in huge pages) */
#endif
#include "logos_pack.h"

#include <limits.h>
#include <math.h>
#ifdef LP_THREADS
#include <pthread.h>
#endif
#include <stdlib.h>
#include <string.h>
#if defined(__linux__)
#include <sys/mman.h>
#endif

#if defined(__SSE2__)
#include <emmintrin.h>
#endif
#if defined(__SSE4_2__)
#include <nmmintrin.h>
#endif
#if defined(__SSSE3__)
#include <tmmintrin.h>
#define LP_HAVE_SSSE3 1
#endif
#if defined(__AVX2__)
#include <immintrin.h>
#define LP_HAVE_AVX2 1
#endif

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#define T 16
#define TP (T * T)
#define TROW (T * 3)          /* bytes per tile row */
#define HDR_BYTES 20 /* 16 + CRC-32C (bytes 16..19) of the whole frame with those 4 bytes left out */
#define MAGIC0 'L'
#define MAGIC1 'P'
#define VERSION 10
#define MAXS 16              /* max slices per frame */
#define MAXT 16              /* max decoder threads */
#define PAN_MAX 32           /* multi-reference panel: max extra reference frames (t-2 .. t-33) */
#ifndef PAN_BUDGET_MB
#define PAN_BUDGET_MB 128.0 /* encoder: panel frames x frame size stays under this, but not below PAN_MIN frames
                               (1080p: 16, 2048x2732: 7, 4K: 5, 8K: 4); mem_limit applies after. V1 held-out data: at 4K/8K
                               4-5 frames match 16 (<= 0.001%) at half the decoder memory */
#endif
#ifndef PAN_MIN
#define PAN_MIN 4
#endif
#ifndef LP_BATCH_MAX
#define LP_BATCH_MAX 64      /* frames per internal batch: per-call bookkeeping (~22 KB a frame) stays bounded */
#endif
#define LP_DELAY 4           /* a frame's symbol counts join the carried model LP_DELAY frames later */
#define NQ 16
#define NB 6
#define NCTXV (NQ * NB)      /* value contexts */
#define HB (NCTXV + 12)      /* + zero-block flag contexts; header nibble contexts from here */
#define NHC 66               /* header nibble contexts (hk_walk) */
#define NCTX (HB + NHC)
#define NS 16
#define LP_HAC 1             /* header streams entropy coded (nibbles, the frame's tables) */
static inline int slice_row(int ty, int s, int S) { return (int)((int64_t)ty * s / S); } /* first tile row of slice s */
static inline int slice_of(int ty, int row, int S) { int s = 0; while (s + 1 < S && slice_row(ty, s + 1, S) <= row) s++; return s; }
#define LP_K_MCRESMV2 5         /* header stream only: LP_K_MCRESMV, bicubic quarter-pel filter */
#define LP_K_REPEAT 6         /* header stream only: repeat previous entry */
#define HMAX 18               /* longest header entry: split tile, 2 + 4 x 4 B */
typedef struct { int16_t dx, dy; uint8_t type, ref, fr; } lp_quarter; /* split tile: source of one 8x8 quarter */
#define SPLIT_HDR 0x9
#ifndef LP_VIDX
#define LP_VIDX 1 /* encoder: indexed header vectors per slice when shorter (decoder always supports them) */
#endif         /* split tile: 0x9_ = COPY kind with the cc bit (never used by COPY) */
enum { Q_MV = 0, Q_IBC = 1, Q_SAME = 2, Q_COLOC = 3, Q_ZERO = 4 /* decoder: Q_COLOC on a keyframe */, Q_MASK = 5 /* decoder: mask holder */ };
static const int q_len[4] = {3, 4, 0, 0};
/* mask split (spec §67): a split entry whose quarter-0 type is SAME (never valid for a quarter): e1 = SAME | A << 2 |
   B << 4 | SAME << 6, then sources A and B (Q_MV or Q_COLOC, coded like quarter sources), then 2 mask bytes: bit i =
   4x4 block i in raster order takes source A. Bit 0 is always 1 (canonical: A is the source of the top-left block);
   all-A masks are invalid. */
static inline int is_mask_e1(uint8_t b1) { return (b1 & 3) == Q_SAME; }
/* the vector a split tile offers its neighbours as a candidate: its first t-1 motion quarter (integer part), else 0 */
static inline void split_vec(const lp_quarter *Q, int16_t *vx, int16_t *vy) {
    for (int q = 0; q < 4; q++) if (Q[q].type == Q_MV && !Q[q].ref) { *vx = Q[q].dx; *vy = Q[q].dy; return; }
    *vx = *vy = 0;
}
static inline int split_len(uint8_t b1) { return 2 + q_len[b1 & 3] + q_len[b1 >> 2 & 3] + q_len[b1 >> 4 & 3] + q_len[b1 >> 6] + (is_mask_e1(b1) ? 2 : 0); }
static void init_tabs(void);

struct lp_ctx;
static void pc_free(struct lp_ctx *c);
typedef struct { uint32_t *g; int32_t *next, *head; int lg; size_t N; } ib_tab; /* intra block copy index (encoder) */
struct lp_ctx {
    int w, h, pw, ph, tx, ty;
    size_t stride;
    uint8_t *cur, *ref;       /* padded RGB24 */
    int16_t *mvx, *mvy;       /* per-tile vector of the frame being coded */
    int16_t *ibx, *iby;       /* decoder: per-tile intra block copy vector (header 0xB_) */
    lp_quarter *qd;           /* split tiles (header 0x9_): 4 quarter sources per tile */
    ib_tab ibt[2];            /* encoder: 16x16 and 8x8 block hashes of cur, chains ascending */
    int ib_on, ib_quiet;      /* encoder: IBC table built this frame; frames since one found a copy */
    int *rdone, rsync;        /* slice decoder: tile rows reconstructed (a copy from a slice above waits for its rows) */
#ifdef LP_THREADS
    pthread_mutex_t rmu; pthread_cond_t rcv;
#endif
    uint8_t *mfr;             /* per-tile quarter-pel fraction fx | fy << 2 (explicit-vector MC residual tiles only) */
    uint8_t *mref;            /* per-tile reference of explicit-vector tiles: 0 = t-1, d >= 2 = frame t-d (panel slot d-2) */
    uint8_t *pan[PAN_MAX];    /* multi-reference panel: pan[k] = frame t-(k+2) (rotated at frame end, no copies) */
    int64_t pan_holds[PAN_MAX]; /* decoder damage: frame index each panel buffer holds */
    int pan_P, pan_n, enc_P, mref_quiet; /* mref_quiet: frames since the panel last paid (encoder gate) */
    int pan_L, pan_sn, mref_fail, mref_miss, mref_deep, mref_init; int64_t efno; double mr_b, mr_e, mr_s, mr_c; /* decayed gate sums: decode base/extra (every frame), bytes saved/total (measured frames) */ /* efno: encoder frame index (decoder-copy replay) */ /* mref_fail: live periods in a row that did not pay (probe backoff); encoder: this frame's live flag; panel slots the decoder holds (pan_n = encoder's own) */  /* panel size declared by the current keyframe, usable slots now, encoder setting */
    uint8_t *hbuf, *mbuf, *lbuf; /* encoder stream scratch: headers, MSB (rANS), LSB (raw) */
    uint8_t *hxbuf; uint64_t *hxkey; /* encoder: indexed header form, scratch per slice */
    uint16_t *hsym; uint8_t *hcbuf; /* encoder: header nibble symbols, coded header streams (per slice regions) */
    uint8_t *hdbuf;           /* decoder: header bytes decoded from the coded streams (per slice regions) */
    uint32_t *sym; size_t msz; /* encoder: queued MSB symbols (ctx | sym << 8 | state << 12) */
    uint8_t (*fres)[3][TP];   /* decoder: residuals of all payload tiles of the frame */
    int *rowpay;              /* decoder: index of the first payload tile of each tile row (ty + 1) */
    int *rneed;               /* batch decoder: reference rows each tile row needs (count) */
    /* decoder damage tracking: a skipped tile is copied from ref only if it changed after the frame the
       destination buffer already holds (static content: most skip copies vanish) */
    int64_t *lastchg;         /* per tile: last frame index whose tile was not skipped */
    int64_t cur_holds, ref_holds; /* frame index held by cur / ref (-1: unknown) */
    uint8_t *cpy;             /* per tile bit: this frame's skipped tile must be copied */
    const uint8_t *cpyp;      /* the bitmap recon uses (own cpy, or the batch's row for this frame) */
    int dmg_ok;               /* the last call was a successful lp_decode_damage */
    int dmg_out;              /* lp_decode_damage: the output buffer holds the previous output, write changed tiles */
    uint8_t *pl_out[3];       /* lp_decode_planes: channel k of each pixel goes to pl_out[k] (NULL = not written) */
    int pl_on;
    uint32_t (*wcnt)[NCTX][16]; /* decoder: per-slice symbol counts */
    struct enc_slice_s *es;   /* encoder: per-slice state */
    struct enc_job_s *ejobs;  /* encoder: slice jobs */
    struct slice_job_s *djobs; /* decoder: slice jobs */
    uint8_t *skipb;           /* encoder: per-tile skip flag */
    uint8_t *pskip, *skm, *skw; /* both: previous frame's skip bitmap (context), decoded bitmap; encoder: coded-map scratch */
    struct lp_pool *pool;     /* worker threads (NULL = single-threaded) */
    uint32_t *gpc, *gpr;      /* encoder: G row|column projections of cur / ref (lossless: ref's = previous cur's) */
    uint32_t *gpart;          /* encoder: per-band partial column sums */
    int have_ref;
    int dom_x, dom_y;         /* dominant vector of previous frame (encoder) */
    uint32_t cnt[NCTX][16];     /* v0.7 model: symbol counts per context */
    uint16_t freq[NCTX][16], cum[NCTX][17], cost[NCTX][16];
    uint8_t slut[NCTX][4096];   /* decoder: symbol of every slot (PTOT), rebuilt with the context's table */
    uint16_t scum[NCTX][17];    /* decoder: the cum that slut holds now (all 0 = nothing written yet) */
    uint8_t slot0[NCTX][64];    /* decoder: first symbol whose range reaches slot block (slot >> 6) */
    uint32_t fc[NCTX][16];     /* symbol counts of the current frame */
    uint32_t pend[LP_DELAY][NCTX][16]; /* counts of the last LP_DELAY frames, not yet in cnt */
    uint64_t fpos;            /* frames coded since create (index into pend) */
    int gpr_ok;               /* encoder: gpr holds the projections of ref */
    struct lp_ctx **slot; int nslot; /* frame-parallel batch: one context per frame in flight */
    uint8_t *pkind, *ckind;   /* encoder: per-tile base kind of the previous / current frame (fast mode) */
    /* v0.9 tile history: content-addressed store of the tiles of past frames (both sides, identical) */
    int hlog; uint32_t hcap, hpos, hframe; double hy_hit, hy_ins; /* encoder: decayed HIST hits / inserted tiles (insert policy) */
    uint8_t *hpix;            /* hcap tiles x 768 bytes (16 rows x 48) */
    uint64_t *hkeys;          /* per slot: content hash (0 = empty) */
    uint32_t *hnext, *hhead, *hfr; /* bucket chains (hcap buckets), per-slot frame stamp */
    uint32_t *hidx;           /* decoder: per tile, store slot of a HIST tile */
    uint64_t *hkey_t; int *htile; /* store update scratch: hashes / indices of the frame's changed tiles */
    unsigned tgen; /* encoder: generation of the cost tables (unique across contexts; keys the G-cost cache) */
    int frame_no, cc_prev_pct; /* encoder: frames coded since key; % of payload tiles cross-channel last frame */
    /* v0.10 encoder: phase-correlation global vector candidates (G channel decimated by pcd, FFT pcn x pcm) */
    int pc_quiet, npcv, pcvx[2], pcvy[2]; /* gate: frames in a row PC's own vectors went unused; this frame's PC-only vectors */
    int pcd, pcn, pcm, pc_ok, pc_fresh; /* pc_ok: pcrre/pcrim hold the spectrum of ref; pc_fresh: pccre/pccim hold cur's */
    float *pcre, *pcim;        /* work (pcn x pcm, split complex) */
    float *pcrre, *pcrim, *pccre, *pccim; /* spectra of ref / cur */
    float *pctwr, *pctwi;      /* twiddles for max(pcn, pcm) */
    int32_t *pcl;              /* sampled changed tiles (x0, y0) */
    float *pcwx, *pcwy; int pcdw, pcdh, pcx0, pcy0; /* Hann window; decimated region size and origin (pixels) */
    /* v0.10 value map (keyframes, bit 7 of byte 3): mapped channels are coded as ranks 0..k-1 of the values the
       keyframe's bitmap lists. A value outside the map drops that channel's map (never mapped again in this stream)
       in an ordinary frame: bit 7 + the new mask; both sides convert ref and the tile store back to values */
    int vtrial;                /* encoder: this context is a keyframe trial (no nested trial) */
    uint8_t vmask, vdead, vdrop, vext; /* channels mapped now / encoder: disabled for the rest of the stream / dropped now */
    uint8_t vfwd[3][256], vinv[3][256], vbits[3][32];
    lp_config cfg;
    size_t mem, mtot_v, *mtot, emem, hmem, mlimit; /* memory: own counted bytes, the root's counter (slots share it), encoder-only bytes (not counted), history store bytes, limit */
    int role, err;            /* buffers allocated: 1 encoder, 2 decoder; last error (lp_error) */
};

#if defined(__GNUC__) || defined(__clang__)
static inline int bitlen8(unsigned v) { return v ? 32 - __builtin_clz(v) : 0; }
#else
static inline int bitlen8(unsigned v) { int n = 0; while (v) { n++; v >>= 1; } return n; }
#endif
#if !defined(__SSSE3__) /* the SSSE3 build unzigzags 16 at a time (res_ev_row) */
static inline uint8_t unzz(uint8_t z) { return (uint8_t)((z >> 1) ^ (uint8_t)(-(int)(z & 1))); }
#endif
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
typedef struct lp_pool lp_pool;
static int slices_alloc(lp_ctx *c, int role);
static void slices_free(lp_ctx *c);
/* ---------------- thread pool (persistent; the calling thread works too) ---------------- */
struct lp_pool {
#ifdef LP_THREADS
    pthread_t th[MAXT];
    int n;                       /* worker threads created (besides the caller) */
    int alive;                   /* of those, started: a run waits only for these (a thread may start late:
                                    WebAssembly threads beyond the preallocated pool start once the caller yields) */
    pthread_mutex_t mu;
    pthread_cond_t go, done;
    void (*fn)(void *, int);
    void *arg;
    int njobs, next, active, gen, quit;
#else
    int unused;
#endif
};
#ifdef LP_THREADS
static void *pool_main(void *a) {
    lp_pool *p = (lp_pool *)a;
    pthread_mutex_lock(&p->mu);
    int seen = p->gen;           /* a run already under way does not count on this thread */
    p->alive++;
    for (;;) {
        while (p->gen == seen && !p->quit) pthread_cond_wait(&p->go, &p->mu);
        if (p->quit) break;
        seen = p->gen;
        while (p->next < p->njobs) {
            const int j = p->next++;
            pthread_mutex_unlock(&p->mu);
            p->fn(p->arg, j);
            pthread_mutex_lock(&p->mu);
        }
        if (--p->active == 0) pthread_cond_signal(&p->done);
    }
    pthread_mutex_unlock(&p->mu);
    return NULL;
}
#endif
static lp_pool *pool_create(int threads) {
#ifdef LP_THREADS
    if (threads < 2) return NULL;
    if (threads > MAXT) threads = MAXT;
    lp_pool *p = (lp_pool *)calloc(1, sizeof *p);
    if (!p) return NULL;
    pthread_mutex_init(&p->mu, NULL); pthread_cond_init(&p->go, NULL); pthread_cond_init(&p->done, NULL);
    for (int i = 0; i < threads - 1; i++) {
        if (pthread_create(&p->th[i], NULL, pool_main, p)) break;
        p->n++;
    }
    return p;
#else
    (void)threads;
    return NULL;
#endif
}
static void pool_destroy(lp_pool *p) {
#ifdef LP_THREADS
    if (!p) return;
    pthread_mutex_lock(&p->mu); p->quit = 1; pthread_cond_broadcast(&p->go); pthread_mutex_unlock(&p->mu);
    for (int i = 0; i < p->n; i++) pthread_join(p->th[i], NULL);
    pthread_mutex_destroy(&p->mu); pthread_cond_destroy(&p->go); pthread_cond_destroy(&p->done);
    free(p);
#else
    (void)p;
#endif
}
/* run fn(arg, 0..njobs-1) on the pool and the calling thread; returns when all jobs are done */
static void pool_run(lp_pool *p, void (*fn)(void *, int), void *arg, int njobs) {
#ifdef LP_THREADS
    if (p && p->n && njobs > 1) {
        pthread_mutex_lock(&p->mu);
        if (!p->alive) {             /* no helper has started yet: run here */
            pthread_mutex_unlock(&p->mu);
            for (int j = 0; j < njobs; j++) fn(arg, j);
            return;
        }
        p->fn = fn; p->arg = arg; p->njobs = njobs; p->next = 0; p->active = p->alive; p->gen++;
        pthread_cond_broadcast(&p->go);
        while (p->next < p->njobs) {
            const int j = p->next++;
            pthread_mutex_unlock(&p->mu);
            fn(arg, j);
            pthread_mutex_lock(&p->mu);
        }
        while (p->active) pthread_cond_wait(&p->done, &p->mu);
        pthread_mutex_unlock(&p->mu);
        return;
    }
#else
    (void)p;
#endif
    for (int j = 0; j < njobs; j++) fn(arg, j);
}

/* ---------------- v0.9 tile history (kind 7 HIST) ----------------
   Store of hcap = 2^hlog tiles. After every frame, both sides insert each non-skipped tile of the
   reconstructed frame in raster order: a tile whose content is already stored is moved to the head (its old
   slot is freed), others take the head slot, evicting its occupant. Keyframes empty the store. A HIST tile
   copies store slot idx (as the store stood after the previous frame). The hash only decides dedupe (same on
   both sides); the encoder verifies every match byte for byte, so a collision can never break losslessness. */
#define HNONE 0xFFFFFFFFu
#define HIST_COST 384 /* 3-byte entry, in 1/16 bit */
static uint64_t tile_hash(const uint8_t *p, size_t stride) {
    uint64_t a = 0x243F6A8885A308D3ull, b = 0x13198A2E03707344ull;
    for (int y = 0; y < T; y++, p += stride)
        for (int k = 0; k < TROW; k += 16) {
            uint64_t u, v; memcpy(&u, p + k, 8); memcpy(&v, p + k + 8, 8);
            a = (a ^ u) * 0x9E3779B97F4A7C15ull; a ^= a >> 29;
            b = (b ^ v) * 0xC2B2AE3D27D4EB4Full; b ^= b >> 31;
        }
    uint64_t h = a ^ (b * 0x165667B19E3779F9ull);
    return (h ^ (h >> 32)) | 1;
}
static inline uint32_t hbucket(const lp_ctx *c, uint64_t k) { return (uint32_t)((k * 0x9E3779B97F4A7C15ull) >> (64 - c->hlog)); }
#define MX_CHK 0 /* counted, refused past the limit */
#define MX_ENC 1 /* encoder only: not counted */
static void *mx(lp_ctx *c, size_t n, int zero, int kind) {
    if (kind == MX_CHK && (n > c->mlimit || *c->mtot > c->mlimit - n)) { c->err = LP_E_MEMLIMIT; return NULL; }
    void *p = zero ? calloc(1, n) : malloc(n);
    if (!p) { c->err = LP_E_NOMEM; return NULL; }
    if (kind == MX_CHK) { c->mem += n; *c->mtot += n; } else c->emem += n;
    return p;
}
/* the tile store (hcap x 768 B, 96 MiB at hist 17): on Linux in 2 MiB-aligned memory marked for transparent huge pages.
   It fills as a ring over the first frames; with 4 KiB pages every new page of it is a fault (most of the store update
   time until the ring wraps), and its random reads (history fetches) miss the TLB. Freed with free(). */
static void *mx_store(lp_ctx *c, size_t n) {
#if defined(__linux__) && defined(MADV_HUGEPAGE)
    if (n > c->mlimit || *c->mtot > c->mlimit - n) { c->err = LP_E_MEMLIMIT; return NULL; }
    void *p = NULL;
    if (posix_memalign(&p, (size_t)1 << 21, n)) { c->err = LP_E_NOMEM; return NULL; }
    (void)madvise(p, n, MADV_HUGEPAGE); /* advice only: without it (or if refused) the store works the same */
    c->mem += n; *c->mtot += n;
    return p;
#else
    return mx(c, n, 0, MX_CHK);
#endif
}
static void hist_free(lp_ctx *c) { c->mem -= c->hmem; *c->mtot -= c->hmem; c->hmem = 0; free(c->hpix); free(c->hkeys); free(c->hnext); free(c->hhead); free(c->hfr); c->hpix = NULL; c->hkeys = NULL; c->hnext = c->hhead = c->hfr = NULL; c->hlog = 0; c->hcap = 0; }
static void hist_reset(lp_ctx *c) {
    if (!c->hlog) return;
    memset(c->hkeys, 0, (size_t)c->hcap * sizeof *c->hkeys);
    memset(c->hhead, 0xFF, (size_t)c->hcap * sizeof *c->hhead);
    c->hpos = 0; c->hframe = 0;
}
static int hist_alloc(lp_ctx *c, int lg) {
    if (lg == c->hlog) return 1;
    hist_free(c);
    if (!lg) return 1;
    if (lg < 8 || lg > 20) return 0;
    const size_t m0 = c->mem;
    c->hlog = lg; c->hcap = 1u << lg;
    c->hpix = (uint8_t *)mx_store(c, (size_t)c->hcap * T * TROW);
    c->hkeys = c->hpix ? (uint64_t *)mx(c, (size_t)c->hcap * sizeof *c->hkeys, 0, MX_CHK) : NULL;
    c->hnext = c->hkeys ? (uint32_t *)mx(c, (size_t)c->hcap * 4, 0, MX_CHK) : NULL; c->hhead = c->hnext ? (uint32_t *)mx(c, (size_t)c->hcap * 4, 0, MX_CHK) : NULL;
    c->hfr = c->hhead ? (uint32_t *)mx(c, (size_t)c->hcap * 4, 0, MX_CHK) : NULL;
    c->hmem = c->mem - m0; /* the store (freed with it); the per-tile arrays below stay */
    if (!c->hidx && c->hfr) c->hidx = (uint32_t *)mx(c, (size_t)c->tx * c->ty * 4, 0, MX_CHK);
    if (!c->hkey_t && c->hidx) c->hkey_t = (uint64_t *)mx(c, (size_t)c->tx * c->ty * 8, 0, MX_CHK);
    if (!c->htile && c->hkey_t) c->htile = (int *)mx(c, (size_t)c->tx * c->ty * sizeof(int), 0, MX_CHK);
    if (!c->hpix || !c->hkeys || !c->hnext || !c->hhead || !c->hfr || !c->hidx || !c->hkey_t || !c->htile) { hist_free(c); return 0; }
    hist_reset(c);
    return 1;
}
static int64_t hist_find(const lp_ctx *c, uint64_t k) {
    for (uint32_t s = c->hhead[hbucket(c, k)]; s != HNONE; s = c->hnext[s]) if (c->hkeys[s] == k) return s;
    return -1;
}
static void hist_unlink(lp_ctx *c, uint32_t s) {
    uint32_t *pp = &c->hhead[hbucket(c, c->hkeys[s])];
    while (*pp != s) pp = &c->hnext[*pp];
    *pp = c->hnext[s]; c->hkeys[s] = 0;
}
/* insert the non-skipped tiles of frame buf: skip = per-tile bytes (encoder) or bits (decoder). Three passes:
   hash every changed tile (parallel, by tile ranges), then the table work in raster order with the bucket heads and
   evicted slots prefetched a few tiles ahead (the table is DRAM-sized: misses dominate otherwise), then copy the
   inserted tiles into their slots (parallel). Inserted tiles take consecutive slots from hpos, so the copies are
   fixed by the serial pass and only the last hcap of them survive when one frame inserts more than hcap. */
#define HPF 8
#define HJOBS 16
typedef struct { lp_ctx *c; const uint8_t *buf, *skb, *skbits; int n; uint32_t pos0; } hist_job;
static void hist_hash_job(void *a, int j) {
    const hist_job *H = (const hist_job *)a; lp_ctx *c = H->c;
    const int nt = c->tx * c->ty, t0 = (int)((int64_t)nt * j / HJOBS), t1 = (int)((int64_t)nt * (j + 1) / HJOBS);
    for (int t = t0; t < t1; t++) {
        if (H->skb ? H->skb[t] : (H->skbits[t >> 3] >> (t & 7) & 1)) continue;
        c->hkey_t[t] = tile_hash(H->buf + (size_t)(t / c->tx) * T * c->stride + (size_t)(t % c->tx) * TROW, c->stride);
    }
}
static void hist_copy_job(void *a, int j) {
    const hist_job *H = (const hist_job *)a; const lp_ctx *c = H->c;
    const int i0 = (int)((int64_t)H->n * j / HJOBS), i1 = (int)((int64_t)H->n * (j + 1) / HJOBS);
    for (int i = i0; i < i1; i++) {
        const int t = c->htile[i];
        const uint8_t *src = H->buf + (size_t)(t / c->tx) * T * c->stride + (size_t)(t % c->tx) * TROW;
        uint8_t *d = c->hpix + (size_t)((H->pos0 + (uint32_t)i) & (c->hcap - 1)) * T * TROW;
#if defined(__SSE2__)
        for (int y = 0; y < T; y++) /* streaming stores: the store is cold, skip the read-for-ownership */
            for (int k2 = 0; k2 < TROW; k2 += 16)
                _mm_stream_si128((__m128i *)(d + y * TROW + k2), _mm_loadu_si128((const __m128i *)(src + (size_t)y * c->stride + k2)));
#else
        for (int y = 0; y < T; y++) memcpy(d + y * TROW, src + (size_t)y * c->stride, TROW);
#endif
    }
#if defined(__SSE2__)
    _mm_sfence();   /* this thread's streaming stores are visible before the job counts as done */
#endif
}
static void hist_update(lp_ctx *c, const uint8_t *buf, const uint8_t *skipbytes, const uint8_t *skipbits) {
    if (!c->hlog) return;
    c->hframe++;
    const int nt = c->tx * c->ty;
    hist_job H = {c, buf, skipbytes, skipbits, 0, 0};
    pool_run(c->pool, hist_hash_job, &H, HJOBS);
    int n = 0;
    for (int t = 0; t < nt; t++) if (!(skipbytes ? skipbytes[t] : (skipbits[t >> 3] >> (t & 7) & 1))) c->htile[n++] = t;
    const uint32_t pos0 = c->hpos;
    int m = 0;   /* inserted tiles, compacted into htile[0..m) in order (m <= i: in place) */
    for (int i = 0; i < n; i++) {
        if (i + HPF < n) {
            __builtin_prefetch(&c->hhead[hbucket(c, c->hkey_t[c->htile[i + HPF]])]);
            const uint32_t es = (c->hpos + HPF) & (c->hcap - 1);
            __builtin_prefetch(&c->hkeys[es + HPF < c->hcap ? es + HPF : es]);
            if (c->hkeys[es]) __builtin_prefetch(&c->hhead[hbucket(c, c->hkeys[es])]);
        }
        const int t = c->htile[i];
        const uint64_t k = c->hkey_t[t];
        const int64_t f = hist_find(c, k);
        if (f >= 0) { if (c->hfr[f] == c->hframe) continue; hist_unlink(c, (uint32_t)f); }
        const uint32_t s = c->hpos;
        if (c->hkeys[s]) hist_unlink(c, s);
        c->htile[m++] = t;
        c->hkeys[s] = k; c->hfr[s] = c->hframe;
        const uint32_t b = hbucket(c, k);
        c->hnext[s] = c->hhead[b]; c->hhead[b] = s;
        c->hpos = (s + 1) & (c->hcap - 1);
    }
    /* copies: only the last hcap inserts hold their slot at the end of the frame */
    const int skip = m > (int)c->hcap ? m - (int)c->hcap : 0;
    H.n = m - skip; H.pos0 = pos0 + (uint32_t)skip;
    if (skip) memmove(c->htile, c->htile + skip, (size_t)H.n * sizeof *c->htile);
    pool_run(c->pool, hist_copy_job, &H, HJOBS);
}
/* encoder: store slot holding exactly the tile at (x0, y0) of cur, or -1 */
static int64_t hist_match(const lp_ctx *c, int x0, int y0) {
    const uint8_t *src = c->cur + (size_t)y0 * c->stride + (size_t)x0 * 3;
    const uint64_t k = tile_hash(src, c->stride);
    for (uint32_t s = c->hhead[hbucket(c, k)]; s != HNONE; s = c->hnext[s]) {
        if (c->hkeys[s] != k) continue;
        const uint8_t *d = c->hpix + (size_t)s * T * TROW;
        int eq = 1;
        for (int y = 0; y < T && eq; y++) eq = !memcmp(d + y * TROW, src + (size_t)y * c->stride, TROW);
        if (eq) return s;
    }
    return -1;
}

/* ---------------- memory: one allocator, a counted total and a limit ----------------
   Counted (against cfg.mem_limit): the context, shared and decoder buffers, the history store, panel frames and the
   slot contexts of batch calls (they share the root's counter). Encoder-only scratch is allocated on the first
   encode and not counted: the limit is the decoder's budget, which the encoder respects by shaping the stream. */
static size_t slice_job_size(void);
static size_t mem_limit_of(const lp_config *cfg) { return !cfg || !cfg->mem_limit ? (size_t)LP_MEM_DEFAULT : cfg->mem_limit; }
typedef struct { size_t n, nt, ty; } msz_t; /* frame bytes (padded), tiles, tile rows */
static msz_t msz_of(int w, int h) { const size_t pw = (size_t)(w + T - 1) / T * T, ph = (size_t)(h + T - 1) / T * T; return (msz_t){pw * 3 * ph, (pw / T) * (ph / T), ph / T}; }
static size_t mem_shared(msz_t m) {
    return sizeof(lp_ctx) + 2 * (m.n + 32) + m.nt * (2 + 2 + 1 + 1) + m.nt * 4 * sizeof(lp_quarter) + m.nt * HMAX + 16
         + 2 * (m.nt / 8 + 8) + m.nt * sizeof(int64_t);
}
static size_t mem_dec(msz_t m) {
    return m.nt * 4 + m.nt * HMAX + 256 * MAXS + m.nt * 3 * TP + 3 * (m.ty + 1) * sizeof(int) + MAXS * sizeof(uint32_t[NCTX][NS])
         + m.nt / 8 + 1 + MAXS * slice_job_size();
}
static size_t mem_hist(msz_t m, int lg) { return lg ? ((size_t)1 << lg) * (T * TROW + 8 + 3 * 4) + m.nt * (4 + 8 + sizeof(int)) : 0; }
static size_t mem_pan(msz_t m, int P) { return (size_t)P * (m.n + 32); }
size_t lp_decode_mem(int width, int height, int hist, int panel) {
    if (width <= 0 || height <= 0 || hist < 0 || hist > 20 || panel < 0 || panel > PAN_MAX) return 0;
    const msz_t m = msz_of(width, height);
    return mem_shared(m) + mem_dec(m) + mem_hist(m, hist) + mem_pan(m, panel);
}
size_t lp_mem_used(const lp_ctx *c) { return *c->mtot; }
int lp_error(const lp_ctx *c) { return c->err; }
int lp_frame_info(const uint8_t *in, size_t len, lp_frameinfo *fi) {
    if (len < HDR_BYTES || in[0] != MAGIC0 || in[1] != MAGIC1 || in[2] != VERSION) return 0;
    memset(fi, 0, sizeof *fi);
    fi->key = in[3] & 1; fi->width = in[4] | in[5] << 8; fi->height = in[6] | in[7] << 8; fi->hist = (in[3] >> 1) & 31;
    fi->panel = fi->key ? (int16_t)(in[8] | in[9] << 8) : -1;
    if (fi->key) fi->mem = lp_decode_mem(fi->width, fi->height, fi->hist, fi->panel);
    return 1;
}
/* encoder buffers (first encode) */
static int enc_alloc(lp_ctx *c) {
    if (c->role & 1) return 1;
    const size_t nt = (size_t)c->tx * c->ty;
    c->pkind = (uint8_t *)mx(c, nt, 0, MX_ENC); c->ckind = (uint8_t *)mx(c, nt, 0, MX_ENC);
    c->hxbuf = (uint8_t *)mx(c, nt * HMAX + 16, 0, MX_ENC); c->hxkey = (uint64_t *)mx(c, (nt * 4 + 4) * sizeof *c->hxkey, 0, MX_ENC);
    c->hsym = (uint16_t *)mx(c, (2 * nt * HMAX + 256 * MAXS) * sizeof *c->hsym, 0, MX_ENC); c->hcbuf = (uint8_t *)mx(c, 3 * nt * HMAX + 64 * MAXS, 0, MX_ENC);
    c->msz = nt * (3 * TP + 48) * 2 + 64 * MAXS;
    c->mbuf = (uint8_t *)mx(c, c->msz, 0, MX_ENC);
    c->lbuf = (uint8_t *)mx(c, nt * 3 * TP + 16, 0, MX_ENC);
    c->sym = (uint32_t *)mx(c, nt * (3 * TP + 48) * sizeof *c->sym, 0, MX_ENC);
    c->skipb = (uint8_t *)mx(c, nt, 0, MX_ENC);
    c->skw = (uint8_t *)mx(c, nt / 8 + 64, 0, MX_ENC);
    if (!c->pkind || !c->ckind || !c->hxbuf || !c->hxkey || !c->hsym || !c->hcbuf || !c->mbuf || !c->lbuf || !c->sym || !c->skipb || !c->skw || !slices_alloc(c, 1)) return 0;
    memset(c->pkind, 0xFF, nt);
    c->role |= 1;
    return 1;
}
/* decoder buffers (first decode); counted */
static int dec_alloc(lp_ctx *c) {
    if (c->role & 2) return 1;
    const size_t nt = (size_t)c->tx * c->ty;
    if (!c->ibx) c->ibx = (int16_t *)mx(c, nt * sizeof *c->ibx, 1, MX_CHK);
    if (!c->iby) c->iby = (int16_t *)mx(c, nt * sizeof *c->iby, 1, MX_CHK);
    if (!c->hdbuf) c->hdbuf = (uint8_t *)mx(c, nt * HMAX + 256 * MAXS, 0, MX_CHK);
    if (!c->fres) c->fres = mx(c, nt * sizeof *c->fres, 0, MX_CHK);
    if (!c->rowpay) c->rowpay = (int *)mx(c, ((size_t)c->ty + 1) * sizeof *c->rowpay, 0, MX_CHK);
    if (!c->rneed) c->rneed = (int *)mx(c, ((size_t)c->ty + 1) * sizeof *c->rneed, 0, MX_CHK);
    if (!c->rdone) c->rdone = (int *)mx(c, ((size_t)c->ty + 1) * sizeof *c->rdone, 0, MX_CHK);
    if (!c->wcnt) c->wcnt = mx(c, MAXS * sizeof *c->wcnt, 0, MX_CHK);
    if (!c->cpy) c->cpy = (uint8_t *)mx(c, nt / 8 + 1, 0, MX_CHK);
    if (!c->ibx || !c->iby || !c->hdbuf || !c->fres || !c->rowpay || !c->rneed || !c->rdone || !c->wcnt || !c->cpy || !slices_alloc(c, 2)) return 0;
    c->role |= 2;
    return 1;
}
lp_ctx *lp_create_cfg(int width, int height, const lp_config *cfg) {
    if (width <= 0 || height <= 0 || width > 65535 || height > 65535) return NULL;
    init_tabs();
    const size_t lim = mem_limit_of(cfg);
    if (sizeof(lp_ctx) > lim) return NULL;
    lp_ctx *c = (lp_ctx *)calloc(1, sizeof *c);
    if (!c) return NULL;
    c->mtot = &c->mtot_v; c->mlimit = lim; c->mem = c->mtot_v = sizeof *c;
    c->w = width; c->h = height;
    c->pw = (width + T - 1) / T * T; c->ph = (height + T - 1) / T * T;
    c->tx = c->pw / T; c->ty = c->ph / T;
    c->stride = (size_t)c->pw * 3;
    size_t n = c->stride * c->ph, nt = (size_t)c->tx * c->ty;
    c->cur = (uint8_t *)mx(c, n + 32, 0, MX_CHK); /* +32: SIMD loads may read past last row end */
    c->ref = (uint8_t *)mx(c, n + 32, 0, MX_CHK);
    c->mvx = (int16_t *)mx(c, nt * sizeof *c->mvx, 1, MX_CHK);
    c->mvy = (int16_t *)mx(c, nt * sizeof *c->mvy, 1, MX_CHK);
    c->mfr = (uint8_t *)mx(c, nt, 1, MX_CHK);
    c->mref = (uint8_t *)mx(c, nt, 1, MX_CHK);
    c->qd = (lp_quarter *)mx(c, nt * 4 * sizeof *c->qd, 1, MX_CHK);
    c->cc_prev_pct = 50;
    c->hbuf = (uint8_t *)mx(c, nt * HMAX + 16, 0, MX_CHK); /* per tile at most a split entry (18 B), or 3-4 B + a reference prefix */
    c->pskip = (uint8_t *)mx(c, nt / 8 + 8, 1, MX_CHK); c->skm = (uint8_t *)mx(c, nt / 8 + 8, 1, MX_CHK);
    c->lastchg = (int64_t *)mx(c, nt * sizeof *c->lastchg, 0, MX_CHK);
    c->cur_holds = c->ref_holds = -1;
    if (c->lastchg) for (size_t t = 0; t < nt; t++) c->lastchg[t] = INT64_MAX; /* unknown: always copy */
    if (!c->cur || !c->ref || !c->mvx || !c->mvy || !c->qd || !c->mfr || !c->mref || !c->hbuf || !c->pskip || !c->skm || !c->lastchg) { lp_destroy(c); return NULL; }
    memset(c->cur + n, 0, 32); memset(c->ref + n, 0, 32);
    c->cfg.search_range = 8; c->cfg.global_range = 64;
    if (cfg) c->cfg = *cfg;
    if (c->cfg.search_range > 32) c->cfg.search_range = 32;
    if (c->cfg.global_range > 512) c->cfg.global_range = 512;
    { int P = c->cfg.panel == 0 ? 16 : c->cfg.panel < 0 ? 0 : c->cfg.panel;
      if (P > PAN_MAX) P = PAN_MAX;
      while (P > PAN_MIN && (double)P * (double)(n + 32) > PAN_BUDGET_MB * 1048576.0) P--; /* encoder panel budget */
      /* the stream's decoder must fit the limit: drop the larger of panel / history store first */
      int lg = c->cfg.hist; const msz_t m = msz_of(width, height);
      while ((P || lg) && mem_shared(m) + mem_dec(m) + mem_hist(m, lg) + mem_pan(m, P) > c->mlimit) {
          if (P && mem_pan(m, P) >= mem_hist(m, lg)) P--; else lg = lg > 8 ? lg - 1 : 0;
      }
      c->cfg.hist = lg;
      c->enc_P = P; }
    c->pool = pool_create(c->cfg.threads);
#ifdef LP_THREADS
    pthread_mutex_init(&c->rmu, NULL); pthread_cond_init(&c->rcv, NULL);
#endif
    if (c->cfg.hist && !hist_alloc(c, c->cfg.hist)) { lp_destroy(c); return NULL; }
    return c;
}
lp_ctx *lp_create(int width, int height) { return lp_create_cfg(width, height, NULL); }
void lp_destroy(lp_ctx *c) {
#ifdef LP_SHPROBE
    { void sh_report(void); sh_report(); }
#elif defined(LP_RTPROBE)
    { void rt_report(void); rt_report(); }
#endif
#ifdef LP_PTPROBE
    { void pt_report(void); pt_report(); }
#endif
#ifdef LP_IBCPROBE
    { void ib_report(void); if (c && !c->nslot) ib_report(); }
#endif
    if (!c) return;
    if (c->mtot != &c->mtot_v) *c->mtot -= c->mem; /* a slot: leaves the root's count */
    free(c->cur); free(c->ref); free(c->mvx); free(c->mvy); free(c->ibx); free(c->iby); free(c->qd); for (int k = 0; k < 2; k++) { free(c->ibt[k].g); free(c->ibt[k].next); free(c->ibt[k].head); } free(c->mfr); free(c->mref); for (int k = 0; k < PAN_MAX; k++) free(c->pan[k]); free(c->pkind); free(c->ckind);
    free(c->hbuf); free(c->hxbuf); free(c->hxkey); free(c->hsym); free(c->hcbuf); free(c->hdbuf); free(c->mbuf); free(c->lbuf); free(c->sym); free(c->fres); free(c->rowpay); free(c->rneed); free(c->lastchg); free(c->cpy); free(c->wcnt);
    slices_free(c);
    free(c->skipb); free(c->pskip); free(c->skm); free(c->skw); free(c->gpc); free(c->gpr); free(c->gpart);
    pc_free(c); hist_free(c); free(c->hidx); free(c->hkey_t); free(c->htile);
    for (int i = 0; i < c->nslot; i++) lp_destroy(c->slot[i]);
    free(c->slot);
    pool_destroy(c->pool);
#ifdef LP_THREADS
    pthread_mutex_destroy(&c->rmu); pthread_cond_destroy(&c->rcv);
#endif
    free(c->rdone);
    free(c);
}
void lp_reset(lp_ctx *c) { c->have_ref = 0; c->pan_n = 0; c->pc_quiet = 0; c->vmask = c->vdead = 0; c->pc_ok = 0; c->dom_x = c->dom_y = 0; hist_reset(c); }

/* multi-reference panel: buffers for P slots (kept when P shrinks), none usable until frames arrive */
static int pan_alloc(lp_ctx *c, int P) {
    for (int k = 0; k < P; k++)
        if (!c->pan[k]) { /* not zeroed: a slot is read only after a whole frame was written into it (decoder rejects
                               references beyond pan_n); only the 32-byte read-past tail must be zero */
            const size_t n = c->stride * (size_t)c->ph;
            if (!(c->pan[k] = (uint8_t *)mx(c, n + 32, 0, MX_CHK))) return 0;
            memset(c->pan[k] + n, 0, 32); c->pan_holds[k] = -1;
        }
    return 1;
}
/* frame end: ref (t-1) becomes panel slot 0 (t-2), cur becomes ref, and the buffer leaving the panel (or the old
   ref without one) is the next cur. idx = index of the frame just coded; cur_holds / ref_holds follow the buffers */
static void pan_swap(lp_ctx *c, int key, int64_t idx, int rot) {
    uint8_t *spare = c->ref; int64_t sh = c->ref_holds;
    const int P = c->pan_P;
    if (P > 0 && !rot) c->pan_n = 0; /* frame not live: plain swap, the panel restarts when frames are live again */
    if (P > 0 && rot) {
        spare = c->pan[P - 1]; sh = c->pan_holds[P - 1];
        memmove(&c->pan[1], &c->pan[0], (size_t)(P - 1) * sizeof *c->pan);
        memmove(&c->pan_holds[1], &c->pan_holds[0], (size_t)(P - 1) * sizeof *c->pan_holds);
        c->pan[0] = c->ref; c->pan_holds[0] = c->ref_holds;
        c->pan_n = key ? 0 : c->pan_n < P ? c->pan_n + 1 : P; /* slot 0 holds the pre-key frame after a keyframe */
    }
    c->ref = c->cur; c->cur = spare; c->ref_holds = idx; c->cur_holds = sh; c->have_ref = 1;
}

size_t lp_max_frame_bytes(int width, int height) {
    size_t tiles = (size_t)((width + T - 1) / T) * ((height + T - 1) / T);
    return HDR_BYTES + 97 + (tiles + 7) / 8 + 8 + 108 * 97 / 8 + 16 + MAXS * (8 + 4 * 8 + 1) + tiles * (HMAX + (3 * TP + 48) * 2 + 3 * TP) + 64;
}

static void load_padded_to(const lp_ctx *c, uint8_t *dst, const uint8_t *rgb) {
    for (int y = 0; y < c->ph; y++) {
        int sy = y < c->h ? y : c->h - 1;
        uint8_t *d = dst + (size_t)y * c->stride;
        memcpy(d, rgb + (size_t)sy * c->w * 3, (size_t)c->w * 3);
        for (int x = c->w; x < c->pw; x++) memcpy(d + x * 3, d + (c->w - 1) * 3, 3);
    }
}
static void load_padded(lp_ctx *c, const uint8_t *rgb) { load_padded_to(c, c->cur, rgb); }

/* value map: channels using at most VMAP_MAX values on a keyframe are coded as ranks (prediction and residuals
   see a compact alphabet; measured csgo 2.43 -> 2.62) */
#ifndef VMAP_MAX
#define VMAP_MAX 232
#endif
static void vmap_build(lp_ctx *c, int ch) { /* vbits[ch] -> vfwd / vinv */
    int k = 0;
    for (int v = 0; v < 256; v++) {
        c->vinv[ch][v] = 0;
        if (c->vbits[ch][v >> 3] >> (v & 7) & 1) { c->vfwd[ch][v] = (uint8_t)k; c->vinv[ch][k++] = (uint8_t)v; }
        else c->vfwd[ch][v] = 0;
    }
}
static void vmap_apply(const uint8_t lut[3][256], int mask, uint8_t *d, size_t npix) {
    const uint8_t *l0 = lut[0], *l1 = lut[1], *l2 = lut[2];
    switch (mask & 7) { /* the mask is hoisted: one loop per channel set */
    case 7: for (size_t i = 0; i < npix; i++, d += 3) { d[0] = l0[d[0]]; d[1] = l1[d[1]]; d[2] = l2[d[2]]; } break;
    case 1: for (size_t i = 0; i < npix; i++, d += 3) d[0] = l0[d[0]]; break;
    case 2: for (size_t i = 0; i < npix; i++, d += 3) d[1] = l1[d[1]]; break;
    case 4: for (size_t i = 0; i < npix; i++, d += 3) d[2] = l2[d[2]]; break;
    case 3: for (size_t i = 0; i < npix; i++, d += 3) { d[0] = l0[d[0]]; d[1] = l1[d[1]]; } break;
    case 5: for (size_t i = 0; i < npix; i++, d += 3) { d[0] = l0[d[0]]; d[2] = l2[d[2]]; } break;
    case 6: for (size_t i = 0; i < npix; i++, d += 3) { d[1] = l1[d[1]]; d[2] = l2[d[2]]; } break;
    default: break;
    }
}
/* change the maps of channels `chg` mid-stream: ref and the tile store are converted through lut (extend: old rank ->
   new rank; drop: rank -> value) and the store is rehashed in slot order, identically on both sides (each lut is
   injective, so stored tiles stay distinct) */
static void vmap_remap(lp_ctx *c, const uint8_t lut[3][256], int chg) {
    /* only what can still be read: ref once a frame exists, panel slots below pan_n (a slot at or past pan_n is
       overwritten by the panel shift before it becomes referable) */
    if (c->have_ref) vmap_apply(lut, chg, c->ref, c->stride / 3 * (size_t)c->ph);
    for (int k = 0; k < c->pan_n; k++) if (c->pan[k]) vmap_apply(lut, chg, c->pan[k], c->stride / 3 * (size_t)c->ph);
    if (c->hlog) {
        memset(c->hhead, 0xFF, (size_t)c->hcap * sizeof *c->hhead);
        for (uint32_t s = 0; s < c->hcap; s++) {
            if (!c->hkeys[s]) continue;
            uint8_t *d = c->hpix + (size_t)s * T * TROW;
            vmap_apply(lut, chg, d, (size_t)T * T);
            const uint64_t k = tile_hash(d, TROW);
            const uint32_t b = hbucket(c, k);
            c->hkeys[s] = k; c->hnext[s] = c->hhead[b]; c->hhead[b] = s;
        }
    }
    if (chg & 2) c->gpr_ok = c->pc_ok = 0; /* G projections / spectrum of ref changed */
    c->cur_holds = -1;                     /* decoder damage: cur's old content is in the old domain */
}
/* mid-stream map change: channels `drop` go back to values, channels `ext` take the superset bitmaps nb[ch]
   (values that appeared since the keyframe; ranks stay in value order) */
static void vmap_change(lp_ctx *c, int drop, int ext, const uint8_t nb[3][32]) {
    uint8_t lut[3][256];
    memcpy(lut, c->vinv, sizeof lut);
    for (int ch = 0; ch < 3; ch++) if (ext >> ch & 1) {
        const uint8_t *inv = c->vinv[ch];
        uint8_t oinv[256]; memcpy(oinv, inv, 256);
        memcpy(c->vbits[ch], nb[ch], 32); vmap_build(c, ch);
        for (int r = 0; r < 256; r++) lut[ch][r] = c->vfwd[ch][oinv[r]];
    }
    vmap_remap(c, (const uint8_t (*)[256])lut, drop | ext);
    c->vmask &= (uint8_t)~drop;
}
/* encoder, before a frame: keep, rebuild (keyframe) or drop maps (vdrop); returns 1 for a keyframe */
static int vmap_frame(lp_ctx *c, const uint8_t *rgb, int key) {
    if (c->cfg.vmap < 0 || (!key && !c->vmask)) return 0;
    const int want = key ? 7 & ~c->vdead : c->vmask;
    if (!want) { c->vmask = 0; return 0; }
    uint8_t seen[3][32] = {{0}};
    const size_t np = (size_t)c->w * c->h;
    for (size_t i = 0; i < np; i++, rgb += 3)
        for (int ch = 0; ch < 3; ch++) seen[ch][rgb[ch] >> 3] |= (uint8_t)(1u << (rgb[ch] & 7));
    if (!key) {
        int brk = 0;
        for (int ch = 0; ch < 3; ch++) if (c->vmask >> ch & 1)
            for (int b = 0; b < 32; b++) if (seen[ch][b] & ~c->vbits[ch][b]) { brk |= 1 << ch; break; }
        if (!brk) return 0;
        /* a channel whose new values still fit extends its map (1 + 32 B); only one that overflows drops it */
        uint8_t nb[3][32];
        int ext = 0, drop = 0;
        for (int ch = 0; ch < 3; ch++) if (brk >> ch & 1) {
            int k = 0;
            for (int b = 0; b < 32; b++) { nb[ch][b] = c->vbits[ch][b] | seen[ch][b]; k += __builtin_popcount(nb[ch][b]); }
            if (k <= VMAP_MAX) ext |= 1 << ch; else drop |= 1 << ch;
        }
        c->vdead |= (uint8_t)drop; c->vdrop = (uint8_t)drop; c->vext = (uint8_t)ext;
        vmap_change(c, drop, ext, (const uint8_t (*)[32])nb);
        return 0;
    }
    c->vmask = 0;
    for (int ch = 0; ch < 3; ch++) {
        if (c->vdead >> ch & 1) continue;
        int k = 0;
        for (int b = 0; b < 32; b++) k += __builtin_popcount(seen[ch][b]);
        if (k > VMAP_MAX) continue;
        memcpy(c->vbits[ch], seen[ch], 32); vmap_build(c, ch); c->vmask |= (uint8_t)(1 << ch);
    }
    if (c->vmask && !c->vtrial && !c->cfg.vmap) {
        /* keep the map only if it makes the keyframe smaller: the keyframe's sign predicted the whole clip's on
           every test clip (map hurts gray screen text, where per-channel ranks break R = G = B: text_scroll key
           +28% / clip +20%; helps sparse texture: checker_dither -21% / -19%). Trial = 2 intra encodes */
        lp_config tc = c->cfg; tc.threads = 1; tc.hist = 0;
        lp_ctx *x = lp_create_cfg(c->w, c->h, &tc);
        uint8_t *o = x ? (uint8_t *)malloc(lp_max_frame_bytes(c->w, c->h)) : NULL;
        if (o) {
            x->vtrial = 1; x->enc_P = 0; /* keyframe trials: no panel buffers */
            const size_t lm = lp_encode(x, rgb - 3 * np, o, NULL);
            lp_reset(x); x->cfg.vmap = -1;
            const size_t ln = lp_encode(x, rgb - 3 * np, o, NULL);
            if (lm >= ln) c->vmask = 0;
        }
        free(o); lp_destroy(x);
    }
    return key;
}

/* multi-reference: while set, this thread's fetch / fetch_sub / sad_at read that panel frame instead of ref */
static _Thread_local const uint8_t *tl_mref;
#define MREF(c) (tl_mref ? tl_mref : (c)->ref)
/* motion-compensated fetch of a 16x16 tile from ref at pixel (X,Y) (may be out of frame -> clamp) */
static void fetch(const lp_ctx *c, int X, int Y, uint8_t blk[T * TROW]) {
    if (X >= 0 && Y >= 0 && X + T <= c->pw && Y + T <= c->ph) {
        for (int y = 0; y < T; y++) memcpy(blk + y * TROW, MREF(c) + (size_t)(Y + y) * c->stride + (size_t)X * 3, TROW);
        return;
    }
    for (int y = 0; y < T; y++) {
        const uint8_t *row = MREF(c) + (size_t)clampi(Y + y, 0, c->ph - 1) * c->stride;
        for (int x = 0; x < T; x++) memcpy(blk + y * TROW + x * 3, row + (size_t)clampi(X + x, 0, c->pw - 1) * 3, 3);
    }
}

#ifndef LP_SUBPEL
#define LP_SUBPEL 1 /* encoder: quarter-pel refinement of explicit vectors (decoder always supports it) */
#endif
/* quarter-pel fetch: bilinear between the 4 integer neighbours, exact integer arithmetic (same on both sides).
   fr = fx | fy << 2, fx, fy in 0..3 quarter pixels to the right / down of (X,Y) */
#ifndef LP_QFILT
#define LP_QFILT 2 /* encoder quarter-pel filter policy: 0 = bilinear, 1 = bicubic, 2 = per tile, the cheaper (decoder: both) */
#endif
/* fr = fx | fy << 2 | filter << 4: filter 0 = bilinear (2 taps), 1 = bicubic (Keys a = -0.5, 4 taps / 64 per direction).
   Bilinear smooths (noisy / natural content), bicubic keeps edges (sharp game / screen content) */
static const int qf_tab[4][4] = {{0, 64, 0, 0}, {-4, 55, 15, -2}, {-4, 36, 36, -4}, {-2, 15, 55, -4}};
#define QF_DN 2 /* reference rows a fractional vertical vector reads below the block (both filters) */
static void fetch_sub(const lp_ctx *c, int X, int Y, int fr, uint8_t blk[T * TROW]) {
    const int fx = fr & 3, fy = (fr >> 2) & 3;
    if (fr & 16) {
        /* separable: horizontal pass kept exact (x64), vertical pass, one rounding at the end (/4096), clamp */
        uint8_t p[T + 3][(T + 3) * 3];
        for (int y = 0; y < T + 3; y++) {
            const uint8_t *row = MREF(c) + (size_t)clampi(Y + y - 1, 0, c->ph - 1) * c->stride;
            if (X >= 1 && X + T + 2 <= c->pw) memcpy(p[y], row + (size_t)(X - 1) * 3, (T + 3) * 3);
            else for (int x = 0; x < T + 3; x++) memcpy(p[y] + x * 3, row + (size_t)clampi(X + x - 1, 0, c->pw - 1) * 3, 3);
        }
        const int *hx = qf_tab[fx], *vy = qf_tab[fy];
        int hrow[T + 3][TROW];
        for (int y = 0; y < T + 3; y++)
            for (int i = 0; i < TROW; i++)
                hrow[y][i] = hx[0] * p[y][i] + hx[1] * p[y][i + 3] + hx[2] * p[y][i + 6] + hx[3] * p[y][i + 9];
        for (int y = 0; y < T; y++)
            for (int i = 0; i < TROW; i++) {
                const int v = (vy[0] * hrow[y][i] + vy[1] * hrow[y + 1][i] + vy[2] * hrow[y + 2][i] + vy[3] * hrow[y + 3][i] + 2048) >> 12;
                blk[y * TROW + i] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
            }
        return;
    }
    const int w00 = (4 - fx) * (4 - fy), w01 = fx * (4 - fy), w10 = (4 - fx) * fy, w11 = fx * fy;
    uint8_t p[T + 1][(T + 1) * 3];
    for (int y = 0; y <= T; y++) {
        const uint8_t *row = MREF(c) + (size_t)clampi(Y + y, 0, c->ph - 1) * c->stride;
        if (X >= 0 && X + T + 1 <= c->pw) memcpy(p[y], row + (size_t)X * 3, (T + 1) * 3);
        else for (int x = 0; x <= T; x++) memcpy(p[y] + x * 3, row + (size_t)clampi(X + x, 0, c->pw - 1) * 3, 3);
    }
    for (int y = 0; y < T; y++)
        for (int i = 0; i < TROW; i++)
            blk[y * TROW + i] = (uint8_t)((w00 * p[y][i] + w01 * p[y][i + 3] + w10 * p[y + 1][i] + w11 * p[y + 1][i + 3] + 8) >> 4);
}
static unsigned sad_blk(const lp_ctx *c, int x0, int y0, const uint8_t *blk) {
    unsigned s = 0;
    for (int y = 0; y < T; y++) {
        const uint8_t *a = c->cur + (size_t)(y0 + y) * c->stride + (size_t)x0 * 3, *b = blk + y * TROW;
        for (int i = 0; i < TROW; i++) s += (unsigned)abs(a[i] - b[i]);
    }
    return s;
}
/* quarter-pel refinement around integer vector (bx,by) whose SAD is bsad: half-pel ring, then quarter-pel ring
   around the best half-pel point. Returns 1 and the quarter-unit position if one beats bsad */
static int subpel_search(const lp_ctx *c, int x0, int y0, int bx, int by, unsigned bsad, int *qx, int *qy, uint8_t *blk) {
    if (bx <= -128 || bx >= 127 || by <= -128 || by >= 127) return 0;
    static const int dd[8][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}, {1, 1}, {-1, -1}, {1, -1}, {-1, 1}};
    unsigned rs = bsad; int rx = 4 * bx, ry = 4 * by;
    for (int step = 2; step >= 1; step--) {
        const int ox = rx, oy = ry;
        for (int k = 0; k < 8; k++) {
            const int px = ox + dd[k][0] * step, py = oy + dd[k][1] * step;
            for (int fl = LP_QFILT == 1; fl <= (LP_QFILT != 0); fl++) { /* policy 2: rank positions by either filter */
                fetch_sub(c, x0 + (px >> 2), y0 + (py >> 2), (px & 3) | (py & 3) << 2 | fl << 4, blk);
                const unsigned s1 = sad_blk(c, x0, y0, blk);
                if (s1 < rs) { rs = s1; rx = px; ry = py; }
            }
        }
    }
    if (rx == 4 * bx && ry == 4 * by) return 0;
    *qx = rx; *qy = ry;
    return 1;
}
static int tile_eq_blk(const lp_ctx *c, int x0, int y0, const uint8_t *blk) {
    for (int y = 0; y < T; y++)
        if (memcmp(c->cur + (size_t)(y0 + y) * c->stride + (size_t)x0 * 3, blk + y * TROW, TROW)) return 0;
    return 1;
}

/* deinterleave the tile (with a zero/neighbour border for MED/LEFT) and its co-located reference */
static void tile_planes(const lp_ctx *c, int x0, int y0, int ys, uint8_t P[3][17][17], uint8_t Rf[3][TP]) {
    for (int y = -1; y < T; y++) {
        int Y = y0 + y;
        for (int x = -1; x < T; x++) {
            int X = x0 + x;
            int in = X >= 0 && Y >= ys; /* rows above the slice are not available */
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
#define PSCALE 12
#define PTOT (1u << PSCALE)
#define RANS_L (1u << 16) /* state in [2^16, 2^32): one 16-bit word restores it (PSCALE <= 16) */
#define RB 16
#define NST 8                /* interleaved rANS states */
#define KT 4                 /* payload tiles of a tile row coded in lockstep */

static uint8_t hq_tab[512], bq_tab[256], sym_tab[256], nraw_tab[256], snr_tab[NS], sbase_tab[NS], msym_tab[NS], mv_tab[256];
static void crc32c_init(void);
static void init_tabs_once(void) {
    crc32c_init();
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
}
#ifdef LP_THREADS
static pthread_once_t tabs_once = PTHREAD_ONCE_INIT;
static void init_tabs(void) { pthread_once(&tabs_once, init_tabs_once); }
#else
static int tabs_ready; /* without LP_THREADS, create contexts from one thread at a time */
static void init_tabs(void) { if (!tabs_ready) { init_tabs_once(); tabs_ready = 1; } }
#endif
static inline int sym_bits(int s) { return s < 2 ? s : s / 2 + 1; } /* bit length of the symbol's values */

static void prior_counts(uint32_t (*cnt)[NS]) {
    for (int ctx = HB; ctx < NCTX; ctx++) for (int s = 0; s < NS; s++) cnt[ctx][s] = 2;
    for (int ctx = NCTXV; ctx < HB; ctx++) {
        for (int s = 0; s < NS; s++) cnt[ctx][s] = s < 2 ? 16 : 1;
    }
    for (int ctx = 0; ctx < NCTXV; ctx++) {
        int bh = (ctx % NQ + 1) / 2; /* heat q ~ 2*bitlen - 1 */
        for (int s = 0; s < NS; s++) {
            int d = sym_bits(s) - bh; d = d < 0 ? -d : d;
            int w = 64 >> (2 * d > 6 ? 6 : 2 * d);
            if (s >= 2) w >>= 1;
            cnt[ctx][s] = (uint32_t)(w ? w : 1);
        }
    }
}
static void model_prior(lp_ctx *c) { prior_counts(c->cnt); }
/* table of one context from weights w (any scale, w[s] = 0 allowed): freq >= 1, sum PTOT */
static void norm_ctx(lp_ctx *c, int ctx, const uint64_t *w, int enc) {
    uint64_t tot = 0;
    for (int s = 0; s < NS; s++) tot += w[s];
    if (!tot) tot = 1;
    uint32_t f[NS], sum = 0; int mx = 0;
    for (int s = 0; s < NS; s++) {
        f[s] = (uint32_t)(w[s] * PTOT / tot);
        if (!f[s]) f[s] = 1;
        sum += f[s];
        if (f[s] > f[mx]) mx = s;
    }
    f[mx] = f[mx] + PTOT - sum; /* f[mx] >= PTOT/NS > NS, stays >= 1 */
    uint16_t *cu = c->cum[ctx];
    cu[0] = 0;
    for (int s = 0; s < NS; s++) { c->freq[ctx][s] = (uint16_t)f[s]; cu[s + 1] = (uint16_t)(cu[s] + f[s]); }
    for (int b = 0, s = 0; b < 64; b++) { while (cu[s + 1] <= (unsigned)b << 6) s++; c->slot0[ctx][b] = (uint8_t)s; }
    if (!enc) { /* only the slots whose symbol changes are written: between each old and new boundary. The table is
                   read by every slice thread; an unchanged line is not stored to, so it stays in their caches */
        uint8_t *sl = c->slut[ctx];
        uint16_t *oc = c->scum[ctx];
        for (int s = 0; s < NS; s++) {
            const unsigned a = cu[s], b = cu[s + 1], oa = oc[s], ob = oc[s + 1];
            if (oa >= ob) { memset(sl + a, s, b - a); continue; } /* s held no slots */
            if (a < oa) memset(sl + a, s, (b < oa ? b : oa) - a);
            if (b > ob) { const unsigned l = a > ob ? a : ob; memset(sl + l, s, b - l); }
        }
        memcpy(oc, cu, sizeof c->scum[ctx]);
    }
    if (enc)
        for (int s = 0; s < NS; s++) /* encoder cost in 1/16 bit: -log2(p) + raw bits */
            c->cost[ctx][s] = (uint16_t)(16.0 * (PSCALE - log2((double)f[s])) + 0.5) + (uint16_t)(16 * (s < 2 ? 0 : s / 2 - 1));
}
/* carried tables: from the persistent counts (halved when a context's total exceeds 2^16) */
static void renorm_counts(uint32_t (*cnt)[NS]) {
    for (int ctx = 0; ctx < NCTX; ctx++) {
        uint32_t *n = cnt[ctx], tot = 0;
        for (int s = 0; s < NS; s++) tot += n[s];
        if (tot > (1u << 16)) for (int s = 0; s < NS; s++) n[s] = (n[s] + 1) >> 1;
    }
}
static void model_tables(lp_ctx *c, int enc) { /* tables from c->cnt as it is */
    for (int ctx = 0; ctx < NCTX; ctx++) {
        uint64_t w[NS];
        for (int s = 0; s < NS; s++) w[s] = c->cnt[ctx][s];
        norm_ctx(c, ctx, w, enc);
    }
    if (enc) { static unsigned gen; c->tgen = __atomic_add_fetch(&gen, 1, __ATOMIC_RELAXED); }
}
static void model_renorm(lp_ctx *c, int enc) { renorm_counts(c->cnt); model_tables(c, enc); }
static void model_frame_start(lp_ctx *c, int key, int enc) {
    if (key) { model_prior(c); memset(c->pend, 0, sizeof c->pend); }
    else
        for (int ctx = 0; ctx < NCTX; ctx++)
            for (int s = 0; s < NS; s++) c->cnt[ctx][s] = (c->cnt[ctx][s] + 1) >> 1;
    model_renorm(c, enc);
}
/* frame end: the counts of the frame LP_DELAY back join cnt, this frame's wait. The delay lets LP_DELAY + 1
   consecutive frames be entropy-coded at the same time (lp_*_frames); measured cost <= 0.3% */
static void model_frame_end(lp_ctx *c, const uint32_t (*fc)[NS]) {
    uint32_t (*q)[NS] = c->pend[c->fpos % LP_DELAY];
    for (int ctx = 0; ctx < NCTX; ctx++) for (int s = 0; s < NS; s++) { c->cnt[ctx][s] += q[ctx][s]; q[ctx][s] = fc[ctx][s]; }
    c->fpos++;
}
/* Explicit tables: q in 0..63 per symbol, weight 0 (q = 0) or base[(q-1)&3] << ((q-1)>>2): 4 steps per octave */
static inline uint64_t q_weight(unsigned q) { static const uint8_t base[4] = {16, 19, 23, 27}; return q ? (uint64_t)base[(q - 1) & 3] << ((q - 1) >> 2) : 0; }
static void quant_ctx(const uint32_t *n, uint8_t *q) {
    uint32_t mx = 1;
    for (int s = 0; s < NS; s++) if (n[s] > mx) mx = n[s];
    for (int s = 0; s < NS; s++) {
        if (!n[s]) { q[s] = 0; continue; }
        const double l = 1.0 + 4.0 * log2((double)n[s] * 16384.0 / mx);
        q[s] = (uint8_t)(l < 1 ? 1 : (l > 63 ? 63 : (int)(l + 0.5)));
    }
}
static double ctx_bits(const lp_ctx *c, int ctx, const uint32_t *n) {
    double b = 0;
    for (int s = 0; s < NS; s++) if (n[s]) b += n[s] * (PSCALE - log2((double)c->freq[ctx][s]));
    return b;
}
/* encoder, frame end: per context keep the carried table or send this frame's quantised table, whichever is
   smaller (flag bit + 16 x 6 bits). Table section: NCTX flag bits, then the q vectors of flagged contexts. */
static void choose_tables(lp_ctx *c, bw_t *tb) {
    for (int ctx = 0; ctx < NCTX; ctx++) {
        const uint32_t *n = c->fc[ctx];
        uint32_t tot = 0;
        for (int s = 0; s < NS; s++) tot += n[s];
        int use = 0;
        uint8_t q[NS];
        if (tot) {
            const double carried = ctx_bits(c, ctx, n);
            uint16_t keepf[NS], keepc[NS + 1]; uint8_t keeps[64]; uint16_t keepk[NS];
            memcpy(keepf, c->freq[ctx], sizeof keepf); memcpy(keepc, c->cum[ctx], sizeof keepc);
            memcpy(keeps, c->slot0[ctx], sizeof keeps); memcpy(keepk, c->cost[ctx], sizeof keepk);
            quant_ctx(n, q);
            uint64_t w[NS];
            for (int s = 0; s < NS; s++) w[s] = q_weight(q[s]);
            norm_ctx(c, ctx, w, 0);
            use = ctx_bits(c, ctx, n) + 6 * NS < carried;
            if (!use) {
                memcpy(c->freq[ctx], keepf, sizeof keepf); memcpy(c->cum[ctx], keepc, sizeof keepc);
                memcpy(c->slot0[ctx], keeps, sizeof keeps); memcpy(c->cost[ctx], keepk, sizeof keepk);
            }
        }
        bw_put(tb, (unsigned)use, 1);
        if (use) for (int s = 0; s < NS; s++) bw_put(tb, q[s], 6);
    }
    bw_flush(tb);
}
static int read_tables(lp_ctx *c, br_t *tb) {
    for (int ctx = 0; ctx < NCTX; ctx++) {
        if (!br_get(tb, 1)) continue;
        uint64_t w[NS];
        for (int s = 0; s < NS; s++) w[s] = q_weight(br_get(tb, 6));
        norm_ctx(c, ctx, w, 0);
    }
    return !tb->bad;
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
#ifndef LP_GCACHE
#define LP_GCACHE 1 /* G-channel cost cache: each candidate is evaluated without and with cross-channel prediction, and G
                       is identical in both (cc changes R and B only); the second evaluation reuses G's exact cost */
#endif
/* exact G cost, remembered per thread for the last G residual seen (keyed by content and cost-table generation) */
static int g_cost(const lp_ctx *c, const uint8_t *g, uint8_t *m, uint8_t *z) {
#if LP_GCACHE
    static _Thread_local struct { unsigned gen; int cost; uint8_t g[TP]; mag_t m; uint8_t z[16]; } k;
    if (k.gen == c->tgen && c->tgen && !memcmp(k.g, g, TP)) { memcpy(m, k.m, sizeof k.m); memcpy(z, k.z, 16); return k.cost; }
    k.cost = chan_cost(c, g, NULL, NULL, m, z); k.gen = c->tgen;
    memcpy(k.g, g, TP); memcpy(k.m, m, sizeof k.m); memcpy(k.z, z, 16);
    return k.cost;
#else
    return chan_cost(c, g, NULL, NULL, m, z);
#endif
}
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
        if (ch == 1) tot += g_cost(c, out[1], m[1], z[1]);
        else tot += chan_cost(c, out[ch], m[1], z[1], m[ch], z[ch]);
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
typedef struct enc_slice_s {
    uint32_t *sym; size_t nsym;      /* queued MSB symbols of the slice */
    uint32_t fc[NCTX][NS];           /* symbol counts of the slice */
    uint8_t (*rowres)[3][TP]; int nrow; /* residuals of the payload tiles of the current tile row */
    uint16_t *hist;                  /* 256x256 vector histogram */
} enc_slice;
#define QSYM(CTX, S, ST) do { const int q_ = (CTX), s_ = (S); \
        es->sym[es->nsym++] = (uint32_t)q_ | (uint32_t)s_ << 8 | (uint32_t)(ST) << 12; es->fc[q_][s_]++; } while (0)
static inline void put_lsb(bw_t *lb, unsigned v) { const int nr = nraw_tab[v]; bw_put(lb, v & ((1u << nr) - 1), nr); }
#ifdef LP_DUMP
#include <stdio.h>
#endif
#ifdef LP_DUMP /* analysis only (1 thread, 1 slice): per payload tile, tile id + per pixel/channel sym, ctx (255 = zero block), nraw, low bits */
static FILE *g_dump; static int g_tid[1 << 14], g_tbase, g_frame;
#endif
static void code_group(enc_slice *es, uint8_t (*r)[3][TP], int k, bw_t *lb) {
    mag_t m[KT][3];
    uint8_t z[KT][3][16];
    for (int t = 0; t < k; t++)
        for (int ch = 0; ch < 3; ch++) { mag_fill(m[t][ch], r[t][ch]); zero_flags(r[t][ch], z[t][ch]); }
#ifdef LP_DUMP
    if (!g_dump) g_dump = fopen(getenv("LP_DUMP_FILE") ? getenv("LP_DUMP_FILE") : "lp_dump.bin", "wb");
    for (int t = 0; t < k; t++) {
        const uint16_t hd[2] = {(uint16_t)g_frame, (uint16_t)g_tid[g_tbase + t]};
        uint8_t rec[3][TP][4];
        for (int ch = 0; ch < 3; ch++) for (int i = 0; i < TP; i++) {
            const int b = ((i >> 6) << 2) | ((i & 15) >> 2), p = MP(i), v = r[t][ch][i];
            const int bq = ch == 1 ? 0 : bq_tab[m[t][1][p]];
            rec[ch][i][0] = (uint8_t)sym_tab[v]; rec[ch][i][1] = z[t][ch][b] ? 255 : (uint8_t)ctx_p(m[t][ch], bq, p);
            rec[ch][i][2] = (uint8_t)nraw_tab[v]; rec[ch][i][3] = (uint8_t)(v & ((1u << nraw_tab[v]) - 1));
        }
        fwrite(hd, sizeof hd, 1, g_dump); fwrite(rec, sizeof rec, 1, g_dump);
    }
    g_tbase += k;
#endif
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
static void code_row(lp_ctx *c, enc_slice *es, bw_t *lb) {
    (void)c;
#ifdef LP_DUMP
    g_tbase = 0;
#endif
    for (int g = 0; g < es->nrow; g += KT) code_group(es, es->rowres + g, es->nrow - g < KT ? es->nrow - g : KT, lb);
    es->nrow = 0;
}

/* encoder: rANS-encode the queued symbols backwards into buf[0..cap), return start pointer */
static uint8_t *rans_encode(const lp_ctx *c, const uint32_t *sym, size_t n, uint8_t *buf, size_t cap) {
    uint8_t *ptr = buf + cap;
    uint32_t x[NST];
    for (int k = 0; k < NST; k++) x[k] = RANS_L;
    for (size_t j = n; j-- > 0;) {
        const uint32_t e = sym[j], ctx = e & 0xFF, sy = (e >> 8) & 15, st = c->cum[ctx][sy], fr = c->freq[ctx][sy];
        uint32_t *xs = &x[e >> 12];
        const uint32_t xmax = ((RANS_L >> PSCALE) << RB) * fr;
        if (*xs >= xmax) { ptr -= 2; ptr[0] = (uint8_t)*xs; ptr[1] = (uint8_t)(*xs >> 8); *xs >>= 16; }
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
/* one MSB symbol; 'checked' = 0 only when the caller guaranteed >= 2 readable bytes per symbol */
#if defined(__GNUC__) || defined(__clang__)
#define LP_INLINE static inline __attribute__((always_inline))
#else
#define LP_INLINE static inline
#endif
LP_INLINE int dsym(const lp_ctx *c, uint32_t (*cnt)[NS], uint32_t *x, const uint8_t **mpp, const uint8_t *end, int *bad, int ctx, const int checked) {
    const uint16_t *cu = c->cum[ctx];
    uint32_t X = *x;
    const uint32_t sl = X & (PTOT - 1);
    const int s = c->slut[ctx][sl];
    const uint8_t *mp = *mpp;
    X = (uint32_t)(cu[s + 1] - cu[s]) * (X >> PSCALE) + sl - cu[s];
    if (!checked) {
        const uint32_t n1 = X < RANS_L; X = (X << (16 * n1)) | ((uint32_t)(mp[0] | mp[1] << 8) & (0u - n1)); mp += 2 * n1;
    } else if (X < RANS_L) {
        if (end - mp < 2) *bad = 1;
        else { X = X << 16 | mp[0] | (uint32_t)mp[1] << 8; mp += 2; }
    }
    *mpp = mp; *x = X;
    cnt[ctx][s]++;
    return s;
}
/* decoder: MSB symbols of a group (order as code_group); r receives symbols (0 in zero blocks) */
LP_INLINE int decode_group_impl(const lp_ctx *c, uint32_t (*cnt)[NS], rd_t *d, uint8_t (*r)[3][TP], int k, const int checked) {
    mag_t m[KT][3];
    uint8_t z[KT][3][16];
    uint32_t x[NST];
    memcpy(x, d->x, sizeof x);
    const uint8_t *mp = d->p, *end = d->end;
    int bad = 0;
    memset(m, 0, sizeof m);
    memset(r, 0, (size_t)k * sizeof *r);
    for (int b = 0; b < 16; b++)
        for (int t = 0; t < k; t++) { const int s = dsym(c, cnt, &x[t], &mp, end, &bad, fctx(z[t][1], NULL, b), checked); z[t][1][b] = (uint8_t)(s != 0); bad |= s > 1; }
    for (int b = 0; b < 16; b++)
        for (int j = 0; j < 16; j++) {
            const int i = BI(b, j), p = MP(i);
            for (int t = 0; t < k; t++)
                if (!z[t][1][b]) { const int s = dsym(c, cnt, &x[t], &mp, end, &bad, ctx_p(m[t][1], 0, p), checked); r[t][1][i] = (uint8_t)s; m[t][1][p] = msym_tab[s]; }
        }
    for (int b = 0; b < 16; b++)
        for (int t = 0; t < k; t++) {
            const int s0 = dsym(c, cnt, &x[t], &mp, end, &bad, fctx(z[t][0], z[t][1], b), checked);
            z[t][0][b] = (uint8_t)(s0 != 0);
            const int s2 = dsym(c, cnt, &x[4 + t], &mp, end, &bad, fctx(z[t][2], z[t][1], b), checked);
            z[t][2][b] = (uint8_t)(s2 != 0);
            bad |= (s0 | s2) > 1;
        }
    for (int b = 0; b < 16; b++)
        for (int j = 0; j < 16; j++) {
            const int i = BI(b, j), p = MP(i);
            for (int t = 0; t < k; t++) {
                const int bq = bq_tab[m[t][1][p]];
                if (!z[t][0][b]) { const int s = dsym(c, cnt, &x[t], &mp, end, &bad, ctx_p(m[t][0], bq, p), checked); r[t][0][i] = (uint8_t)s; m[t][0][p] = msym_tab[s]; }
                if (!z[t][2][b]) { const int s = dsym(c, cnt, &x[4 + t], &mp, end, &bad, ctx_p(m[t][2], bq, p), checked); r[t][2][i] = (uint8_t)s; m[t][2][p] = msym_tab[s]; }
            }
        }
    memcpy(d->x, x, sizeof x);
    d->p = mp;
    d->bad |= bad;
    return !d->bad;
}
static int decode_group(const lp_ctx *c, uint32_t (*cnt)[NS], rd_t *d, uint8_t (*r)[3][TP], int k) {
    if (d->end - d->p >= 2 * k * (3 * TP + 48) + 8) return decode_group_impl(c, cnt, d, r, k, 0);
    return decode_group_impl(c, cnt, d, r, k, 1);
}
/* LSB pass, fast path: the group's raw bits (at most k * 3 * TP * 7) are known to lie inside the buffer, so each
   read is one unaligned 8-byte load at the bit position, no refill branches. Reads the same bits in the same order
   as the br_t path; the reader state is handed back to br_t form at the end. */
static void lsb_pass_fast(br_t *lb, uint8_t (*r)[3][TP], int k) {
    const int nb = (lb->n + 7) >> 3;
    const uint8_t *base = lb->p - nb; /* the bits still in acc start in these bytes */
    size_t pos = (size_t)(nb * 8 - lb->n);
#define LSB_RD(dst, s) do { const int nr_ = snr_tab[s]; uint64_t w_; memcpy(&w_, base + (pos >> 3), 8); \
        dst = (uint8_t)(sbase_tab[s] | (unsigned)((w_ >> (pos & 7)) & ((1u << nr_) - 1))); pos += (size_t)nr_; } while (0)
    for (int b = 0; b < 16; b++)
        for (int j = 0; j < 16; j++) {
            const int i = BI(b, j);
            for (int t = 0; t < k; t++) { const int s = r[t][1][i]; LSB_RD(r[t][1][i], s); }
        }
    for (int b = 0; b < 16; b++)
        for (int j = 0; j < 16; j++) {
            const int i = BI(b, j);
            for (int t = 0; t < k; t++) {
                const int s0 = r[t][0][i], s2 = r[t][2][i];
                LSB_RD(r[t][0][i], s0);
                LSB_RD(r[t][2][i], s2);
            }
        }
#undef LSB_RD
    lb->p = base + (pos >> 3);
    const int rb = (int)(pos & 7);
    if (rb) { lb->acc = (uint64_t)(*lb->p++ >> rb); lb->n = 8 - rb; }
    else { lb->acc = 0; lb->n = 0; }
}
/* LSB pass over a decoded group (order as code_group): symbols -> values */
static int lsb_pass(br_t *lb, uint8_t (*r)[3][TP], int k) {
    if (lb->end - lb->p >= (ptrdiff_t)k * 3 * TP * 7 / 8 + 16) { lsb_pass_fast(lb, r, k); return !lb->bad; }
    { /* near the stream end: count the group's exact raw bits (snr_tab[s] = max(s / 2 - 1, 0)) */
        uint32_t need = 0;
        for (int t = 0; t < k; t++) {
            const uint8_t *q = r[t][0];
            for (int i = 0; i < 3 * TP; i++) { const unsigned h = q[i] >> 1; need += h ? h - 1 : 0; }
        }
        if ((ptrdiff_t)(need >> 3) + 16 <= (lb->end - lb->p) + (lb->n >> 3)) { lsb_pass_fast(lb, r, k); return !lb->bad; }
    }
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
typedef struct { uint8_t *p; uint8_t last[HMAX]; int last_len, run; } hw_t;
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
/* vector list (header streams with the indexed flag): the 16 vectors coded last in the slice, most recent first,
   seeded from the stream start. Key: IBC = 1 << 32 | 28-bit field; motion = ref << 24 | fraction << 16 | dx, dy bytes
   (whole-tile vectors: ref 0, their reference is the row's prefix) */
#define VL_N 16
#define VL_TILE 13 /* whole-tile entries: low nibble 1..13 = index 0..12, 14 = near, 15 = escape (0 never: 0x50 / 0xD0 are prefixes) */
#define VL_Q 14    /* split quarters: nibble 0..13 = index, 14 = near, 15 = escape */
static inline uint32_t get32be(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
typedef struct { uint64_t v[VL_N]; int n; } vlist;
static inline int vl_find(const vlist *l, uint64_t k) { for (int i = 0; i < l->n; i++) if (l->v[i] == k) return i; return -1; }
static inline void vl_use(vlist *l, uint64_t k) {
    int i = vl_find(l, k);
    if (i < 0) i = l->n < VL_N ? l->n++ : VL_N - 1;
    memmove(l->v + 1, l->v, (size_t)i * sizeof *l->v); l->v[0] = k;
}
#define VK_IBC (1ull << 32)
static inline uint64_t vk_mv(int ref, int fr, int dx, int dy) { return (uint64_t)ref << 24 | (uint64_t)fr << 16 | (uint64_t)(uint8_t)dx << 8 | (uint8_t)dy; }
typedef struct { const uint8_t *p, *end; uint8_t last[HMAX]; int last_len, rep, pfx, vm; vlist vl; } hr_t;
/* multi-reference prefix bytes (codes no entry uses): 0x50 = back to t-1, 0xE0 | v = frame t-(v+2),
   0xD0 d = frame t-d (d >= 18). The reference is sticky along a tile row's explicit-vector tiles (row start: t-1);
   a prefix stands before the explicit-vector entry that changes it. pfx: 0 none pending, 1 = t-1, d = t-d */
static inline int is_rpfx(uint8_t b) { return b == 0x50 || b == 0xD0 || (b & 0xF0) == 0xE0; }
/* 0xB_ (COPYMV kind with the cross-channel bit, which COPYMV never carries) = intra block copy: 4 B, the low nibble and
   3 bytes hold dx, dy as two signed 14-bit fields; the source is in the already reconstructed part of the frame */
#define IBC_HDR 0xB
static int entry_len(uint8_t b) { if (b >> 4 == IBC_HDR) return 4; int k = (b >> 4) & 7; return (k == LP_K_COPYMV || k == LP_K_MCRESMV || k == LP_K_MCRESMV2 || k == LP_K_HIST) ? 3 : 1; }
static const uint8_t *hr_vread(hr_t *h);
/* indexed form: split quarter-type bytes carried in e0 bits 2-3 (1..3): all t-1 vectors, quarter 1 same, quarter 3 same */
static const uint8_t split_pat[4] = {0, 0x00, 0x08, 0x80};
static const uint8_t *hr_next(hr_t *h) {
    if (h->rep > 0) { h->rep--; return h->last; }
    while (h->p < h->end && is_rpfx(*h->p)) {
        const uint8_t b = *h->p++;
        if (h->pfx) return NULL; /* two prefixes in a row */
        if (b == 0x50) h->pfx = 1;
        else if (b == 0xD0) { if (h->p >= h->end || *h->p < 18) return NULL; h->pfx = *h->p++; }
        else h->pfx = (b & 15) + 2;
    }
    if (h->p >= h->end) return NULL;
    if (*h->p >> 4 == LP_K_REPEAT) {
        int n = (*h->p & 15) + 1;
        h->p++;
        if (n == 16) { if (h->p >= h->end) return NULL; n = 16 + *h->p++; }
        if (!h->last_len) return NULL;
        h->rep = n - 1;
        return h->last;
    }
    if (h->vm) return hr_vread(h);
    int len = entry_len(*h->p);
    if (*h->p >> 4 == SPLIT_HDR) { if (h->end - h->p < 2) return NULL; len = split_len(h->p[1]); }
    if (h->end - h->p < len) return NULL;
    memcpy(h->last, h->p, (size_t)len); h->last_len = len; h->p += len;
    return h->last;
}
/* near: a motion vector within 7 quarter pixels of list entry base on each axis, same reference;
   ex, ey = quarter-pel offset + 7 (0..14) */
static inline int vk_near(uint64_t base, int ex, int ey, uint64_t *k) {
    if ((base & VK_IBC) || ex > 14 || ey > 14) return 0;
    const int bf = (int)(base >> 16 & 15);
    const int px = 4 * (int8_t)(base >> 8) + (bf & 3) + ex - 7 + 1024, py = 4 * (int8_t)base + (bf >> 2) + ey - 7 + 1024;
    const int dx = px / 4 - 256, dy = py / 4 - 256;
    if (dx < -128 || dx > 127 || dy < -128 || dy > 127) return 0;
    *k = vk_mv((int)(base >> 24 & 15), (px & 3) | (py & 3) << 2, dx, dy);
    return 1;
}
/* indexed entry -> the raw entry bytes (h->last). Split quarters: one nibble each (index / 15 escape), a near code is
   14 + base, ex, ey nibbles; padded to a byte, then the escaped raw vectors in order. Whole tiles: the entry
   byte's low nibble (index + 1 / 14 near entry 0: [ex << 4 | ey] / 15 escape: raw) */
static const uint8_t *hr_vread(hr_t *h) {
    const uint8_t b = *h->p; const int hi = b >> 4, a = b & 15;
    uint8_t *o = h->last; int len;
    if (hi == IBC_HDR) {
        uint32_t v;
        if (a == 15) { if (h->end - h->p < 5 || h->p[1] >> 4) return NULL; v = get32be(h->p + 1); h->p += 5; }
        else { if (!a || a > VL_TILE || a > h->vl.n || !(h->vl.v[a - 1] & VK_IBC)) return NULL; v = (uint32_t)h->vl.v[a - 1]; h->p++; }
        vl_use(&h->vl, VK_IBC | v);
        o[0] = (uint8_t)(IBC_HDR << 4 | v >> 24); o[1] = (uint8_t)(v >> 16); o[2] = (uint8_t)(v >> 8); o[3] = (uint8_t)v; len = 4;
    } else if (hi == SPLIT_HDR) {
        const int pat = h->p[0] >> 2 & 3; /* e1 folded into e0 bits 2-3: one of the common patterns */
        if (h->end - h->p < (pat ? 1 : 2)) return NULL;
        o[0] = h->p[0] & 0xF3; o[1] = pat ? split_pat[pat] : h->p[1]; h->p += pat ? 1 : 2; len = 2;
        int cd[4][4], ft[4], nf = 0, ni = 0;
        const uint8_t *np = h->p; const size_t av = (size_t)(h->end - h->p);
#define NIB(v) do { if ((size_t)(ni >> 1) >= av) return NULL; (v) = ni & 1 ? np[ni >> 1] & 15 : np[ni >> 1] >> 4; ni++; } while (0)
        for (int q = 0; q < 4; q++) {
            const int t = o[1] >> (2 * q) & 3;
            if (t != Q_MV && t != Q_IBC) continue;
            NIB(cd[nf][0]);
            if (cd[nf][0] == 14) { if (t != Q_MV) return NULL; NIB(cd[nf][1]); NIB(cd[nf][2]); NIB(cd[nf][3]); }
            ft[nf++] = t;
        }
#undef NIB
        if ((ni & 1) && (np[ni >> 1] & 15)) return NULL; /* padding nibble */
        h->p += (ni + 1) >> 1;
        for (int f = 0; f < nf; f++) {
            const int t = ft[f], x = cd[f][0];
            uint64_t k;
            if (x == 15) {
                if (t == Q_MV) { if (h->end - h->p < 3) return NULL; k = vk_mv(h->p[0] >> 4, h->p[0] & 15, (int8_t)h->p[1], (int8_t)h->p[2]); h->p += 3; }
                else { if (h->end - h->p < 4 || h->p[0] >> 4) return NULL; k = VK_IBC | get32be(h->p); h->p += 4; }
            } else if (x == 14) { if (cd[f][1] >= h->vl.n || !vk_near(h->vl.v[cd[f][1]], cd[f][2], cd[f][3], &k)) return NULL; }
            else { if (x >= h->vl.n) return NULL; k = h->vl.v[x]; if ((t == Q_IBC) != !!(k & VK_IBC)) return NULL; }
            vl_use(&h->vl, k);
            if (t == Q_MV) { o[len++] = (uint8_t)((k >> 16 & 15) | (k >> 24 & 15) << 4); o[len++] = (uint8_t)(k >> 8); o[len++] = (uint8_t)k; }
            else { o[len++] = (uint8_t)(k >> 24 & 15); o[len++] = (uint8_t)(k >> 16); o[len++] = (uint8_t)(k >> 8); o[len++] = (uint8_t)k; }
        }
        if (is_mask_e1(o[1])) { if (h->end - h->p < 2) return NULL; o[len++] = h->p[0]; o[len++] = h->p[1]; h->p += 2; }
    } else if (hi == LP_K_COPYMV || hi == LP_K_MCRESMV || hi == LP_K_MCRESMV2 || hi == (8 | LP_K_MCRESMV) || hi == (8 | LP_K_MCRESMV2)) {
        const int kind = hi & 7, cm = kind == LP_K_COPYMV;
        uint64_t k;
        if (a == 15) {
            if (cm) { if (h->end - h->p < 3) return NULL; k = vk_mv(0, 0, (int8_t)h->p[1], (int8_t)h->p[2]); h->p += 3; }
            else { if (h->end - h->p < 4 || h->p[1] > 15) return NULL; k = vk_mv(0, h->p[1], (int8_t)h->p[2], (int8_t)h->p[3]); h->p += 4; }
        } else if (a == 14) {
            if (h->end - h->p < 2) return NULL;
            if (!h->vl.n || !vk_near(h->vl.v[0], h->p[1] >> 4, h->p[1] & 15, &k) || (k >> 24)) return NULL;
            h->p += 2;
        } else { if (!a || a > h->vl.n) return NULL; k = h->vl.v[a - 1]; if (k >> 24) return NULL; h->p++; }
        const int fr = (int)(k >> 16 & 15);
        if ((cm && fr) || (kind == LP_K_MCRESMV2 && !fr)) return NULL;
        vl_use(&h->vl, k);
        o[0] = (uint8_t)(hi << 4 | fr); o[1] = (uint8_t)(k >> 8); o[2] = (uint8_t)k; len = 3;
    } else {
        len = entry_len(b);
        if (h->end - h->p < len) return NULL;
        memcpy(o, h->p, (size_t)len); h->p += len;
    }
    h->last_len = len;
    return h->last;
}
/* encoder: header cost (1/16 bit) of a whole-tile explicit vector: 1 B on a list hit, else the raw 3 B (pricing the near code measured no gain) */
static inline int mv_off(const vlist *vl, int fr, int dx, int dy) {
    if (!LP_VIDX || !vl) return 384;
    const int x = vl_find(vl, vk_mv(0, fr & 15, dx, dy));
    return x >= 0 && x < VL_TILE ? 128 : 384;
}
/* encoder: a near code for motion key k (the first list entry, index < 15, same reference, within 7 quarter pixels) */
static inline int vl_near(const vlist *l, uint64_t k, int *base, int *ex, int *ey) {
    if (k & VK_IBC) return 0;
    const int kf = (int)(k >> 16 & 15), kx = 4 * (int8_t)(k >> 8) + (kf & 3), ky = 4 * (int8_t)k + (kf >> 2);
    for (int j = 0; j < l->n && j < 15; j++) {
        const uint64_t c = l->v[j];
        if ((c & VK_IBC) || (c >> 24) != (k >> 24)) continue;
        const int cf = (int)(c >> 16 & 15), ddx = kx - 4 * (int8_t)(c >> 8) - (cf & 3), ddy = ky - 4 * (int8_t)c - (cf >> 2);
        if (ddx < -7 || ddx > 7 || ddy < -7 || ddy > 7) continue;
        *base = j; *ex = ddx + 7; *ey = ddy + 7; return 1;
    }
    return 0;
}
/* the vector keys of one raw entry (0..4) */
static int entry_keys(const uint8_t *e, uint64_t *k) {
    const int hi = e[0] >> 4; int n = 0;
    if (hi == IBC_HDR) { k[n++] = VK_IBC | ((uint32_t)(e[0] & 15) << 24 | (uint32_t)e[1] << 16 | (uint32_t)e[2] << 8 | e[3]); }
    else if (hi == SPLIT_HDR) {
        int j = 2;
        for (int q = 0; q < 4; q++) {
            const int t = e[1] >> (2 * q) & 3;
            if (t == Q_MV) { k[n++] = vk_mv(e[j] >> 4, e[j] & 15, (int8_t)e[j + 1], (int8_t)e[j + 2]); j += 3; }
            else if (t == Q_IBC) { k[n++] = VK_IBC | get32be(e + j); j += 4; }
        }
    } else if (hi == LP_K_COPYMV || hi == LP_K_MCRESMV || hi == LP_K_MCRESMV2 || hi == (8 | LP_K_MCRESMV) || hi == (8 | LP_K_MCRESMV2))
        k[n++] = vk_mv(0, hi == LP_K_COPYMV ? 0 : e[0] & 15, (int8_t)e[1], (int8_t)e[2]);
    return n;
}
/* encoder estimate (1/16 bit) of a raw entry's cost in the indexed form, given the slice's list so far: an index hit is a
   nibble (whole tiles: the entry byte), a miss is priced as the raw vector (the slice may stay raw) */
static int hdr_vcost(const vlist *vl, const uint8_t *e, int len) {
    uint64_t k[4]; const int n = entry_keys(e, k), hi = e[0] >> 4;
    if (!n) return len * 128;
    vlist l = *vl; int c = 0;
    if (hi == SPLIT_HDR) {
        c = (e[1] == split_pat[1] || e[1] == split_pat[2] || e[1] == split_pat[3] ? 1 : 2) * 128;
        for (int i = 0; i < n; i++) {
            const int x = vl_find(&l, k[i]); int bb, ex, ey;
            c += x >= 0 && x < VL_Q ? 64 : vl_near(&l, k[i], &bb, &ex, &ey) ? 256 : (k[i] & VK_IBC ? 4 : 3) * 128;
            vl_use(&l, k[i]);
        }
        return c + (is_mask_e1(e[1]) ? 2 * 128 : 0);
    }
    const int x = vl_find(&l, k[0]);
    return x >= 0 && x < VL_TILE ? 128 : len * 128;
}
/* encoder: raw header stream -> indexed form with seeds sd[0..K-1]. o = NULL: length only. Mirrors hr_vread */
#define HX_PUT(x) do { if (o) o[n] = (uint8_t)(x); n++; } while (0)
static size_t hx_code(const uint8_t *r, size_t rl, uint8_t *o, const uint64_t *sd, int K) {
    size_t n = 0, i = 0;
    vlist l; l.n = K; memcpy(l.v, sd, (size_t)K * sizeof *sd);
    HX_PUT(K);
    for (int j = 0; j < K; j++) {
        const uint64_t k = sd[j];
        if (k & VK_IBC) { HX_PUT(1); HX_PUT(k >> 24 & 15); HX_PUT(k >> 16); HX_PUT(k >> 8); HX_PUT(k); }
        else { HX_PUT(0); HX_PUT((k >> 16 & 15) | (k >> 24 & 15) << 4); HX_PUT(k >> 8); HX_PUT(k); }
    }
    while (i < rl) {
        const uint8_t b = r[i]; const int hi = b >> 4;
        if (is_rpfx(b)) { const int m = b == 0xD0 ? 2 : 1; for (int j = 0; j < m; j++) HX_PUT(r[i + j]); i += (size_t)m; continue; }
        if (hi == LP_K_REPEAT) { const int m = (b & 15) == 15 ? 2 : 1; for (int j = 0; j < m; j++) HX_PUT(r[i + j]); i += (size_t)m; continue; }
        if (hi == IBC_HDR) {
            const uint32_t v = (uint32_t)(b & 15) << 24 | (uint32_t)r[i + 1] << 16 | (uint32_t)r[i + 2] << 8 | r[i + 3];
            const int x = vl_find(&l, VK_IBC | v);
            if (x >= 0 && x < VL_TILE) HX_PUT(IBC_HDR << 4 | (x + 1));
            else { HX_PUT(IBC_HDR << 4 | 15); HX_PUT(v >> 24); HX_PUT(v >> 16); HX_PUT(v >> 8); HX_PUT(v); }
            vl_use(&l, VK_IBC | v); i += 4; continue;
        }
        if (hi == SPLIT_HDR) {
            const uint8_t e1 = r[i + 1]; size_t j = i + 2;
            const int pat = e1 == split_pat[1] ? 1 : e1 == split_pat[2] ? 2 : e1 == split_pat[3] ? 3 : 0;
            HX_PUT(b | pat << 2); if (!pat) HX_PUT(e1);
            int nn = 0, nb[16]; size_t esc[4]; int em[4], ne = 0;
            for (int q = 0; q < 4; q++) {
                const int t = e1 >> (2 * q) & 3;
                if (t != Q_MV && t != Q_IBC) continue;
                const int m = t == Q_MV ? 3 : 4;
                const uint64_t k = t == Q_MV ? vk_mv(r[j] >> 4, r[j] & 15, (int8_t)r[j + 1], (int8_t)r[j + 2]) : VK_IBC | get32be(r + j);
                const int x = vl_find(&l, k); int bb, ex, ey;
                if (x >= 0 && x < VL_Q) nb[nn++] = x;
                else if (vl_near(&l, k, &bb, &ex, &ey)) { nb[nn++] = 14; nb[nn++] = bb; nb[nn++] = ex; nb[nn++] = ey; }
                else { nb[nn++] = 15; esc[ne] = j; em[ne++] = m; }
                vl_use(&l, k); j += (size_t)m;
            }
            for (int u = 0; u < nn; u += 2) HX_PUT(nb[u] << 4 | (u + 1 < nn ? nb[u + 1] : 0));
            for (int e = 0; e < ne; e++) for (int u = 0; u < em[e]; u++) HX_PUT(r[esc[e] + u]);
            if (is_mask_e1(e1)) { HX_PUT(r[j]); HX_PUT(r[j + 1]); j += 2; }
            i = j; continue;
        }
        if (hi == LP_K_COPYMV || hi == LP_K_MCRESMV || hi == LP_K_MCRESMV2 || hi == (8 | LP_K_MCRESMV) || hi == (8 | LP_K_MCRESMV2)) {
            const int fr = hi == LP_K_COPYMV ? 0 : b & 15;
            const uint64_t k = vk_mv(0, fr, (int8_t)r[i + 1], (int8_t)r[i + 2]);
            const int x = vl_find(&l, k); int bb, ex, ey;
            if (x >= 0 && x < VL_TILE) HX_PUT(hi << 4 | (x + 1));
            else if (vl_near(&l, k, &bb, &ex, &ey) && bb == 0) { HX_PUT(hi << 4 | 14); HX_PUT(ex << 4 | ey); }
            else { HX_PUT(hi << 4 | 15); if (hi != LP_K_COPYMV) HX_PUT(fr); HX_PUT(r[i + 1]); HX_PUT(r[i + 2]); }
            vl_use(&l, k); i += 3; continue;
        }
        const int m = entry_len(b);
        for (int j = 0; j < m; j++) HX_PUT(r[i + j]);
        i += (size_t)m;
    }
    return n;
}
#undef HX_PUT
static int u64cmp(const void *a, const void *b) { const uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b; return x < y ? -1 : x > y; }
/* choose the slice's header form: raw, or indexed with K seeds (the slice's vectors seen >= m times, most frequent
   first); rewrites h[0..*hl) in place when indexed is shorter. keys: scratch for one key per coded vector. Returns the flag */
static int hx_pack(uint8_t *h, size_t *hl, uint8_t *tmp, uint64_t *keys) {
    size_t nk = 0, i = 0;
    const size_t rl = *hl;
    while (i < rl) { /* collect the vector keys */
        const uint8_t b = h[i]; const int hi = b >> 4;
        if (is_rpfx(b)) { i += b == 0xD0 ? 2 : 1; continue; }
        if (hi == LP_K_REPEAT) { i += (b & 15) == 15 ? 2 : 1; continue; }
        if (hi == IBC_HDR) { keys[nk++] = VK_IBC | ((uint32_t)(b & 15) << 24 | (uint32_t)h[i + 1] << 16 | (uint32_t)h[i + 2] << 8 | h[i + 3]); i += 4; continue; }
        if (hi == SPLIT_HDR) {
            size_t j = i + 2;
            for (int q = 0; q < 4; q++) {
                const int t = h[i + 1] >> (2 * q) & 3;
                if (t == Q_MV) { keys[nk++] = vk_mv(h[j] >> 4, h[j] & 15, (int8_t)h[j + 1], (int8_t)h[j + 2]); j += 3; }
                else if (t == Q_IBC) { keys[nk++] = VK_IBC | get32be(h + j); j += 4; }
            }
            if (is_mask_e1(h[i + 1])) j += 2;
            i = j; continue;
        }
        if (hi == LP_K_COPYMV || hi == LP_K_MCRESMV || hi == LP_K_MCRESMV2 || hi == (8 | LP_K_MCRESMV) || hi == (8 | LP_K_MCRESMV2)) {
            keys[nk++] = vk_mv(0, hi == LP_K_COPYMV ? 0 : b & 15, (int8_t)h[i + 1], (int8_t)h[i + 2]); i += 3; continue; }
        i += (size_t)entry_len(b);
    }
    if (nk < 2) return 0;
    /* distinct keys seen >= 2 times, packed as count << 33 | key, most frequent first */
    qsort(keys, nk, sizeof *keys, u64cmp);
    size_t nd = 0;
    for (size_t a = 0; a < nk;) {
        size_t e = a; while (e < nk && keys[e] == keys[a]) e++;
        if (e - a >= 2) keys[nd++] = (uint64_t)(e - a) << 33 | keys[a];
        a = e;
    }
    qsort(keys, nd, sizeof *keys, u64cmp);
    uint64_t top[VL_N]; int tc[VL_N], nt = 0;
    for (size_t d = nd; d-- > 0 && nt < VL_N; nt++) { top[nt] = keys[d] & ((1ull << 33) - 1); tc[nt] = (int)(keys[d] >> 33); }
    size_t best = rl; int bk = -1;
    static const int minc[3] = {1 << 30, 3, 2}; /* K = 0, vectors seen >= 3 times, >= 2 times */
    for (int v = 0; v < 3; v++) {
        int K = 0; while (K < nt && tc[K] >= minc[v]) K++;
        if (v && K == 0) continue;
        const size_t len = hx_code(h, rl, NULL, top, K);
        if (len < best) { best = len; bk = K; }
    }
    if (bk < 0) return 0;
    hx_code(h, rl, tmp, top, bk);
    memcpy(h, tmp, best); *hl = best;
    return 1;
}
/* ---------------- header entropy coding (LP_HAC) ----------------
   A slice's header bytes (raw or indexed form) are coded as nibbles with the frame's tables (contexts HB..):
   the walker below follows the entry grammar so every nibble has a structural context (entry kind given the
   previous kind, argument given the kind, and one per vector field). Stream: LEB128 byte count, 4-byte rANS
   state, 16-bit words (a single state; decoding must end on the initial state exactly at the stream end). */
enum { HC_KIND = 0, HC_ARG = 16, HC_REP = 32, HC_REF = 34, HC_E1 = 36, HC_QMV = 38, HC_QIBC = 39, HC_NB = 40, HC_ND = 41, HC_NF = 42,
       HC_PAD = 43, HC_FR = 44, HC_DX = 46, HC_DY = 48, HC_IBC = 50, HC_HIST = 58, HC_GEN = 62, HC_SEED = 64 };
typedef struct {
    uint8_t *b; size_t i, n;          /* bytes: encoder input, decoder output */
    int dec, bad, half;
    uint32_t (*cnt)[NS];
    uint16_t *sym; size_t ns;         /* encoder: symbols in order (ctx | nibble << 8) */
    const lp_ctx *c; uint32_t x; const uint8_t *p, *end; /* decoder: rANS */
} hk_t;
static inline int hk_nib(hk_t *w, int ctx, int v) {
    ctx += HB;
    if (w->dec) return w->bad ? 0 : dsym(w->c, w->cnt, &w->x, &w->p, w->end, &w->bad, ctx, 1);
    w->sym[w->ns++] = (uint16_t)(ctx | v << 8); w->cnt[ctx][v]++;
    return v;
}
static int hk_byte(hk_t *w, int ch) { /* contexts ch (high nibble), ch + 1 (low) */
    if (w->i >= w->n) { w->bad = 1; return 0; }
    const int e = w->dec ? 0 : w->b[w->i];
    const int hi = hk_nib(w, ch, e >> 4), v = hi << 4 | hk_nib(w, ch + 1, e & 15);
    w->b[w->i++] = (uint8_t)v;
    return v;
}
static int hk_n(hk_t *w, int ctx) { /* one nibble of a packed run (high first) */
    if (w->i >= w->n) { w->bad = 1; return 0; }
    const int e = w->dec ? 0 : w->half ? w->b[w->i] & 15 : w->b[w->i] >> 4, v = hk_nib(w, ctx, e);
    if (!w->half) { if (w->dec) w->b[w->i] = (uint8_t)(v << 4); w->half = 1; }
    else { if (w->dec) w->b[w->i] |= (uint8_t)v; w->i++; w->half = 0; }
    return v;
}
static inline int is_tvec(int hi) { return hi == LP_K_COPYMV || hi == LP_K_MCRESMV || hi == LP_K_MCRESMV2 || hi == (8 | LP_K_MCRESMV) || hi == (8 | LP_K_MCRESMV2); }
static void hk_ibc(hk_t *w, int nb) { for (int j = 4 - nb; j < 4; j++) hk_byte(w, HC_IBC + 2 * j); }
static void hk_mv(hk_t *w, int fr) { if (fr) hk_byte(w, HC_FR); hk_byte(w, HC_DX); hk_byte(w, HC_DY); }
static int hk_walk(hk_t *w, int vm) {
    if (vm) {
        const int K = hk_byte(w, HC_SEED);
        if (K > VL_N) return 0;
        for (int j = 0; j < K && !w->bad; j++) {
            const int tag = hk_byte(w, HC_SEED);
            if (tag == 0) hk_mv(w, 1); else if (tag == 1) hk_ibc(w, 4); else return 0;
        }
    }
    int prev = 0;
    while (w->i < w->n && !w->bad) {
        const int e = w->dec ? 0 : w->b[w->i];
        const int hi = hk_nib(w, HC_KIND + prev, e >> 4), a = hk_nib(w, HC_ARG + hi, e & 15);
        const uint8_t b0 = (uint8_t)(hi << 4 | a);
        w->b[w->i++] = b0; prev = hi;
        if (is_rpfx(b0)) { if (b0 == 0xD0) hk_byte(w, HC_REF); continue; }
        if (hi == LP_K_REPEAT) { if (a == 15) hk_byte(w, HC_REP); continue; }
        if (hi == IBC_HDR) { if (!vm) hk_ibc(w, 3); else if (a == 15) hk_ibc(w, 4); continue; }
        if (hi == SPLIT_HDR) {
            const int pat = vm ? a >> 2 & 3 : 0, e1 = pat ? split_pat[pat] : hk_byte(w, HC_E1);
            if (!vm) {
                for (int q = 0; q < 4; q++) { const int t = e1 >> (2 * q) & 3; if (t == Q_MV) hk_mv(w, 1); else if (t == Q_IBC) hk_ibc(w, 4); }
                if (is_mask_e1((uint8_t)e1)) { hk_byte(w, HC_GEN); hk_byte(w, HC_GEN); }
                continue;
            }
            int esc[4], ne = 0;
            w->half = 0;
            for (int q = 0; q < 4 && !w->bad; q++) {
                const int t = e1 >> (2 * q) & 3;
                if (t != Q_MV && t != Q_IBC) continue;
                const int x = hk_n(w, t == Q_MV ? HC_QMV : HC_QIBC);
                if (x == 14) { hk_n(w, HC_NB); hk_n(w, HC_ND); hk_n(w, HC_NF); }
                else if (x == 15) esc[ne++] = t;
            }
            if (w->half) hk_n(w, HC_PAD);
            for (int u = 0; u < ne; u++) { if (esc[u] == Q_MV) hk_mv(w, 1); else hk_ibc(w, 4); }
            if (is_mask_e1((uint8_t)e1)) { hk_byte(w, HC_GEN); hk_byte(w, HC_GEN); }
            continue;
        }
        if (is_tvec(hi)) {
            if (!vm) hk_mv(w, 0);
            else if (a == 15) hk_mv(w, hi != LP_K_COPYMV);
            else if (a == 14) hk_byte(w, HC_ND);
            continue;
        }
        for (int j = 1; j < entry_len(b0); j++) hk_byte(w, j < 3 ? HC_HIST + 2 * (j - 1) : HC_GEN);
    }
    return !w->bad;
}
/* encoder: nibble symbols of a slice's header bytes (counted into cnt); 0 if they do not fit */
static int hk_count(uint8_t *h, size_t n, int vm, uint16_t *sym, size_t cap, size_t *ns, uint32_t (*cnt)[NS]) {
    if (2 * n + 2 > cap) return 0;
    hk_t w = {h, 0, n, 0, 0, 0, cnt, sym, 0, NULL, 0, NULL, NULL};
    const int ok = hk_walk(&w, vm) && w.i == n;
    *ns = w.ns;
    return ok;
}
/* encoder: rANS-code the symbols backwards from buf + cap; returns the stream start */
static uint8_t *hk_encode(const lp_ctx *c, const uint16_t *sym, size_t ns, size_t n, uint8_t *buf, size_t cap) {
    uint8_t *ptr = buf + cap;
    uint32_t x = RANS_L;
    for (size_t j = ns; j-- > 0;) {
        const uint32_t ctx = sym[j] & 0xFF, sy = sym[j] >> 8, st = c->cum[ctx][sy], fr = c->freq[ctx][sy];
        if (x >= ((RANS_L >> PSCALE) << RB) * fr) { ptr -= 2; ptr[0] = (uint8_t)x; ptr[1] = (uint8_t)(x >> 8); x >>= 16; }
        x = ((x / fr) << PSCALE) + (x % fr) + st;
    }
    ptr -= 4; ptr[0] = (uint8_t)x; ptr[1] = (uint8_t)(x >> 8); ptr[2] = (uint8_t)(x >> 16); ptr[3] = (uint8_t)(x >> 24);
    uint8_t v[5]; int k = 0;
    do { v[k] = (uint8_t)(n & 127); n >>= 7; if (n) v[k] |= 128; k++; } while (n);
    ptr -= k; memcpy(ptr, v, (size_t)k);
    return ptr;
}
/* decoder: header bytes of a slice into out (at most cap); returns their count, or -1 */
static long hk_decode(const lp_ctx *c, const uint8_t *p, size_t len, int vm, uint8_t *out, size_t cap, uint32_t (*cnt)[NS]) {
    const uint8_t *end = p + len;
    size_t n = 0; int sh = 0;
    for (;;) { if (p >= end || sh > 28) return -1; const int b = *p++; n |= (size_t)(b & 127) << sh; sh += 7; if (!(b & 128)) break; }
    if (n > cap || end - p < 4) return -1;
    hk_t w = {out, 0, n, 1, 0, 0, cnt, NULL, 0, c, (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24, p + 4, end};
    if (w.x < RANS_L) return -1;
    if (!hk_walk(&w, vm) || w.i != n || w.p != end || w.x != RANS_L) return -1;
    return (long)n;
}
/* indexed stream start: K (0..16), then K seeds, each a tag byte (0 motion: fraction | ref << 4, dx, dy; 1 IBC: 4 B) */
static int hr_vinit(hr_t *h) {
    h->vm = 1; h->vl.n = 0;
    if (h->p >= h->end) return 0;
    const int K = *h->p++;
    if (K > VL_N) return 0;
    uint64_t sd[VL_N];
    for (int i = 0; i < K; i++) {
        if (h->p >= h->end) return 0;
        const int tag = *h->p++;
        if (tag == 0) { if (h->end - h->p < 3) return 0; sd[i] = vk_mv(h->p[0] >> 4, h->p[0] & 15, (int8_t)h->p[1], (int8_t)h->p[2]); h->p += 3; }
        else if (tag == 1) { if (h->end - h->p < 4 || h->p[0] >> 4) return 0; sd[i] = VK_IBC | get32be(h->p); h->p += 4; }
        else return 0;
    }
    for (int i = 0; i < K; i++) h->vl.v[i] = sd[i];
    h->vl.n = K;
    return 1;
}

/* ---------------- global motion: row/column brightness profiles (G channel) ---------------- */
static int best_shift(const uint32_t *a, const uint32_t *b, int n, int R) {
    int best = 0;
    double bestc = -1, c0 = -1;
    for (int s = -R; s <= R; s++) {
        int lo = s < 0 ? -s : 0, hi = s > 0 ? n - s : n;
        if (hi - lo < n / 2) continue;
        int64_t acc = 0;
        for (int i = lo; i < hi; i++) { int64_t d = (int64_t)a[i] - b[i + s]; acc += d < 0 ? -d : d; }
        double cst = (double)acc / (hi - lo);
        if (s == 0) c0 = cst;
        if (bestc < 0 || cst < bestc) { bestc = cst; best = s; }
    }
    return (c0 >= 0 && bestc < 0.9 * c0) ? best : 0;
}
/* G projections of cur, banded over the pool: rows direct, columns as per-band partials */
#define GBANDS (2 * MAXT)
typedef struct { const lp_ctx *c; const uint8_t *src; uint32_t *dst; int nb; } gproj_job;
static void gproj_band(void *arg, int j) {
    const gproj_job *G = (const gproj_job *)arg;
    const lp_ctx *c = G->c;
    const int y0 = c->ph * j / G->nb, y1 = c->ph * (j + 1) / G->nb, pw = c->pw;
    uint32_t *col = c->gpart + (size_t)j * pw, *row = G->dst;
    memset(col, 0, (size_t)pw * sizeof *col);
    for (int y = y0; y < y1; y++) {
        const uint8_t *a = G->src + (size_t)y * c->stride + 1;
        uint32_t r = 0;
        for (int x = 0; x < pw; x++) { r += a[x * 3]; col[x] += a[x * 3]; }
        row[y] = r;
    }
}
static int gproj_alloc(lp_ctx *c) {
    if (c->gpc && c->gpr && c->gpart) return 1;
    free(c->gpc); free(c->gpr); free(c->gpart);
    const size_t n = (size_t)c->ph + c->pw;
    c->gpc = (uint32_t *)malloc(n * sizeof(uint32_t)); c->gpr = (uint32_t *)malloc(n * sizeof(uint32_t));
    c->gpart = (uint32_t *)malloc((size_t)GBANDS * c->pw * sizeof(uint32_t));
    return c->gpc && c->gpr && c->gpart;
}
static void gproj(lp_ctx *c, const uint8_t *src, uint32_t *dst) {
    const int nt = c->cfg.threads > 1 ? c->cfg.threads : 1;
    int nb = nt > 1 ? 2 * nt : 1;
    if (nb > GBANDS) nb = GBANDS;
    if (nb > c->ph / 16) nb = c->ph / 16 > 0 ? c->ph / 16 : 1;
    gproj_job G = {c, src, dst, nb};
    pool_run(c->pool, gproj_band, &G, nb);
    uint32_t *col = dst + c->ph;
    memcpy(col, c->gpart, (size_t)c->pw * sizeof *col);
    for (int j = 1; j < nb; j++) {
        const uint32_t *p = c->gpart + (size_t)j * c->pw;
        for (int x = 0; x < c->pw; x++) col[x] += p[x];
    }
}
/* cur(y) ~ ref(y + s) -> vector s. Uses the cached projections of the previous frame. */
static void global_motion(const lp_ctx *c, int *gx, int *gy) {
    *gy = best_shift(c->gpc, c->gpr, c->ph, c->cfg.global_range);
    *gx = best_shift(c->gpc + c->ph, c->gpr + c->ph, c->pw, c->cfg.global_range);
}

/* ---------------- encoder: phase-correlation global vector candidates (v0.10, bitstream unchanged) ----------------
   The G channel of cur and ref, box-decimated by pcd (power of 2, >= 4, so the transform is <= 512 per side),
   mean-removed and Hann-windowed, is transformed (pcn x pcm, zero padded). The normalised cross-power spectrum
   cur * conj(ref) / |..| transforms back to a surface whose peaks sit at -(translation) of each moving layer
   (Fourier shift theorem). The strongest peaks are refined at full resolution on a sample of changed tiles
   (exact tile matches first, then SAD) and compete with the projection vector and last frame's dominant
   vector for the two global slots G0/G1. ref's spectrum is carried from the previous frame (serial calls). */
#ifndef PC_PEAKS
#define PC_PEAKS 4      /* correlation peaks refined per frame */
#endif
#ifndef PC_WSAMPLE
#define PC_WSAMPLE 96  /* tiles scored per offset in the refinement window (then the full sample) */
#endif
#ifndef PC_GATE
#define PC_GATE 6 /* quiet frames before PC sleeps; 0 = always run. 3 lost 2.75% on mc3 and 1% on bbb (intermittent PC use), 6 loses <=0.04% */
#endif
#ifndef PC_PROBE
#define PC_PROBE 7 /* probe mask: sleeping PC still runs when (frame_no & PC_PROBE) == 0 */
#endif
#ifndef PC_MIN
#define PC_MIN 4 /* tiles, and 1/PC_DIV of coded tiles, that keep PC awake */
#endif
#ifndef PC_DIV
#define PC_DIV 200
#endif
#ifndef PC_SAMPLE
#define PC_SAMPLE 384   /* changed tiles sampled for refinement scoring */
#endif
#ifndef PC_MAXSIDE
#define PC_MAXSIDE 512  /* max transform side: decimation doubles from 4 until the frame fits */
#endif
static void pc_free(lp_ctx *c) {
    free(c->pcre); free(c->pcim); free(c->pcrre); free(c->pcrim); free(c->pccre); free(c->pccim);
    free(c->pctwr); free(c->pctwi); free(c->pcl); free(c->pcwx); free(c->pcwy);
    c->pcre = c->pcim = c->pcrre = c->pcrim = c->pccre = c->pccim = c->pctwr = c->pctwi = c->pcwx = c->pcwy = NULL; c->pcl = NULL;
    c->pcn = 0; c->pc_ok = 0;
}
/* transform side for a decimated extent e: the next power of two, or the one below when e exceeds it by <= 10%
   (the region is then cropped to its centre: 1080p decimated by 4 = 480 x 270 -> 512 x 256) */
static int pc_side(int e, int *use) {
    int n = 1;
    while (n < e) n *= 2;
    if (n / 2 >= 16 && e * 10 <= n / 2 * 11) n /= 2;
    *use = e < n ? e : n;
    return n;
}
static int pc_alloc(lp_ctx *c) {
    if (c->pcn) return 1;
    int d = 4;
    while (c->pw / d > PC_MAXSIDE || c->ph / d > PC_MAXSIDE) d *= 2;
    int dw, dh;
    const int n = pc_side(c->pw / d, &dw), m = pc_side(c->ph / d, &dh);
    if (n < 16 || m < 16) return 0;
    const size_t N = (size_t)n * m, mx = (size_t)(n > m ? n : m);
    c->pcre = malloc(N * sizeof(float)); c->pcim = malloc(N * sizeof(float));
    c->pcrre = malloc(N * sizeof(float)); c->pcrim = malloc(N * sizeof(float));
    c->pccre = malloc(N * sizeof(float)); c->pccim = malloc(N * sizeof(float));
    c->pctwr = malloc(mx / 2 * sizeof(float)); c->pctwi = malloc(mx / 2 * sizeof(float));
    c->pcl = malloc(2 * (size_t)c->tx * c->ty * sizeof(int32_t));
    c->pcwx = malloc((size_t)dw * sizeof(float)); c->pcwy = malloc((size_t)dh * sizeof(float));
    if (!c->pcre || !c->pcim || !c->pcrre || !c->pcrim || !c->pccre || !c->pccim || !c->pctwr || !c->pctwi || !c->pcl || !c->pcwx || !c->pcwy) { pc_free(c); return 0; }
    for (size_t k = 0; k < mx / 2; k++) { c->pctwr[k] = (float)cos(-2 * M_PI * (double)k / (double)mx); c->pctwi[k] = (float)sin(-2 * M_PI * (double)k / (double)mx); }
    for (int x = 0; x < dw; x++) c->pcwx[x] = (float)(0.5 - 0.5 * cos(2 * M_PI * (x + 0.5) / dw));
    for (int y = 0; y < dh; y++) c->pcwy[y] = (float)(0.5 - 0.5 * cos(2 * M_PI * (y + 0.5) / dh));
    c->pcd = d; c->pcn = n; c->pcm = m; c->pcdw = dw; c->pcdh = dh;
    c->pcx0 = (c->pw / d - dw) / 2 * d; c->pcy0 = (c->ph / d - dh) / 2 * d;
    c->pc_ok = 0;
    return 1;
}
/* FFT along the slow axis of a rows x width array (radix 2, unscaled; inv = inverse direction): each butterfly
   works on a whole row segment, so the inner loop runs over contiguous columns and vectorises. Columns xa..xb-1
   only: jobs take 64-column strips (a 512-row strip is 256 KB, cache resident across the stages). */
static void pc_vpass(const lp_ctx *c, float *re, float *im, int rows, int width, int inv, int xa, int xb) {
    const int mx = c->pcn > c->pcm ? c->pcn : c->pcm;
    for (int i = 1, j = 0; i < rows; i++) {
        int b = rows >> 1;
        for (; j & b; b >>= 1) j ^= b;
        j |= b;
        if (i < j) {
            float *ri = re + (size_t)i * width, *rj = re + (size_t)j * width, *ii = im + (size_t)i * width, *ij = im + (size_t)j * width;
            for (int x = xa; x < xb; x++) { float t = ri[x]; ri[x] = rj[x]; rj[x] = t; t = ii[x]; ii[x] = ij[x]; ij[x] = t; }
        }
    }
    for (int len = 2; len <= rows; len <<= 1) {
        const int h = len >> 1, ts = mx / len;
        for (int i = 0; i < rows; i += len)
            for (int k = 0; k < h; k++) {
                const float wr = c->pctwr[k * ts], wi = inv ? -c->pctwi[k * ts] : c->pctwi[k * ts];
                float *restrict ar = re + (size_t)(i + k) * width, *restrict ai = im + (size_t)(i + k) * width;
                float *restrict br = re + (size_t)(i + k + h) * width, *restrict bi = im + (size_t)(i + k + h) * width;
                for (int x = xa; x < xb; x++) {
                    const float xr = br[x] * wr - bi[x] * wi, xi = br[x] * wi + bi[x] * wr;
                    br[x] = ar[x] - xr; bi[x] = ai[x] - xi; ar[x] += xr; ai[x] += xi;
                }
            }
    }
}
typedef struct { const lp_ctx *c; float *re, *im, *dr, *di; int rows, width, inv; } pc_job;
static void pc_vpass_job(void *arg, int j) {
    const pc_job *P = (const pc_job *)arg;
    const int xa = 64 * j, xb = xa + 64 < P->width ? xa + 64 : P->width;
    pc_vpass(P->c, P->re, P->im, P->rows, P->width, P->inv, xa, xb);
}
static void pc_tr_job(void *arg, int j) { /* rows 16j.. of re/im (rows x width) -> columns of dr/di (width x rows) */
    const pc_job *P = (const pc_job *)arg;
    const int R = P->rows, Wd = P->width;
    for (int x0 = 0; x0 < Wd; x0 += 16)
        for (int y = 16 * j; y < 16 * j + 16 && y < R; y++)
            for (int x = x0; x < x0 + 16 && x < Wd; x++) {
                P->dr[(size_t)x * R + y] = P->re[(size_t)y * Wd + x]; P->di[(size_t)x * R + y] = P->im[(size_t)y * Wd + x];
            }
}
/* 2D transform: (re,im) rows x width -> (dr,di) width x rows (transposed), re/im destroyed */
static void pc_fft2(lp_ctx *c, float *re, float *im, float *dr, float *di, int rows, int width, int inv) {
    pc_job P = {c, re, im, dr, di, rows, width, inv};
    pool_run(c->pool, pc_vpass_job, &P, (width + 63) / 64);
    pool_run(c->pool, pc_tr_job, &P, (rows + 15) / 16);
    pc_job Q = {c, dr, di, NULL, NULL, width, rows, inv};
    pool_run(c->pool, pc_vpass_job, &Q, (rows + 63) / 64);
}
/* spectrum of the decimated, windowed G channel of src */
static void pc_spectrum(lp_ctx *c, const uint8_t *src, float *re, float *im) {
    const int d = c->pcd, n = c->pcn, m = c->pcm, dw = c->pcdw, dh = c->pcdh;
    float *wr = c->pcre;
    memset(wr, 0, (size_t)n * m * sizeof(float)); memset(c->pcim, 0, (size_t)n * m * sizeof(float));
    double sum = 0;
    for (int y = 0; y < dh; y++) {
        float *o = wr + (size_t)y * n;
        for (int yy = 0; yy < d; yy++) {
            const uint8_t *a = src + (size_t)(c->pcy0 + y * d + yy) * c->stride + (size_t)c->pcx0 * 3 + 1;
            for (int x = 0; x < dw; x++) {
                unsigned s = 0;
                for (int xx = 0; xx < d; xx++) s += a[(x * d + xx) * 3];
                o[x] += (float)s;
            }
        }
        for (int x = 0; x < dw; x++) sum += o[x];
    }
    const float mean = (float)(sum / ((double)dw * dh));
    for (int y = 0; y < dh; y++) {
        float *o = wr + (size_t)y * n;
        const float wy = c->pcwy[y];
        for (int x = 0; x < dw; x++) o[x] = (o[x] - mean) * c->pcwx[x] * wy;
    }
    pc_fft2(c, c->pcre, c->pcim, re, im, m, n, 0); /* spectrum stored transposed (n x m) */
}
/* score of vector (vx,vy) on the sampled tiles: exact matches, then summed SAD over in-range tiles */
typedef struct { int vx, vy, ex; double sad; } pc_cand;
/* SAD of 4 of a tile's 16 rows (refinement); full tiles for the final ranking */
static unsigned pc_sad4(const uint8_t *a, const uint8_t *b, size_t stride) {
    unsigned s = 0;
    for (int y = 1; y < T; y += 5) {
        const uint8_t *p = a + (size_t)y * stride, *q = b + (size_t)y * stride;
#if defined(__SSE2__)
        __m128i v = _mm_add_epi64(_mm_sad_epu8(_mm_loadu_si128((const __m128i *)p), _mm_loadu_si128((const __m128i *)q)),
                                  _mm_add_epi64(_mm_sad_epu8(_mm_loadu_si128((const __m128i *)(p + 16)), _mm_loadu_si128((const __m128i *)(q + 16))),
                                                _mm_sad_epu8(_mm_loadu_si128((const __m128i *)(p + 32)), _mm_loadu_si128((const __m128i *)(q + 32)))));
        s += (unsigned)_mm_cvtsi128_si32(v) + (unsigned)_mm_cvtsi128_si32(_mm_srli_si128(v, 8));
#else
        for (int i = 0; i < TROW; i++) s += (unsigned)abs(p[i] - q[i]);
#endif
    }
    return s;
}
static void pc_score_s(const lp_ctx *c, int nl, int st, pc_cand *k, int full, unsigned *nin) {
    unsigned ex = 0, in = 0, cnt = 0; uint64_t sad = 0;
    for (int i = 0; i < nl; i += st) {
        cnt++;
        const int x0 = c->pcl[2 * i], y0 = c->pcl[2 * i + 1], X = x0 + k->vx, Y = y0 + k->vy;
        if (X < 0 || Y < 0 || X + T > c->pw || Y + T > c->ph) continue;
        const uint8_t *a = c->cur + (size_t)y0 * c->stride + (size_t)x0 * 3, *b = c->ref + (size_t)Y * c->stride + (size_t)X * 3;
        const unsigned s = full ? lp_sad_tile(a, b, c->stride) : pc_sad4(a, b, c->stride);
        ex += s == 0; sad += s; in++;
    }
    k->ex = (int)ex;
    k->sad = in * 4 >= cnt ? (double)sad / in : 1e30; /* most of the sample must be reachable */
    if (nin) *nin = in;
}
static void pc_score(const lp_ctx *c, int nl, pc_cand *k, int full) { pc_score_s(c, nl, 1, k, full, NULL); }
static int pc_better(const pc_cand *a, const pc_cand *b) { return a->ex != b->ex ? a->ex > b->ex : a->sad < b->sad; }
/* pick G0/G1 (g[0..3]) among the projection vector, last frame's dominant vector and the refined peaks */
static void pc_global(lp_ctx *c, int g[4]) {
    if (!pc_alloc(c)) return;
    const int n = c->pcn, m = c->pcm, d = c->pcd;
    /* sample of changed tiles */
    int nl = 0, nch = 0;
    for (int ty = 0; ty < c->ty; ty++)
        for (int tx = 0; tx < c->tx; tx++) {
            const size_t o = (size_t)ty * T * c->stride + (size_t)tx * T * 3;
            if (lp_sad_tile(c->cur + o, c->ref + o, c->stride) == 0) continue;
            c->pcl[2 * nch] = tx * T; c->pcl[2 * nch + 1] = ty * T; nch++;
        }
    if (nch < 8) return;
    if (nch > PC_SAMPLE) { /* even subsample */
        for (int i = 0; i < PC_SAMPLE; i++) { const int j = (int)((int64_t)i * nch / PC_SAMPLE); c->pcl[2 * i] = c->pcl[2 * j]; c->pcl[2 * i + 1] = c->pcl[2 * j + 1]; }
        nl = PC_SAMPLE;
    } else nl = nch;
    if (!c->pc_ok) pc_spectrum(c, c->ref, c->pcrre, c->pcrim);
    pc_spectrum(c, c->cur, c->pccre, c->pccim);
    c->pc_fresh = 1;
    const size_t N = (size_t)n * m;
    for (size_t i = 0; i < N; i++) {
        const float ar = c->pccre[i], ai = c->pccim[i], br = c->pcrre[i], bi = c->pcrim[i];
        const float xr = ar * br + ai * bi, xi = ai * br - ar * bi, mg = sqrtf(xr * xr + xi * xi);
        c->pcre[i] = mg > 1e-3f ? xr / mg : 0; c->pcim[i] = mg > 1e-3f ? xi / mg : 0;
    }
    pc_fft2(c, c->pcre, c->pcim, c->pcrre, c->pcrim, n, m, 1); /* back to m x n; ref's spectrum is not needed again */
    c->pc_ok = 0;
    const float *sf = c->pcrre;
    /* strongest local maxima (3x3, cyclic), excluding the static peak */
    int px[PC_PEAKS], py[PC_PEAKS], np = 0; float pv[PC_PEAKS];
    for (int y = 0; y < m; y++)
        for (int x = 0; x < n; x++) {
            const float v = sf[(size_t)y * n + x];
            if (np == PC_PEAKS && v <= pv[np - 1]) continue;
            if (!x && !y) continue;
            int mx_ = 1;
            for (int dy = -1; dy <= 1 && mx_; dy++)
                for (int dx = -1; dx <= 1; dx++) {
                    if (!dx && !dy) continue;
                    if (sf[(size_t)((y + dy + m) & (m - 1)) * n + ((x + dx + n) & (n - 1))] > v) { mx_ = 0; break; }
                }
            if (!mx_) continue;
            int k = np < PC_PEAKS ? np++ : PC_PEAKS - 1;
            while (k > 0 && pv[k - 1] < v) { pv[k] = pv[k - 1]; px[k] = px[k - 1]; py[k] = py[k - 1]; k--; }
            pv[k] = v; px[k] = x; py[k] = y;
        }
    pc_cand cand[PC_PEAKS + 2]; int nc = 0;
    for (int i = 0; i < np; i++) {
        const int sx = px[i] < n / 2 ? px[i] : px[i] - n, sy = py[i] < m / 2 ? py[i] : py[i] - m;
        pc_cand b = {-sx * d, -sy * d, 0, 0};
        if (b.vx < -32767 || b.vx > 32767 || b.vy < -32767 || b.vy > 32767) continue;
        pc_score(c, nl, &b, 0);
        { /* refine at full resolution: every offset within +-d of the peak (a hill climb random-walks on flat SAD
             landscapes such as grain, noise or text, where only the exact offset stands out), then 1-px climb */
            const int cx = b.vx, cy = b.vy, st = nl >= 4 * PC_WSAMPLE ? nl / PC_WSAMPLE : 1;
            unsigned in = 0;
            pc_score_s(c, nl, st, &b, 0, &in);
            for (int dy = -d; dy <= d && !(in && b.ex == (int)in); dy++) /* stop once every sampled tile matches */
                for (int dx = -d; dx <= d; dx++) {
                    if (!dx && !dy) continue;
                    pc_cand q = {cx + dx, cy + dy, 0, 0};
                    if (!q.vx && !q.vy) continue;
                    unsigned qin = 0;
                    pc_score_s(c, nl, st, &q, 0, &qin);
                    if (pc_better(&q, &b)) { b = q; in = qin; if (in && b.ex == (int)in) break; }
                }
            pc_score(c, nl, &b, 0);
        }
        for (int step = 1; step >= 1; step /= 2)
            for (int moved = 1, it = 0; moved && it < 8; it++) {
                moved = 0;
                const int cx = b.vx, cy = b.vy;
                for (int dy = -step; dy <= step; dy += step)
                    for (int dx = -step; dx <= step; dx += step) {
                        if (!dx && !dy) continue;
                        pc_cand q = {cx + dx, cy + dy, 0, 0};
                        if (!q.vx && !q.vy) continue;
                        pc_score(c, nl, &q, 0);
                        if (pc_better(&q, &b)) { b = q; moved = 1; }
                    }
            }
        pc_score(c, nl, &b, 1);
        cand[nc++] = b;
    }
    const int ox[2] = {g[0], g[2]}, oy[2] = {g[1], g[3]};
    for (int i = 0; i < 2; i++) {
        if (!ox[i] && !oy[i]) continue;
        pc_cand q = {ox[i], oy[i], 0, 0};
        pc_score(c, nl, &q, 1);
        cand[nc++] = q;
    }
    int best[2] = {-1, -1};
    for (int i = 0; i < nc; i++) {
        if (cand[i].sad >= 1e30 || (!cand[i].vx && !cand[i].vy)) continue;
        int dup = 0;
        for (int j = 0; j < 2; j++) dup |= best[j] >= 0 && cand[best[j]].vx == cand[i].vx && cand[best[j]].vy == cand[i].vy;
        if (dup) continue;
        if (best[0] < 0 || pc_better(&cand[i], &cand[best[0]])) { best[1] = best[0]; best[0] = i; }
        else if (best[1] < 0 || pc_better(&cand[i], &cand[best[1]])) best[1] = i;
    }
    if (best[0] >= 0) { g[0] = cand[best[0]].vx; g[1] = cand[best[0]].vy; }
    if (best[1] >= 0) { g[2] = cand[best[1]].vx; g[3] = cand[best[1]].vy; }
}

static inline void put16(uint8_t *p, int v) { p[0] = (uint8_t)v; p[1] = (uint8_t)((unsigned)v >> 8); }
static inline int get16s(const uint8_t *p) { return (int16_t)(uint16_t)(p[0] | p[1] << 8); }
static inline void put32(uint8_t *p, size_t v) { put16(p, (int)(v & 0xFFFF)); put16(p + 2, (int)((v >> 16) & 0xFFFF)); }
static inline size_t get32(const uint8_t *p) { return (size_t)p[0] | (size_t)p[1] << 8 | (size_t)p[2] << 16 | (size_t)p[3] << 24; }
/* ---------------- skip map (v0.10): mode byte, then
   0 raw bitmap | 1 binary rANS, context left/above/same tile of the previous frame | 2 same, previous-frame bit taken as 0
   (batch encoding: frames are coded in parallel) | 3 no tile skipped (nothing follows).
   Coded: 6 bytes = 8 x 6-bit addresses (context order), u32 length, rANS bytes. An address expands to a 12-bit
   probability on a log-odds scale (skq); off-frame neighbours count as skipped. ---------------- */
static const uint16_t skq[64] = {1, 1, 2, 2, 3, 4, 5, 6, 8, 11, 14, 18, 24, 31, 40, 52, 67, 87, 113, 146, 188, 241, 308, 393,
    497, 624, 777, 957, 1164, 1396, 1648, 1913, 2183, 2448, 2700, 2932, 3139, 3319, 3472, 3599, 3703, 3788, 3855, 3908, 3950,
    3983, 4009, 4029, 4044, 4056, 4065, 4072, 4078, 4082, 4085, 4088, 4090, 4091, 4092, 4093, 4094, 4094, 4095, 4095}; /* P(skip) */
#define SKM_L (1u << 23)
static inline int skm_bit(const uint8_t *m, int t) { return m[t >> 3] >> (t & 7) & 1; }
static inline int skm_ctx(const uint8_t *m, const uint8_t *prev, int t, int tx) {
    const int x = t % tx;
    return (x ? skm_bit(m, t - 1) : 1) | (t >= tx ? skm_bit(m, t - tx) : 1) << 1 | (prev ? skm_bit(prev, t) : 0) << 2;
}
/* encoder: writes the skip block for bitmap m (nb bytes); returns its length */
static size_t skm_write(lp_ctx *c, uint8_t *dst, const uint8_t *m, int usep) {
    const int n = c->tx * c->ty; const size_t nb = (size_t)(n + 7) / 8;
    int any = 0;
    for (size_t i = 0; i < nb; i++) any |= m[i];
    if (!any) { dst[0] = 3; return 1; }
    const uint8_t *prev = usep ? c->pskip : NULL;
    uint32_t cnt[8][2] = {{0}};
    for (int t = 0; t < n; t++) cnt[skm_ctx(m, prev, t, c->tx)][skm_bit(m, t)]++;
    int q[8];
    for (int k = 0; k < 8; k++) { /* the address with the fewest bits for this context's counts */
        double best = 1e300; q[k] = 32;
        for (int a = 0; a < 64; a++) {
            const double b = -(cnt[k][1] * log2(skq[a] / 4096.0) + cnt[k][0] * log2((4096 - skq[a]) / 4096.0));
            if (b < best) { best = b; q[k] = a; }
        }
    }
    /* rANS, symbols coded in reverse into the scratch buffer from its end */
    uint8_t *const e = c->skw + nb + 48, *o = e; uint32_t x = SKM_L;
    for (int t = n - 1; t >= 0; t--) {
        const int b = skm_bit(m, t); const uint32_t f1 = skq[q[skm_ctx(m, prev, t, c->tx)]];
        const uint32_t f = b ? f1 : 4096 - f1, st = b ? 0 : f1;
        while (x >= ((SKM_L >> 12) << 8) * f) { *--o = (uint8_t)x; x >>= 8; if (o <= c->skw) goto raw; }
        x = ((x / f) << 12) + x % f + st;
    }
    o -= 4; o[0] = (uint8_t)x; o[1] = (uint8_t)(x >> 8); o[2] = (uint8_t)(x >> 16); o[3] = (uint8_t)(x >> 24);
    {
        const size_t L = (size_t)(e - o);
        if (11 + L >= 1 + nb) goto raw;
        dst[0] = (uint8_t)(usep ? 1 : 2);
        uint64_t pk = 0;
        for (int k = 0; k < 8; k++) pk |= (uint64_t)q[k] << (6 * k);
        for (int i = 0; i < 6; i++) dst[1 + i] = (uint8_t)(pk >> (8 * i));
        put32(dst + 7, (uint32_t)L); memcpy(dst + 11, o, L);
        return 11 + L;
    }
raw:
    dst[0] = 0; memcpy(dst + 1, m, nb);
    return 1 + nb;
}
/* decoder: reads the skip block at *pp into out (nb bytes) using prev (previous frame's bitmap); 0 on error */
/* the skip block's end without decoding it (batch: maps were decoded by the header scan) */
static const uint8_t *skm_skip(const lp_ctx *c, const uint8_t *p, const uint8_t *end) {
    const size_t nb = (size_t)(c->tx * c->ty + 7) / 8;
    if (p >= end) return NULL;
    const int mode = *p++;
    if (mode == 3) return p;
    if (mode == 0) return (size_t)(end - p) < nb ? NULL : p + nb;
    if (mode > 3 || end - p < 10) return NULL;
    const size_t L = get32(p + 6); p += 10;
    return (size_t)(end - p) < L ? NULL : p + L;
}
static int skm_read(const lp_ctx *c, const uint8_t **pp, const uint8_t *end, const uint8_t *prev, uint8_t *out, int key) {
    const int n = c->tx * c->ty; const size_t nb = (size_t)(n + 7) / 8;
    const uint8_t *p = *pp;
    if (p >= end) return 0;
    const int mode = *p++;
    if (mode == 3) { memset(out, 0, nb); *pp = p; return 1; }
    if (key || mode > 3) return 0;
    if (mode == 0) {
        if ((size_t)(end - p) < nb) return 0;
        memcpy(out, p, nb); if (n & 7) out[nb - 1] &= (uint8_t)((1u << (n & 7)) - 1);
        *pp = p + nb; return 1;
    }
    if (end - p < 10) return 0;
    uint64_t pk = 0;
    for (int i = 0; i < 6; i++) pk |= (uint64_t)p[i] << (8 * i);
    uint16_t f1[8];
    for (int k = 0; k < 8; k++) f1[k] = skq[pk >> (6 * k) & 63];
    const size_t L = get32(p + 6); p += 10;
    if (L < 4 || (size_t)(end - p) < L) return 0;
    const uint8_t *r = p, *re = p + L;
    uint32_t x = (uint32_t)r[0] | (uint32_t)r[1] << 8 | (uint32_t)r[2] << 16 | (uint32_t)r[3] << 24; r += 4;
    if (x < SKM_L) return 0;
    if (mode == 2) prev = NULL;
    memset(out, 0, nb);
    for (int y = 0, t = 0; y < c->ty; y++) { /* context: left in a register, above / previous frame from the bitmaps */
        int left = 1;
        for (int xx = 0; xx < c->tx; xx++, t++) {
            const int up = y ? out[(t - c->tx) >> 3] >> ((t - c->tx) & 7) & 1 : 1, pv = prev ? prev[t >> 3] >> (t & 7) & 1 : 0;
            const uint32_t f = f1[left | up << 1 | pv << 2], sl = x & 4095, hi = x >> 12;
            const int bit = sl < f;
            x = bit ? f * hi + sl : (4096 - f) * hi + sl - f;
            out[t >> 3] |= (uint8_t)(bit << (t & 7)); left = bit;
            while (x < SKM_L) { if (r >= re) return 0; x = x << 8 | *r++; }
        }
    }
    if (r != re || x != SKM_L) return 0; /* every byte used, final state = initial */
    *pp = re; return 1;
}
/* frame integrity: CRC-32C (Castagnoli), hardware instruction where available */
static uint32_t crc32c_sw[8][256];
static void crc32c_init(void) {
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t r = i;
        for (int k = 0; k < 8; k++) r = r >> 1 ^ (0x82F63B78u & (0u - (r & 1)));
        crc32c_sw[0][i] = r;
    }
    for (int t = 1; t < 8; t++) for (int i = 0; i < 256; i++) crc32c_sw[t][i] = crc32c_sw[t - 1][i] >> 8 ^ crc32c_sw[0][crc32c_sw[t - 1][i] & 255];
}
static uint32_t crc32c_upd(uint32_t crc, const uint8_t *p, size_t n) {
#if defined(__SSE4_2__)
    uint64_t c = crc;
    for (; n >= 8; n -= 8, p += 8) { uint64_t v; memcpy(&v, p, 8); c = _mm_crc32_u64(c, v); }
    crc = (uint32_t)c;
    for (; n; n--) crc = _mm_crc32_u8(crc, *p++);
#else
    for (; n >= 8; n -= 8, p += 8) {
        const uint32_t lo = crc ^ (uint32_t)(p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24);
        crc = crc32c_sw[7][lo & 255] ^ crc32c_sw[6][lo >> 8 & 255] ^ crc32c_sw[5][lo >> 16 & 255] ^ crc32c_sw[4][lo >> 24] ^
              crc32c_sw[3][p[4]] ^ crc32c_sw[2][p[5]] ^ crc32c_sw[1][p[6]] ^ crc32c_sw[0][p[7]];
    }
    for (; n; n--) crc = crc >> 8 ^ crc32c_sw[0][(crc ^ *p++) & 255];
#endif
    return crc;
}
static uint32_t frame_crc(const uint8_t *f, size_t len) { /* len >= HDR_BYTES */
    return ~crc32c_upd(crc32c_upd(~0u, f, 16), f + HDR_BYTES, len - HDR_BYTES);
}
static int frame_crc_ok(const uint8_t *f, size_t len) { return len >= HDR_BYTES && get32(f + 16) == frame_crc(f, len); }


/* SAD of the tile at (x0,y0) against ref displaced by (dx,dy); UINT_MAX if not codable */
static unsigned sad_at(const lp_ctx *c, const uint8_t *src, int x0, int y0, int dx, int dy) {
    if (dx < -127 || dx > 127 || dy < -127 || dy > 127) return UINT_MAX;
    int X = x0 + dx, Y = y0 + dy;
    if (X < 0 || Y < 0 || X + T > c->pw || Y + T > c->ph) return UINT_MAX;
    return lp_sad_tile(src, MREF(c) + (size_t)Y * c->stride + (size_t)X * 3, c->stride);
}

/* candidate vectors for tile t */
static void candidates(const lp_ctx *c, int tx, int ty, int r0, const int g[4], int cx[4], int cy[4]) {
    int t = ty * c->tx + tx;
    cx[0] = g[0]; cy[0] = g[1];
    cx[1] = g[2]; cy[1] = g[3];
    cx[2] = tx ? c->mvx[t - 1] : 0; cy[2] = tx ? c->mvy[t - 1] : 0;
    cx[3] = ty > r0 ? c->mvx[t - c->tx] : 0; cy[3] = ty > r0 ? c->mvy[t - c->tx] : 0; /* not above the slice */
}

/* ---------------- encoder: independent slices ----------------
   Each slice (whole tile rows r0..r1-1) is encoded by its own job: decisions, header stream, symbol queue,
   LSB stream, counts and vector histogram are all slice-local. Candidates never look above the slice (top
   vector unavailable on its first row) and intra prediction treats pixels above it as unavailable. After
   all slices: tables are chosen from the summed counts, then every slice is rANS-coded (also in parallel). */
typedef struct enc_job_s {
    lp_ctx *c;
    int r0, r1, key, S;
    int g[4];
    hw_t hw;                    /* header stream writer */
    int hflag;                  /* header stream in the indexed form */
    int hac; size_t hns; const uint8_t *hc; size_t hcl; /* header stream entropy coded: symbols, coded stream */
    vlist evl;                  /* the decoder's vector list as the raw entries so far would build it (cost estimates) */
    bw_t lb;                    /* LSB stream writer */
    uint8_t *h0, *l0;           /* stream starts */
    uint8_t *mreg; size_t mcap; /* rANS output region (written backwards) */
    const uint8_t *ms; size_t ml;
    lp_stats st;
    int mref_dry, mdeep;        /* probe frame: a sleeping panel is searched without being used; mdeep: deepest panel distance that won */
    unsigned npay, ncc, pcuse, nmref, nibc, nsplit, ntry; uint64_t msave, mcost; /* nmref: tiles coded from the panel, msave / mcost: their saving / all costs (1/16 bit); pcuse: tiles coded with a vector only phase correlation offered */
} enc_job;

#ifdef LP_PTPROBE /* analysis only: 8x8 partitions (4 vectors per 16x16 tile, quarter-pel), gain vs the chosen tile;
                      pass 0: t-1 only, pass 1: each quarter also picks its own panel frame (+1B side per quarter) */
#include <stdio.h>
static double g_pt_n, g_pt_base, g_pt_w[2][3], g_pt_g[2][3];
static unsigned qsad8(const lp_ctx *c, int x0, int y0, int q, int px, int py, int fl, uint8_t *tmp) {
    const int ix = px >> 2, iy = py >> 2, fr = (px & 3) | (py & 3) << 2;
    if (ix < -127 || ix > 127 || iy < -127 || iy > 127) return UINT_MAX;
    if (fr) fetch_sub(c, x0 + ix, y0 + iy, fr | fl << 4, tmp); else fetch(c, x0 + ix, y0 + iy, tmp);
    const int ox = (q & 1) * 8, oy = (q >> 1) * 8; unsigned s = 0;
    for (int y = oy; y < oy + 8; y++) {
        const uint8_t *a = c->cur + (size_t)(y0 + y) * c->stride + (size_t)(x0 + ox) * 3, *b = tmp + y * TROW + ox * 3;
        for (int i = 0; i < 24; i++) s += (unsigned)abs(a[i] - b[i]);
    }
    return s;
}
static unsigned pt_quarter(const lp_ctx *c, int x0, int y0, int q, const int *cx, const int *cy, int qx0, int qy0, int d, uint8_t *out) {
    uint8_t tmp[T * TROW];
    static const int dd[8][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}, {1, 1}, {-1, -1}, {1, -1}, {-1, 1}};
    int sx[9] = {qx0, 4 * cx[0], 4 * cx[1], 4 * cx[2], 4 * cx[3], qx0 * d, 4 * cx[0] * d, 4 * cx[1] * d, 0}, sy[9] = {qy0, 4 * cy[0], 4 * cy[1], 4 * cy[2], 4 * cy[3], qy0 * d, 4 * cy[0] * d, 4 * cy[1] * d, 0};
    unsigned bs = UINT_MAX; int bx = 0, by = 0, bf = 0;
    for (int i = 0; i < (d > 1 ? 9 : 5); i++) { unsigned s1 = qsad8(c, x0, y0, q, sx[i], sy[i], 0, tmp); if (s1 < bs) { bs = s1; bx = sx[i]; by = sy[i]; } }
    if (bs == UINT_MAX) return bs;
    for (int step = 16; step >= 1 && bs; step >>= 1)
        for (int moved = 1, it = 0; moved && it < 8; it++) {
            moved = 0; const int ox = bx, oy = by;
            for (int j = 0; j < 8; j++) { const unsigned s1 = qsad8(c, x0, y0, q, ox + dd[j][0] * step, oy + dd[j][1] * step, 0, tmp);
                if (s1 < bs) { bs = s1; bx = ox + dd[j][0] * step; by = oy + dd[j][1] * step; moved = 1; } }
        }
    if ((bx | by) & 3) { unsigned s1 = qsad8(c, x0, y0, q, bx, by, 1, tmp); if (s1 < bs) { bs = s1; bf = 1; } }
    qsad8(c, x0, y0, q, bx, by, bf, tmp);
    const int ox = (q & 1) * 8, oy = (q >> 1) * 8;
    for (int y = oy; y < oy + 8; y++) memcpy(out + y * TROW + ox * 3, tmp + y * TROW + ox * 3, 24);
    return bs;
}
static int pt_cost(const lp_ctx *c, int x0, int y0, const uint8_t *pred) {
    uint8_t raw[3][TP], res[3][TP];
    mc_residual(c, x0, y0, pred, raw);
    int pc = INT_MAX;
    for (int cc = 0; cc <= 1; cc++) { int v = eval_bounded(c, raw, 0, cc, res, 384, INT_MAX); if (v < pc) pc = v; }
    return pc;
}
static void pt_probe(lp_ctx *c, int x0, int y0, const int *cx, const int *cy, int qx0, int qy0, int bestcost) {
    uint8_t pred[T * TROW], cand[T * TROW];
    static const int side[3] = {256 + 3 * 128, 256 + 6 * 128, 256 + 9 * 128}; /* own vector 2B + 3 more at 1/2/3 B */
    g_pt_n++; g_pt_base += bestcost / 128.0;
    for (int pass = 0; pass < 2; pass++) {
        const int nref = pass ? 1 + c->pan_n : 1;
        int nonzero = 0;
        for (int q = 0; q < 4; q++) {
            unsigned bq = UINT_MAX;
            for (int r = 0; r < nref; r++) {
                tl_mref = r ? c->pan[r - 1] : NULL;
                const unsigned s1 = pt_quarter(c, x0, y0, q, cx, cy, qx0, qy0, r + 1, cand);
                if (s1 < bq) { bq = s1; nonzero += r && q == 0 ? 0 : 0; const int ox = (q & 1) * 8, oy = (q >> 1) * 8;
                    for (int y = oy; y < oy + 8; y++) memcpy(pred + y * TROW + ox * 3, cand + y * TROW + ox * 3, 24); }
            }
            tl_mref = NULL;
        }
        const int pc = pt_cost(c, x0, y0, pred), extra = pass ? 4 * 128 : 0;
        for (int k = 0; k < 3; k++) if (pc != INT_MAX && pc + side[k] + extra < bestcost) { g_pt_w[pass][k]++; g_pt_g[pass][k] += (bestcost - pc - side[k] - extra) / 128.0; }
        (void)nonzero;
    }
}
void pt_report(void) {
    for (int p = 0; p < 2; p++)
        fprintf(stderr, "PT%s tiles %.0f base %.0fB | side 1B/vec: win %.0f gain %.0fB | 2B: win %.0f gain %.0fB | 3B: win %.0f gain %.0fB\n", p ? "panel" : "t1",
                g_pt_n, g_pt_base, g_pt_w[p][0], g_pt_g[p][0], g_pt_w[p][1], g_pt_g[p][1], g_pt_w[p][2], g_pt_g[p][2]);
}
#endif
#ifdef LP_IBCPROBE /* analysis only (1 slice): exact intra block copy. Per frame, hash every 16x16 and 8x8 block position of
   cur; per coded tile, look for an exact copy of the whole tile (IBC16) or of each 8x8 quarter (IBC8) in the already coded
   part of the same frame (source fully above the tile row, or fully left of the tile within it). Gain vs the encoder's
   cost of the tile's chosen coding; side cost: IBC16 4 B per tile; IBC8 as a partition: 1 B + 3 B per exact quarter,
   the other quarters keep their share of the tile's cost (an upper bound: their cost is not re-searched as 8x8). */
#include <stdio.h>
static uint64_t *g_ib_h[2]; static int32_t *g_ib_head[2], *g_ib_next[2]; static int g_ib_w, g_ib_hh, g_ib_lg = 20;
static double g_ib_st[2][8]; /* [key][0 tiles coded, 1 cost, 2 ibc16 hits, 3 ibc16 gain, 4 quarters hit, 5 ibc8 gain, 6 tiles with >=1 quarter] */
static uint64_t ib_hash(const uint8_t *p, size_t stride, int n) {
    uint64_t h = 0x9E3779B97F4A7C15ull;
    for (int y = 0; y < n; y++, p += stride) for (int i = 0; i < 3 * n; i += 8) { uint64_t v = 0; memcpy(&v, p + i, (3 * n - i) < 8 ? (size_t)(3 * n - i) : 8); h = (h ^ v) * 0xC2B2AE3D27D4EB4Full; h ^= h >> 29; }
    return h | 1;
}
static void ib_build(const lp_ctx *c) {
    const int W = c->pw, H = c->ph; const size_t N = (size_t)W * H;
    if (g_ib_w != W || g_ib_hh != H) {
        for (int k = 0; k < 2; k++) { free(g_ib_h[k]); free(g_ib_head[k]); free(g_ib_next[k]);
            g_ib_h[k] = malloc(N * 8); g_ib_next[k] = malloc(N * 4); g_ib_head[k] = malloc(((size_t)1 << g_ib_lg) * 4); }
        g_ib_w = W; g_ib_hh = H;
    }
    for (int k = 0; k < 2; k++) {
        const int n = k ? 8 : 16;
        memset(g_ib_head[k], 0xFF, ((size_t)1 << g_ib_lg) * 4);
        for (int y = 0; y + n <= H; y++) for (int x = 0; x + n <= W; x++) {
            const size_t i = (size_t)y * W + x; const uint64_t h = ib_hash(c->cur + (size_t)y * c->stride + (size_t)x * 3, c->stride, n);
            g_ib_h[k][i] = h; const uint32_t b = (uint32_t)((h * 0x9E3779B97F4A7C15ull) >> (64 - g_ib_lg));
            g_ib_next[k][i] = g_ib_head[k][b]; g_ib_head[k][b] = (int32_t)i;
        }
    }
}
/* exact causal match of the n x n block at (bx,by) inside tile (x0,y0): source fully above the tile row, or fully left */
static int ib_find(const lp_ctx *c, int k, int bx, int by, int x0, int y0) {
    const int n = k ? 8 : 16, W = g_ib_w; const size_t i0 = (size_t)by * W + bx; const uint64_t h = g_ib_h[k][i0];
    int steps = 0;
    for (int32_t j = g_ib_head[k][(uint32_t)((h * 0x9E3779B97F4A7C15ull) >> (64 - g_ib_lg))]; j >= 0 && steps < 512; j = g_ib_next[k][j], steps++) {
        if (g_ib_h[k][j] != h) continue;
        const int sx = j % W, sy = j / W;
        if (!(sy + n <= y0 || (sx + n <= x0 && sy + n <= y0 + T))) continue;
        int same = 1;
        for (int y = 0; y < n && same; y++) same = !memcmp(c->cur + (size_t)(sy + y) * c->stride + (size_t)sx * 3, c->cur + (size_t)(by + y) * c->stride + (size_t)bx * 3, (size_t)n * 3);
        if (same) return 1;
    }
    return 0;
}
static void ib_probe(const lp_ctx *c, int key, int x0, int y0, int bestcost) {
    double *s = g_ib_st[key]; s[0]++; s[1] += bestcost / 128.0;
    if (ib_find(c, 0, x0, y0, x0, y0)) { s[2]++; const double g = bestcost / 128.0 - 4; if (g > 0) s[3] += g; return; }
    int q = 0; for (int k = 0; k < 4; k++) q += ib_find(c, 1, x0 + (k & 1) * 8, y0 + (k >> 1) * 8, x0, y0);
    if (q) { s[4] += q; s[6]++; const double g = bestcost / 128.0 * q / 4 - (1 + 3 * q); if (g > 0) s[5] += g; }
}
void ib_report(void) {
    for (int k = 0; k < 2; k++) { const double *s = g_ib_st[k];
        fprintf(stderr, "IB%s coded %.0f cost %.0fB | ibc16 tiles %.0f gain %.0fB (%.2f%%) | ibc8 quarters %.0f in %.0f tiles gain %.0fB (%.2f%%)\n",
                k ? "key" : "P", s[0], s[1], s[2], s[3], s[1] > 0 ? 100 * s[3] / s[1] : 0, s[4], s[6], s[5], s[1] > 0 ? 100 * s[5] / s[1] : 0); }
}
#endif
/* ---------------- intra block copy (encoder): exact 16x16 copies from inside the frame ----------------
   Every 16x16 position of cur gets a 2D rolling polynomial hash (row hash rolled along x, then along y). Hash chains run
   in raster order (head = topmost, leftmost), so a lookup stops at the first source below the tile. Matches are verified. */
#ifndef LP_IBC
#define LP_IBC 1 /* encoder: intra block copy (decoder always supports it) */
#endif
#ifndef IBC_XSLICE
#define IBC_XSLICE 1 /* encoder: sources may lie in slices above (the threaded slice decoder waits for their rows) */
#endif
#ifndef IBC_STEPS
#define IBC_STEPS 64 /* chain entries tried per lookup */
#endif
#ifndef IBC_QUIET
#define IBC_QUIET 8  /* P frames: probe (build the table) every IBC_QUIET-th frame while it is off */
#endif
#ifndef IBC_CHAIN
#define IBC_CHAIN 4
#endif
#ifndef IBC_LGMAX
#define IBC_LGMAX 18
#endif
#ifndef IBC_MIN
#define IBC_MIN 2    /* copies a frame needs to keep the table on ... */
#endif
#ifndef IBC_SHARE
#define IBC_SHARE 512 /* ... and at least 1/IBC_SHARE of its coded tiles (games: ~1/1000, screen text: 1/300..1/25) */
#endif
#ifndef IBC_NOSEARCH
#define IBC_NOSEARCH 0 /* 1: an exact copy ends the tile's motion search (parallax3 +0.07%) */
#endif
#ifndef IBC_TAIL
#define IBC_TAIL 2   /* P frames: frames the table stays on after the last frame with IBC_MIN copies */
#endif
#define IBC_COST (4 * 128) /* 4 header bytes (costs include the header: coded tile 128, explicit vector 384) */
#define IBC_KIND 0x10    /* encoder-internal kind value */
static inline uint32_t ib_pix(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v & 0xFFFFFF; } /* reads 1 byte past: rows are padded */
/* hash of every n x n position (n = 16 or 8) into tab. 32-bit lanes so the column pass vectorises; a hash collision
   only costs a verification */
static int ibc_build(lp_ctx *c, ib_tab *tb, int n) {
    const int W = c->pw, nx = c->pw - n + 1, ny = c->ph - n + 1;
    if (nx < 1 || ny < 1) return 0;
    const size_t N = (size_t)W * ny;
    if (tb->N != N) {
        free(tb->g); free(tb->next); free(tb->head);
        int lg = 10; while (lg < IBC_LGMAX && ((size_t)1 << (lg + IBC_CHAIN)) < (size_t)nx * ny) lg++; /* ~2^IBC_CHAIN positions a bucket: the heads stay in cache */
        tb->g = (uint32_t *)malloc(N * sizeof *tb->g); tb->next = (int32_t *)malloc(N * sizeof *tb->next);
        tb->head = (int32_t *)malloc(((size_t)1 << lg) * sizeof *tb->head); tb->lg = lg; tb->N = N;
        if (!tb->g || !tb->next || !tb->head) { free(tb->g); free(tb->next); free(tb->head); memset(tb, 0, sizeof *tb); return 0; }
    }
    uint32_t *ring = (uint32_t *)malloc((size_t)(n + 1) * nx * sizeof *ring);
    if (!ring) return 0;
    const uint32_t B1 = 0x9E3779B1u, C1 = 0x85EBCA77u;
    uint32_t Bn = 1, Cn1 = 1;
    for (int i = 0; i < n; i++) Bn *= B1;
    for (int i = 0; i < n - 1; i++) Cn1 *= C1;
    for (int y = 0; y < c->ph; y++) {
        const uint8_t *p = c->cur + (size_t)y * c->stride;
        uint32_t *r = ring + (size_t)(y % (n + 1)) * nx, h = 0;
        for (int i = 0; i < n; i++) h = h * B1 + ib_pix(p + 3 * i);
        r[0] = h;
        for (int x = 1; x < nx; x++) { h = h * B1 - ib_pix(p + 3 * (x - 1)) * Bn + ib_pix(p + 3 * (x + n - 1)); r[x] = h; }
        const int y0 = y - (n - 1);
        if (y0 < 0) continue;
        uint32_t *g = tb->g + (size_t)y0 * W;
        if (!y0) {
            for (int x = 0; x < nx; x++) { uint32_t v = 0; for (int j = 0; j < n; j++) v = v * C1 + ring[(size_t)j * nx + x]; g[x] = v; }
        } else {
            const uint32_t *gp = g - W, *ro = ring + (size_t)((y0 - 1) % (n + 1)) * nx;
            for (int x = 0; x < nx; x++) g[x] = (gp[x] - ro[x] * Cn1) * C1 + r[x];
        }
    }
    free(ring);
    memset(tb->head, 0xFF, ((size_t)1 << tb->lg) * sizeof *tb->head);
    const int sh = 32 - tb->lg;
    for (int y = ny - 1; y >= 0; y--) {
        const uint32_t *g = tb->g + (size_t)y * W;
        int32_t *nxp = tb->next + (size_t)y * W;
        for (int x = nx - 1; x >= 0; x--) {
            const uint32_t b = (g[x] * 0x2C1B3C6Du) >> sh;
            nxp[x] = tb->head[b]; tb->head[b] = (int32_t)((size_t)y * W + x);
        }
    }
    return 1;
}
static int ibc_same(const lp_ctx *c, int sx, int sy, int bx, int by, int n) {
    for (int y = 0; y < n; y++)
        if (memcmp(c->cur + (size_t)(sy + y) * c->stride + (size_t)sx * 3, c->cur + (size_t)(by + y) * c->stride + (size_t)bx * 3, (size_t)n * 3)) return 0;
    return 1;
}
/* the n x n source at (sx,sy) is reconstructed before tile (x0,y0): fully above the tile row, or fully left of the tile
   and not below it. Same rule in parse_row (whole tiles and split quarters) */
static inline int ibc_causal(const lp_ctx *c, int sx, int sy, int bx, int by, int x0, int y0, int ys, int n) {
    return sx >= 0 && sx + n <= c->pw && sy >= ys && (sy + n <= y0 || (sx + n <= x0 && sy + n <= y0 + T)) &&
           sx - bx >= -8192 && sx - bx < 8192 && sy - by >= -8192 && sy - by < 8192;
}
/* exact causal copy of the n x n block (bx,by) of tile (x0,y0); vector (pdx,pdy) first (a repeated entry is cheap) */
static int ibc_find(const lp_ctx *c, int k, int bx, int by, int x0, int y0, int ys, int pdx, int pdy, int *dx, int *dy) {
    const int n = k ? 8 : 16, W = c->pw;
    const ib_tab *tb = &c->ibt[k];
    if ((pdx || pdy) && ibc_causal(c, bx + pdx, by + pdy, bx, by, x0, y0, ys, n) && ibc_same(c, bx + pdx, by + pdy, bx, by, n)) { *dx = pdx; *dy = pdy; return 2; }
    const uint32_t h = tb->g[(size_t)by * W + bx];
    int steps = 0, walk = 0;
    for (int32_t j = tb->head[(h * 0x2C1B3C6Du) >> (32 - tb->lg)]; j >= 0 && steps < IBC_STEPS && walk < 64 * IBC_STEPS; j = tb->next[j], walk++) {
        const int sx = j % W, sy = j / W;
        if (sy + n > y0 + T) break; /* raster order: nothing further is causal */
        if (tb->g[j] != h) continue;
        steps++;
        if (!ibc_causal(c, sx, sy, bx, by, x0, y0, ys, n)) continue;
        if (ibc_same(c, sx, sy, bx, by, n)) { *dx = sx - bx; *dy = sy - by; return 1; }
    }
    return 0;
}
/* ---------------- split tile (encoder): four 8x8 quarters, each with its own source, one 16x16 residual ---------------- */
#ifndef LP_SPLIT
#define LP_SPLIT 1 /* encoder: try split tiles (decoder always supports them) */
#endif
#ifndef SPLIT_MIN
#define SPLIT_MIN (12 * 128) /* only tiles whose best coding costs more are tried */
#endif
#ifndef SPLIT_LAMBDA
#define SPLIT_LAMBDA 24 /* SAD units per side byte when choosing a quarter's source */
#endif
#ifndef SPLIT_KEYQ
#define SPLIT_KEYQ 4 /* keyframes: exact in-frame quarters a split tile needs */
#endif
#ifndef SPLIT_STEP
#define SPLIT_STEP 4 /* quarter search: first diamond step (integer pixels) */
#endif
#ifndef SPLIT_IT
#define SPLIT_IT 8   /* quarter search: moves per step */
#endif
#define SPLIT_MARK 0x40 /* ckind / pkind flag: the tile was a split tile */
#define SPLIT_KIND 0x20 /* encoder-internal kind value */
typedef struct { lp_quarter q[4]; int res, cc, len; uint8_t e[HMAX]; } split_t;
#ifndef SPLIT_PAN
#define SPLIT_PAN 2 /* panel frames searched per quarter: the tile's best by integer SAD (0 = t-1 only) */
#endif
#ifndef SPLIT_PANBAR
#define SPLIT_PANBAR 16 /* a panel frame is searched per quarter only if its tile integer SAD < t-1's * SPLIT_PANBAR / 16 */
#endif
#ifndef SPLIT_PANSIDE
#define SPLIT_PANSIDE 3 /* side bytes charged to a panel quarter in the SAD choice */
#endif
typedef struct { int n, k[2], vx[2], vy[2]; } split_pan; /* panel frames (pan index) and their integer tile vectors */
static unsigned q_sad(const lp_ctx *c, int bx, int by, const uint8_t *p, size_t ps) {
    unsigned s = 0;
    for (int y = 0; y < 8; y++) {
        const uint8_t *a = c->cur + (size_t)(by + y) * c->stride + (size_t)bx * 3, *b = p + (size_t)y * ps;
        for (int i = 0; i < 24; i++) s += (unsigned)abs(a[i] - b[i]);
    }
    return s;
}
#if defined(__SSE2__)
static inline __m128i q_ld24(const uint8_t *p, __m128i *hi) { *hi = _mm_loadl_epi64((const __m128i *)(p + 16)); return _mm_loadu_si128((const __m128i *)p); }
/* bilinear of 8 bytes (16-bit lanes): (w00*a + w01*b + w10*c + w11*d + 8) >> 4 */
static inline __m128i q_bil(__m128i a, __m128i b, __m128i c_, __m128i d, __m128i W0, __m128i W1, __m128i W2, __m128i W3) {
    const __m128i z = _mm_setzero_si128();
    __m128i s = _mm_add_epi16(_mm_mullo_epi16(_mm_unpacklo_epi8(a, z), W0), _mm_mullo_epi16(_mm_unpacklo_epi8(b, z), W1));
    s = _mm_add_epi16(s, _mm_add_epi16(_mm_mullo_epi16(_mm_unpacklo_epi8(c_, z), W2), _mm_mullo_epi16(_mm_unpacklo_epi8(d, z), W3)));
    return _mm_srli_epi16(_mm_add_epi16(s, _mm_set1_epi16(8)), 4);
}
#endif
/* prediction of quarter q of tile (x0,y0) from t-1 at quarter-pel vector (px,py) into pred; returns its SAD.
   Without pred the SAD may stop early: any value >= bound means "not below bound" */
static unsigned q_mv(const lp_ctx *c, int x0, int y0, int q, int px, int py, uint8_t *pred, unsigned bound) {
    const int ox = (q & 1) * 8, oy = (q >> 1) * 8, ix = px >> 2, iy = py >> 2, fr = (px & 3) | (py & 3) << 2;
    if (ix < -128 || ix > 127 || iy < -128 || iy > 127) return UINT_MAX;
    const int X = x0 + ox + ix, Y = y0 + oy + iy;
#if defined(__SSE2__)
    if (!pred && X >= 0 && Y >= 0 && X + 8 + !!fr <= c->pw && Y + 8 + !!fr <= c->ph) {
        const uint8_t *cu = c->cur + (size_t)(y0 + oy) * c->stride + (size_t)(x0 + ox) * 3, *r = MREF(c) + (size_t)Y * c->stride + (size_t)X * 3;
        unsigned s = 0;
        if (!fr) {
            for (int y = 0; y < 8; y++, cu += c->stride, r += c->stride) {
                __m128i ah, bh; const __m128i a = q_ld24(cu, &ah), b = q_ld24(r, &bh);
                const __m128i d = _mm_add_epi64(_mm_sad_epu8(a, b), _mm_sad_epu8(ah, bh));
                s += (unsigned)_mm_cvtsi128_si32(d) + (unsigned)_mm_cvtsi128_si32(_mm_srli_si128(d, 8));
                if ((y & 1) && s >= bound) return s;
            }
            return s;
        }
        const int fx = fr & 3, fy = fr >> 2;
        const __m128i W0 = _mm_set1_epi16((short)((4 - fx) * (4 - fy))), W1 = _mm_set1_epi16((short)(fx * (4 - fy))),
                      W2 = _mm_set1_epi16((short)((4 - fx) * fy)), W3 = _mm_set1_epi16((short)(fx * fy));
        for (int y = 0; y < 8; y++, cu += c->stride, r += c->stride) {
            const uint8_t *r1 = r + c->stride;
            __m128i a0h, b0h, a1h, b1h, ch;
            const __m128i a0 = q_ld24(r, &a0h), b0 = q_ld24(r + 3, &b0h), a1 = q_ld24(r1, &a1h), b1 = q_ld24(r1 + 3, &b1h), cv = q_ld24(cu, &ch);
            const __m128i lo = q_bil(a0, b0, a1, b1, W0, W1, W2, W3), mi = q_bil(_mm_srli_si128(a0, 8), _mm_srli_si128(b0, 8), _mm_srli_si128(a1, 8), _mm_srli_si128(b1, 8), W0, W1, W2, W3),
                          hi = q_bil(a0h, b0h, a1h, b1h, W0, W1, W2, W3);
            const __m128i p0 = _mm_packus_epi16(lo, mi), p1 = _mm_packus_epi16(hi, hi);
            const __m128i d = _mm_add_epi64(_mm_sad_epu8(p0, cv), _mm_and_si128(_mm_sad_epu8(p1, ch), _mm_set_epi32(0, 0, 0, -1)));
            s += (unsigned)_mm_cvtsi128_si32(d) + (unsigned)_mm_cvtsi128_si32(_mm_srli_si128(d, 8));
            if ((y & 1) && s >= bound) return s;
        }
        return s;
    }
#endif
    if (!fr && X >= 0 && Y >= 0 && X + 8 <= c->pw && Y + 8 <= c->ph) {
        const uint8_t *r = MREF(c) + (size_t)Y * c->stride + (size_t)X * 3;
        if (pred) for (int y = 0; y < 8; y++) memcpy(pred + (oy + y) * TROW + ox * 3, r + (size_t)y * c->stride, 24);
        return q_sad(c, x0 + ox, y0 + oy, r, c->stride);
    }
    if (fr && X >= 0 && Y >= 0 && X + 9 <= c->pw && Y + 9 <= c->ph) { /* bilinear on the quarter only: same arithmetic as fetch_sub */
        const int fx = fr & 3, fy = fr >> 2, w00 = (4 - fx) * (4 - fy), w01 = fx * (4 - fy), w10 = (4 - fx) * fy, w11 = fx * fy;
        uint8_t q8[8 * 24];
        for (int y = 0; y < 8; y++) {
            const uint8_t *r0 = MREF(c) + (size_t)(Y + y) * c->stride + (size_t)X * 3, *r1 = r0 + c->stride;
            for (int i = 0; i < 24; i++) q8[y * 24 + i] = (uint8_t)((w00 * r0[i] + w01 * r0[i + 3] + w10 * r1[i] + w11 * r1[i + 3] + 8) >> 4);
        }
        if (pred) for (int y = 0; y < 8; y++) memcpy(pred + (oy + y) * TROW + ox * 3, q8 + y * 24, 24);
        return q_sad(c, x0 + ox, y0 + oy, q8, 24);
    }
    uint8_t tmp[T * TROW];
    if (fr) fetch_sub(c, x0 + ix, y0 + iy, fr, tmp); else fetch(c, x0 + ix, y0 + iy, tmp);
    if (pred) for (int y = 0; y < 8; y++) memcpy(pred + (oy + y) * TROW + ox * 3, tmp + (oy + y) * TROW + ox * 3, 24);
    return q_sad(c, x0 + ox, y0 + oy, tmp + oy * TROW + ox * 3, TROW);
}
/* best t-1 vector for quarter q (quarter-pel units): seeds, integer diamond, then half / quarter-pel rings */
static unsigned q_search(const lp_ctx *c, int x0, int y0, int q, const int *sx, const int *sy, int ns, int *bx, int *by) {
    static const int dd[8][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}, {1, 1}, {-1, -1}, {1, -1}, {-1, 1}};
    unsigned bs = UINT_MAX; int x = 0, y = 0;
    for (int i = 0; i < ns; i++) { const unsigned s1 = q_mv(c, x0, y0, q, 4 * sx[i], 4 * sy[i], NULL, bs); if (s1 < bs) { bs = s1; x = sx[i]; y = sy[i]; } }
    for (int step = SPLIT_STEP; step >= 1 && bs; step >>= 1)
        for (int moved = 1, it = 0; moved && it < SPLIT_IT; it++) {
            moved = 0; const int ox = x, oy = y;
            for (int k = 0; k < 8; k++) { const unsigned s1 = q_mv(c, x0, y0, q, 4 * (ox + dd[k][0] * step), 4 * (oy + dd[k][1] * step), NULL, bs);
                if (s1 < bs) { bs = s1; x = ox + dd[k][0] * step; y = oy + dd[k][1] * step; moved = 1; } }
        }
    int rx = 4 * x, ry = 4 * y;
    for (int step = 2; step >= 1 && bs; step--) {
        const int ox = rx, oy = ry;
        for (int k = 0; k < 8; k++) { const unsigned s1 = q_mv(c, x0, y0, q, ox + dd[k][0] * step, oy + dd[k][1] * step, NULL, bs);
            if (s1 < bs) { bs = s1; rx = ox + dd[k][0] * step; ry = oy + dd[k][1] * step; } }
    }
    *bx = rx; *by = ry;
    return bs;
}
/* cost one composite of quarter sources: header (same-compressed), prediction, exact or residual cost; on a win fill sp */
static int split_eval(lp_ctx *c, int key, int x0, int y0, const lp_quarter *QQ, const unsigned *qs, int try_cc0, int try_cc1,
                      const vlist *vl, int *best, split_t *sp, uint8_t res[3][TP]) {
    uint8_t pred[T * TROW], raw[3][TP], tres[3][TP];
    split_t s = {0};
    unsigned tot = 0; int nexact = 0;
    for (int q = 0; q < 4; q++) {
        const int ox = (q & 1) * 8, oy = (q >> 1) * 8, bx = x0 + ox, by = y0 + oy;
        lp_quarter Q = QQ[q];
        if (Q.type == Q_ZERO) for (int y = oy; y < oy + 8; y++) memset(pred + y * TROW + ox * 3, 0, 24);
        else if (Q.type == Q_IBC) {
            const uint8_t *sp_ = c->cur + (size_t)(by + Q.dy) * c->stride + (size_t)(bx + Q.dx) * 3;
            for (int y = 0; y < 8; y++) memcpy(pred + (oy + y) * TROW + ox * 3, sp_ + (size_t)y * c->stride, 24);
        } else { tl_mref = Q.ref ? c->pan[Q.ref - 1] : NULL; q_mv(c, x0, y0, q, 4 * Q.dx + (Q.fr & 3), 4 * Q.dy + (Q.fr >> 2), pred, UINT_MAX); tl_mref = NULL; }
        if (key && Q.type == Q_ZERO) Q.type = Q_COLOC; /* the bitstream's type 3: zero on keyframes */
        s.q[q] = Q; tot += qs[q]; nexact += qs[q] == 0;
    }
    /* header: identical consecutive quarter sources are sent as "same" */
    int len = 2, same = 0;
    for (int q = 0; q < 4; q++) {
        const lp_quarter *Q = &s.q[q];
        int t_ = Q->type;
        if (q && Q->type == s.q[q - 1].type && Q->dx == s.q[q - 1].dx && Q->dy == s.q[q - 1].dy && Q->fr == s.q[q - 1].fr && Q->ref == s.q[q - 1].ref) { t_ = Q_SAME; same++; }
        s.e[1] |= (uint8_t)(t_ << (2 * q));
        if (t_ == Q_MV) { s.e[len++] = (uint8_t)(Q->fr | Q->ref << 4); s.e[len++] = (uint8_t)(int8_t)Q->dx; s.e[len++] = (uint8_t)(int8_t)Q->dy; }
        else if (t_ == Q_IBC) {
            const uint32_t v = (uint32_t)(Q->dx & 0x3FFF) << 14 | (uint32_t)(Q->dy & 0x3FFF);
            s.e[len++] = (uint8_t)(v >> 24); s.e[len++] = (uint8_t)(v >> 16); s.e[len++] = (uint8_t)(v >> 8); s.e[len++] = (uint8_t)v;
        }
    }
    if (same == 3) return 0; /* one source for the whole tile: the tile modes cover it */
    if (key && nexact < SPLIT_KEYQ) return 0; /* keyframe: only all-copy tiles (a zero-predicted quarter costs more than its estimate) */
    s.len = len;
    s.e[0] = SPLIT_HDR << 4;
    const int hc = vl ? hdr_vcost(vl, s.e, len) : len * 128; /* header cost with the slice's vector list (indexed form) */
    if (tot == 0) { /* exact composite: no residual */
        if (hc >= *best) return 0;
        s.e[0] = SPLIT_HDR << 4; *sp = s; *best = hc; return 1;
    }
    mc_residual(c, x0, y0, pred, raw);
    int got = 0;
    for (int cc = 0; cc <= 1; cc++) {
        if (!(cc ? try_cc1 : try_cc0)) continue;
        const int cost = eval_bounded(c, raw, 0, cc, tres, hc, *best);
        if (cost < *best) { *best = cost; s.res = 1; s.cc = cc; memcpy(res, tres, sizeof tres); got = 1; }
    }
    if (!got) return 0;
    s.e[0] = (uint8_t)(SPLIT_HDR << 4 | 1 | s.cc << 1); *sp = s;
    return 1;
}
#ifndef LP_MASK
#define LP_MASK 1 /* encoder: try mask splits (two sources, 4x4-block mask; decoder always supports them) */
#endif
#ifndef MASK_PAIRS
#define MASK_PAIRS 2 /* source pairs costed exactly per tile (best by SAD + lambda x side bytes) */
#endif
#ifndef MASK_NBR
#define MASK_NBR 1 /* add the global and left/above tile vectors as mask sources */
#endif
#if LP_MASK
static inline int mq_len(const lp_quarter *Q) { return Q->type == Q_MV ? 3 : 0; }
/* cost one mask split: pred from sources a / b per 4x4 block (mask bit = a), header, residual; on a win fill sp */
static int mask_eval(lp_ctx *c, int x0, int y0, lp_quarter qa, lp_quarter qb, const uint8_t *pa, const uint8_t *pb, unsigned m,
                     unsigned sad, int try_cc0, int try_cc1, const vlist *vl, int *best, split_t *sp, uint8_t res[3][TP]) {
    if (!(m & 1)) { const lp_quarter t_ = qa; qa = qb; qb = t_; const uint8_t *tp = pa; pa = pb; pb = tp; m ^= 0xFFFF; } /* canonical */
    if (m == 0xFFFF) return 0;
    uint8_t pred[T * TROW], raw[3][TP], tres[3][TP];
    for (int y = 0; y < T; y++) for (int bx = 0; bx < 4; bx++)
        memcpy(pred + y * TROW + bx * 12, (m >> ((y >> 2) * 4 + bx) & 1 ? pa : pb) + y * TROW + bx * 12, 12);
    split_t s = {0};
    s.q[0] = qa; s.q[1] = qb; s.q[2] = qa; s.q[3] = qb;
    int len = 2;
    s.e[1] = (uint8_t)(Q_SAME | qa.type << 2 | qb.type << 4 | Q_SAME << 6);
    for (int i = 0; i < 2; i++) { const lp_quarter *Q = i ? &qb : &qa;
        if (Q->type == Q_MV) { s.e[len++] = (uint8_t)(Q->fr | Q->ref << 4); s.e[len++] = (uint8_t)(int8_t)Q->dx; s.e[len++] = (uint8_t)(int8_t)Q->dy; } }
    s.e[len++] = (uint8_t)m; s.e[len++] = (uint8_t)(m >> 8);
    s.len = len; s.e[0] = SPLIT_HDR << 4;
    const int hc = vl ? hdr_vcost(vl, s.e, len) : len * 128;
    if (sad == 0) { if (hc >= *best) return 0; *sp = s; *best = hc; return 1; }
    mc_residual(c, x0, y0, pred, raw);
    int got = 0;
    for (int cc = 0; cc <= 1; cc++) {
        if (!(cc ? try_cc1 : try_cc0)) continue;
        const int cost = eval_bounded(c, raw, 0, cc, tres, hc, *best);
        if (cost < *best) { *best = cost; s.res = 1; s.cc = cc; memcpy(res, tres, sizeof tres); got = 1; }
    }
    if (!got) return 0;
    s.e[0] = (uint8_t)(SPLIT_HDR << 4 | 1 | s.cc << 1); *sp = s;
    return 1;
}
/* mask split search: candidate sources = the quarter sources split_try found (t-1 and panel), the tile vector, zero
   and (MASK_NBR) the four neighbour vectors split_try seeds from; per pair the best mask by 4x4-block SAD, the MASK_PAIRS best pairs costed exactly */
static int mask_try(lp_ctx *c, int x0, int y0, const lp_quarter *A, const lp_quarter *B, int tvx, int tvy,
                    const int *cx, const int *cy, int try_cc0, int try_cc1, const vlist *vl, int *best, split_t *sp, uint8_t res[3][TP]) {
    enum { NC = 14 };
    lp_quarter cd[NC]; int nc = 0;
    const lp_quarter tv = (tvx | tvy) ? (lp_quarter){(int16_t)tvx, (int16_t)tvy, Q_MV, 0, 0} : (lp_quarter){0, 0, Q_COLOC, 0, 0};
    const lp_quarter z = {0, 0, Q_COLOC, 0, 0};
    lp_quarter nb[4];
    for (int i = 0; i < 4; i++) nb[i] = (lp_quarter){(int16_t)cx[i], (int16_t)cy[i], (cx[i] | cy[i]) ? Q_MV : Q_COLOC, 0, 0};
    const lp_quarter *src[14] = {&A[0], &A[1], &A[2], &A[3], &B[0], &B[1], &B[2], &B[3], &tv, &z, &nb[0], &nb[1], &nb[2], &nb[3]};
    for (int i = 0; i < (MASK_NBR ? 14 : 10) && nc < NC; i++) {
        lp_quarter Q = *src[i];
        if (Q.type != Q_MV && Q.type != Q_COLOC) continue;
        if (Q.dx < -128 || Q.dx > 127 || Q.dy < -128 || Q.dy > 127) continue; /* vectors are coded as int8 (tile vectors can exceed it) */
        if (Q.type == Q_MV && !Q.dx && !Q.dy && !Q.fr && !Q.ref) Q.type = Q_COLOC;
        if (Q.type == Q_COLOC) { Q.dx = Q.dy = 0; Q.fr = Q.ref = 0; }
        int dup = 0; for (int j = 0; j < nc; j++) dup |= cd[j].type == Q.type && cd[j].dx == Q.dx && cd[j].dy == Q.dy && cd[j].fr == Q.fr && cd[j].ref == Q.ref;
        if (!dup) cd[nc++] = Q;
    }
    if (nc < 2) return 0;
    static _Thread_local uint8_t pv[NC][T * TROW];
    unsigned bs[NC][16];
    for (int i = 0; i < nc; i++) {
        if (cd[i].ref) tl_mref = c->pan[cd[i].ref - 1];
        if (cd[i].fr) fetch_sub(c, x0 + cd[i].dx, y0 + cd[i].dy, cd[i].fr, pv[i]); else fetch(c, x0 + cd[i].dx, y0 + cd[i].dy, pv[i]);
        tl_mref = NULL;
        for (int b = 0; b < 16; b++) {
            const int by = (b >> 2) * 4, bx = (b & 3) * 12; unsigned v = 0;
            for (int y = by; y < by + 4; y++) {
                const uint8_t *a = c->cur + (size_t)(y0 + y) * c->stride + (size_t)x0 * 3 + bx, *p = pv[i] + y * TROW + bx;
                for (int k = 0; k < 12; k++) v += (unsigned)abs(a[k] - p[k]);
            }
            bs[i][b] = v;
        }
    }
    long ps[MASK_PAIRS]; int pa[MASK_PAIRS], pb[MASK_PAIRS]; unsigned pm[MASK_PAIRS], psad[MASK_PAIRS]; int np = 0;
    for (int a = 0; a < nc; a++) for (int b = a + 1; b < nc; b++) {
        unsigned m = 0, sd = 0;
        for (int k = 0; k < 16; k++) { if (bs[a][k] <= bs[b][k]) { m |= 1u << k; sd += bs[a][k]; } else sd += bs[b][k]; }
        if (m == 0 || m == 0xFFFF) continue;
        const long sc = (long)sd + (long)SPLIT_LAMBDA * (4 + mq_len(&cd[a]) + mq_len(&cd[b]));
        int pos = np < MASK_PAIRS ? np++ : MASK_PAIRS;
        if (pos == MASK_PAIRS) { if (sc >= ps[MASK_PAIRS - 1]) continue; pos = MASK_PAIRS - 1; }
        while (pos > 0 && ps[pos - 1] > sc) { ps[pos] = ps[pos - 1]; pa[pos] = pa[pos - 1]; pb[pos] = pb[pos - 1]; pm[pos] = pm[pos - 1]; psad[pos] = psad[pos - 1]; pos--; }
        ps[pos] = sc; pa[pos] = a; pb[pos] = b; pm[pos] = m; psad[pos] = sd;
    }
    int got = 0;
    for (int i = 0; i < np; i++)
        got |= mask_eval(c, x0, y0, cd[pa[i]], cd[pb[i]], pv[pa[i]], pv[pb[i]], pm[i], psad[i], try_cc0, try_cc1, vl, best, sp, res);
    return got;
}
#endif
/* try tile (x0,y0) as a split tile; on success (cost below *best) fill sp, res and *best. Per quarter the source with the
   lowest SAD + lambda * side bytes; with panel frames, the composite without them is costed too (a panel quarter that
   wins on SAD can lose once the residual is coded) */
static int split_try(lp_ctx *c, int key, int x0, int y0, int ys, const int *cx, const int *cy, int tvx, int tvy,
                     int try_cc0, int try_cc1, const split_pan *pp, const vlist *vl, int *best, split_t *sp, uint8_t res[3][TP]) {
    lp_quarter A[4], B[4]; unsigned qa[4], qb[4];
    int pdx = 0, pdy = 0, npan = 0;
    for (int q = 0; q < 4; q++) {
        const int ox = (q & 1) * 8, oy = (q >> 1) * 8, bx = x0 + ox, by = y0 + oy;
        int dx, dy, vx, vy;
        long sc = LONG_MAX; lp_quarter Q = {0, 0, Q_ZERO, 0, 0}; unsigned qs = 1;
        if (c->ib_on && c->ibt[1].g && ibc_find(c, 1, bx, by, x0, y0, IBC_XSLICE ? 0 : ys, pdx, pdy, &dx, &dy)) {
            sc = SPLIT_LAMBDA * 4; Q = (lp_quarter){(int16_t)dx, (int16_t)dy, Q_IBC, 0, 0}; qs = 0;
        }
        if (!key && sc > 0) {
            int sx[7] = {0, tvx, cx[0], cx[1], cx[2], cx[3], 0}, sy[7] = {0, tvy, cy[0], cy[1], cy[2], cy[3], 0};
            if (q && A[q - 1].type == Q_MV) { sx[6] = A[q - 1].dx; sy[6] = A[q - 1].dy; }
            const unsigned ms = q_search(c, x0, y0, q, sx, sy, 7, &vx, &vy);
            const int side = (vx | vy) ? 3 : 0;
            if (ms != UINT_MAX && (long)ms + SPLIT_LAMBDA * side < sc) {
                sc = (long)ms + SPLIT_LAMBDA * side; qs = ms;
                Q = side ? (lp_quarter){(int16_t)(vx >> 2), (int16_t)(vy >> 2), Q_MV, 0, (uint8_t)((vx & 3) | (vy & 3) << 2)} : (lp_quarter){0, 0, Q_COLOC, 0, 0};
            }
        }
        A[q] = Q; qa[q] = qs;
        if (Q.type == Q_IBC) { pdx = Q.dx; pdy = Q.dy; }
        for (int j = 0; !key && pp && j < pp->n && sc > 0; j++) { /* panel frames: same 3 B, the reference rides in the high nibble */
            const int k = pp->k[j];
            int px_[3] = {pp->vx[j], 0, 0}, py_[3] = {pp->vy[j], 0, 0}, np_ = 2;
            if (q && B[q - 1].type == Q_MV && B[q - 1].ref == k + 1) { px_[np_] = B[q - 1].dx; py_[np_] = B[q - 1].dy; np_++; }
            tl_mref = c->pan[k];
            const unsigned ps = q_search(c, x0, y0, q, px_, py_, np_, &vx, &vy);
            tl_mref = NULL;
            if (ps != UINT_MAX && (long)ps + SPLIT_LAMBDA * SPLIT_PANSIDE < sc) {
                sc = (long)ps + SPLIT_LAMBDA * SPLIT_PANSIDE; qs = ps;
                Q = (lp_quarter){(int16_t)(vx >> 2), (int16_t)(vy >> 2), Q_MV, (uint8_t)(k + 1), (uint8_t)((vx & 3) | (vy & 3) << 2)};
            }
        }
        B[q] = Q; qb[q] = qs; npan += Q.ref != 0;
    }
    int got = split_eval(c, key, x0, y0, A, qa, try_cc0, try_cc1, vl, best, sp, res);
    if (npan) got |= split_eval(c, key, x0, y0, B, qb, try_cc0, try_cc1, vl, best, sp, res);
#if LP_MASK
    if (!key) got |= mask_try(c, x0, y0, A, B, tvx, tvy, cx, cy, try_cc0, try_cc1, vl, best, sp, res);
#endif
    return got;
}
#ifdef LP_RTPROBE /* analysis only (1 encoder thread): rectangular partitions of a 16x16 inter tile, each part with its own
                       t-1 vector (bilinear quarter-pel). Shapes: H 2x16x8, V 2x8x16, Q 4x8x8 (control: this probe's search),
                       SH 4x16x4, SV 4x4x16. H / V / Q map onto split quarters and are costed exactly by split_eval (header
                       coding included); SH / SV need new syntax: residual exact, header 2 B + per new vector 1 B or 3 B. */
#include <stdio.h>
enum { RT_H, RT_V, RT_Q, RT_SH, RT_SV, RT_H4, RT_H12, RT_V4, RT_V12, RT_N };
static const char *rt_name[RT_N] = {"H 16x8", "V 8x16", "Q 8x8", "SH 16x4", "SV 4x16", "H 4|12", "H 12|4", "V 4|12", "V 12|4"};
static double g_rt_n, g_rt_base, g_rt_w[RT_N][2], g_rt_g[RT_N][2], g_rt_uw[4], g_rt_ug[4], g_rt_cur_split;
static void rt_rect(int p, int i, int *rx, int *ry, int *rw, int *rh) {
    switch (p) {
    case RT_H: *rx = 0; *ry = 8 * i; *rw = 16; *rh = 8; break;
    case RT_V: *rx = 8 * i; *ry = 0; *rw = 8; *rh = 16; break;
    case RT_Q: *rx = 8 * (i & 1); *ry = 8 * (i >> 1); *rw = 8; *rh = 8; break;
    case RT_SH: *rx = 0; *ry = 4 * i; *rw = 16; *rh = 4; break;
    case RT_SV: *rx = 4 * i; *ry = 0; *rw = 4; *rh = 16; break;
    default: { const int cut = p == RT_H4 || p == RT_V4 ? 4 : 12, a = i ? cut : 0, l = i ? 16 - cut : cut;
        if (p == RT_H4 || p == RT_H12) { *rx = 0; *ry = a; *rw = 16; *rh = l; } else { *rx = a; *ry = 0; *rw = l; *rh = 16; } }
    }
}
/* SAD of rect (rx,ry,rw,rh) of tile (x0,y0) predicted from t-1 at quarter-pel (px,py), bilinear; the prediction in tmp */
static unsigned rt_sad(const lp_ctx *c, int x0, int y0, int rx, int ry, int rw, int rh, int px, int py, uint8_t *tmp) {
    const int ix = px >> 2, iy = py >> 2, fr = (px & 3) | (py & 3) << 2;
    if (ix < -127 || ix > 127 || iy < -127 || iy > 127) return UINT_MAX;
    if (fr) fetch_sub(c, x0 + ix, y0 + iy, fr, tmp); else fetch(c, x0 + ix, y0 + iy, tmp);
    unsigned s = 0;
    for (int y = ry; y < ry + rh; y++) {
        const uint8_t *a = c->cur + (size_t)(y0 + y) * c->stride + (size_t)(x0 + rx) * 3, *b = tmp + y * TROW + rx * 3;
        for (int i = 0; i < rw * 3; i++) s += (unsigned)abs(a[i] - b[i]);
    }
    return s;
}
static unsigned rt_search(const lp_ctx *c, int x0, int y0, int rx, int ry, int rw, int rh, const int *sx, const int *sy, int ns, int *vx, int *vy, uint8_t *pred) {
    static const int dd[8][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}, {1, 1}, {-1, -1}, {1, -1}, {-1, 1}};
    uint8_t tmp[T * TROW];
    unsigned bs = UINT_MAX; int bx = 0, by = 0;
    for (int i = 0; i < ns; i++) { const int px = sx[i] & ~3, py = sy[i] & ~3; const unsigned s1 = rt_sad(c, x0, y0, rx, ry, rw, rh, px, py, tmp); if (s1 < bs) { bs = s1; bx = px; by = py; } }
    if (bs == UINT_MAX) return bs;
    for (int step = 8; step >= 1 && bs; step >>= 1)
        for (int moved = 1, it = 0; moved && it < 8; it++) {
            moved = 0; const int ox = bx, oy = by;
            for (int k = 0; k < 8; k++) { const unsigned s1 = rt_sad(c, x0, y0, rx, ry, rw, rh, ox + 4 * dd[k][0] * step, oy + 4 * dd[k][1] * step, tmp);
                if (s1 < bs) { bs = s1; bx = ox + 4 * dd[k][0] * step; by = oy + 4 * dd[k][1] * step; moved = 1; } }
        }
    for (int step = 2; step >= 1 && bs; step--) {
        const int ox = bx, oy = by;
        for (int k = 0; k < 8; k++) { const unsigned s1 = rt_sad(c, x0, y0, rx, ry, rw, rh, ox + dd[k][0] * step, oy + dd[k][1] * step, tmp);
            if (s1 < bs) { bs = s1; bx = ox + dd[k][0] * step; by = oy + dd[k][1] * step; } }
    }
    rt_sad(c, x0, y0, rx, ry, rw, rh, bx, by, tmp);
    for (int y = ry; y < ry + rh; y++) memcpy(pred + y * TROW + rx * 3, tmp + y * TROW + rx * 3, (size_t)rw * 3);
    *vx = bx; *vy = by;
    return bs;
}
static lp_quarter rt_q(int vx, int vy) {
    if (!(vx | vy)) return (lp_quarter){0, 0, Q_COLOC, 0, 0};
    return (lp_quarter){(int16_t)(vx >> 2), (int16_t)(vy >> 2), Q_MV, 0, (uint8_t)((vx & 3) | (vy & 3) << 2)};
}
static void rt_probe(lp_ctx *c, int x0, int y0, const int *cx, const int *cy, int tvx, int tvy, int bestcost, int was_split, const vlist *vl) {
    uint8_t pred[T * TROW];
    int cost[RT_N][2];
    g_rt_n++; g_rt_base += bestcost / 128.0; g_rt_cur_split += was_split;
    for (int p = 0; p < RT_N; p++) {
        const int np = p == RT_Q || p == RT_SH || p == RT_SV ? 4 : 2;
        int vx[4], vy[4];
        for (int i = 0; i < np; i++) {
            int rx, ry, rw, rh;
            rt_rect(p, i, &rx, &ry, &rw, &rh);
            int sx[8] = {0, tvx, 4 * cx[0], 4 * cx[1], 4 * cx[2], 4 * cx[3], i ? vx[i - 1] : 0, 0}, sy[8] = {0, tvy, 4 * cy[0], 4 * cy[1], 4 * cy[2], 4 * cy[3], i ? vy[i - 1] : 0, 0};
            if (rt_search(c, x0, y0, rx, ry, rw, rh, sx, sy, 7, &vx[i], &vy[i], pred) == UINT_MAX) { vx[i] = vy[i] = 0; rt_sad(c, x0, y0, rx, ry, rw, rh, 0, 0, pred); }
        }
        cost[p][0] = cost[p][1] = INT_MAX;
        if (p <= RT_Q) { /* exact: split syntax */
            lp_quarter Q[4]; unsigned qs[4];
            for (int q = 0; q < 4; q++) { const int i = p == RT_H ? q >> 1 : p == RT_V ? q & 1 : q; Q[q] = rt_q(vx[i], vy[i]); }
            for (int q = 0; q < 4; q++) qs[q] = q_mv(c, x0, y0, q, 4 * Q[q].dx + (Q[q].fr & 3), 4 * Q[q].dy + (Q[q].fr >> 2), NULL, UINT_MAX);
            int b = bestcost; split_t sp; uint8_t res[3][TP];
            if (split_eval(c, 0, x0, y0, Q, qs, 1, 1, vl, &b, &sp, res)) cost[p][0] = cost[p][1] = b;
        } else { /* strips: new syntax, header estimated */
            uint8_t raw[3][TP], res[3][TP];
            mc_residual(c, x0, y0, pred, raw);
            int rc = INT_MAX;
            for (int cc = 0; cc <= 1; cc++) { const int v = eval_bounded(c, raw, 0, cc, res, 0, INT_MAX); if (v < rc) rc = v; }
            int nv = 0;
            for (int i = 0; i < np; i++) nv += (vx[i] | vy[i]) && !(i && vx[i] == vx[i - 1] && vy[i] == vy[i - 1]);
            if (rc != INT_MAX) for (int k = 0; k < 2; k++) cost[p][k] = rc + 2 * 128 + nv * (k ? 3 : 1) * 128;
        }
        for (int k = 0; k < 2; k++) if (cost[p][k] < bestcost) { g_rt_w[p][k]++; g_rt_g[p][k] += (bestcost - cost[p][k]) / 128.0; }
    }
    /* unions: [0] H|V (existing syntax, search only), [1] all shapes at 1 B/vector, [2] all at 3 B/vector,
       [3] two-part shapes only (H, V, off-centre halves) at 3 B/vector */
    int u[4] = {bestcost, bestcost, bestcost, bestcost};
    for (int p = RT_H; p <= RT_V; p++) for (int k = 0; k < 4; k++) if (cost[p][0] < u[k]) u[k] = cost[p][0];
    for (int p = RT_Q; p < RT_N; p++) { if (cost[p][0] < u[1]) u[1] = cost[p][0]; if (cost[p][1] < u[2]) u[2] = cost[p][1]; if (p >= RT_H4 && cost[p][1] < u[3]) u[3] = cost[p][1]; }
    for (int k = 0; k < 4; k++) if (u[k] < bestcost) { g_rt_uw[k]++; g_rt_ug[k] += (bestcost - u[k]) / 128.0; }
}
void rt_report(void) {
    fprintf(stderr, "RT tiles %.0f (already split %.0f) cost %.0fB\n", g_rt_n, g_rt_cur_split, g_rt_base);
    for (int p = 0; p < RT_N; p++)
        fprintf(stderr, "RT %-8s win %.0f gain %.0fB%s", rt_name[p], g_rt_w[p][0], g_rt_g[p][0], p >= RT_SH ? "" : " (exact)\n"),
        p >= RT_SH ? fprintf(stderr, " (1B/vec) | win %.0f gain %.0fB (3B/vec)\n", g_rt_w[p][1], g_rt_g[p][1]) : 0;
    fprintf(stderr, "RT union H|V win %.0f gain %.0fB | all 1B win %.0f gain %.0fB | all 3B win %.0f gain %.0fB | 2-part 3B win %.0f gain %.0fB\n",
            g_rt_uw[0], g_rt_ug[0], g_rt_uw[1], g_rt_ug[1], g_rt_uw[2], g_rt_ug[2], g_rt_uw[3], g_rt_ug[3]);
}
#ifdef LP_SHPROBE /* analysis only: two-source shape families vs a per-pixel oracle. Per split-candidate tile: up to 8
                     distinct t-1 vectors (from per-part searches), every pair, every mask of each family picked by
                     SAD + SPLIT_LAMBDA x side bytes, then the family's best pair/mask costed exactly (residual exact,
                     header estimated: 2 B + 3 B per nonzero vector + shape id bits). Families:
                     R rect cuts (6), L corner quarters + centre 8x8 (5), W wedges (8 angles x 7 offsets, pixel exact),
                     G free 4x4-grid mask (16 bits), O per-pixel oracle (no mask cost: the ceiling of any 2-part shape) */
enum { SF_R, SF_L, SF_W, SF_G, SF_O, SF_N };
static const char *sf_name[SF_N] = {"rect", "corner", "wedge", "grid4", "oracle"};
static const int sf_bits[SF_N] = {3, 3, 6, 16, 0};
#define SH_MAXM 80
static uint8_t sh_m[SH_MAXM][256]; static int sh_fam[SH_MAXM], sh_nm;
static double g_sh_w[SF_N + 1], g_sh_g[SF_N + 1], g_sh_mw[SH_MAXM + 1], g_sh_mg[SH_MAXM + 1];
static void sh_init(void) {
    if (sh_nm) return;
    uint8_t m[256];
    for (int f = 0; f < 3; f++) {
        int n = f == SF_R ? 6 : f == SF_L ? 5 : 56;
        for (int k = 0; k < n; k++) {
            for (int y = 0; y < 16; y++) for (int x = 0; x < 16; x++) {
                int v;
                if (f == SF_R) { const int cut = 4 * (k % 3 + 1); v = k < 3 ? y < cut : x < cut; }
                else if (f == SF_L) v = k < 4 ? ((x >> 3) == (k & 1) && (y >> 3) == (k >> 1)) : (x >= 4 && x < 12 && y >= 4 && y < 12);
                else { const double th = (k / 7) * M_PI / 8, d = 2.0 * (k % 7 - 3);
                       v = (x + 0.5 - 8) * cos(th) + (y + 0.5 - 8) * sin(th) < d; }
                m[y * 16 + x] = (uint8_t)v;
            }
            int cnt = 0; for (int i = 0; i < 256; i++) cnt += m[i];
            if (cnt == 0 || cnt == 256) continue;
            int dup = 0;
            for (int j = 0; j < sh_nm && !dup; j++) { int same = 1, inv = 1; for (int i = 0; i < 256; i++) { same &= sh_m[j][i] == m[i]; inv &= sh_m[j][i] != m[i]; } dup = same || inv; }
            if (dup || sh_nm == SH_MAXM) continue;
            memcpy(sh_m[sh_nm], m, 256); sh_fam[sh_nm++] = f;
        }
    }
}
static int sh_exact(const lp_ctx *c, int x0, int y0, const uint8_t *pa, const uint8_t *pb, const uint8_t *m) {
    uint8_t pred[T * TROW], raw[3][TP], res[3][TP];
    for (int y = 0; y < 16; y++) for (int x = 0; x < 16; x++) memcpy(pred + y * TROW + x * 3, (m[y * 16 + x] ? pa : pb) + y * TROW + x * 3, 3);
    mc_residual(c, x0, y0, pred, raw);
    int rc = INT_MAX;
    for (int cc = 0; cc <= 1; cc++) { const int v = eval_bounded(c, raw, 0, cc, res, 0, INT_MAX); if (v < rc) rc = v; }
    return rc;
}
static void sh_probe(lp_ctx *c, int x0, int y0, const int *cx, const int *cy, int tvx, int tvy, int bestcost) {
    static _Thread_local uint8_t pv[8][T * TROW];
    uint8_t tmp[T * TROW];
    int vx[8], vy[8], nv = 0;
    sh_init();
    g_rt_n++; g_rt_base += bestcost / 128.0;
    /* candidate vectors: per-part searches of halves, quarters and off-centre halves */
    static const int shapes[7] = {RT_H, RT_V, RT_Q, RT_H4, RT_H12, RT_V4, RT_V12};
    for (int si = 0; si < 7; si++) {
        const int p = shapes[si], np = p == RT_Q ? 4 : 2;
        for (int i = 0; i < np; i++) {
            int rx, ry, rw, rh, ax, ay;
            rt_rect(p, i, &rx, &ry, &rw, &rh);
            int sx[7] = {0, tvx, 4 * cx[0], 4 * cx[1], 4 * cx[2], 4 * cx[3], 0}, sy[7] = {0, tvy, 4 * cy[0], 4 * cy[1], 4 * cy[2], 4 * cy[3], 0};
            if (rt_search(c, x0, y0, rx, ry, rw, rh, sx, sy, 6, &ax, &ay, tmp) == UINT_MAX) continue;
            int dup = 0; for (int j = 0; j < nv; j++) dup |= vx[j] == ax && vy[j] == ay;
            if (!dup && nv < 8) { vx[nv] = ax; vy[nv] = ay; nv++; }
        }
    }
    if (nv < 2) return;
    unsigned e[8][256];
    for (int v = 0; v < nv; v++) {
        const int ix = vx[v] >> 2, iy = vy[v] >> 2, fr = (vx[v] & 3) | (vy[v] & 3) << 2;
        if (fr) fetch_sub(c, x0 + ix, y0 + iy, fr, pv[v]); else fetch(c, x0 + ix, y0 + iy, pv[v]);
        for (int y = 0; y < 16; y++) for (int x = 0; x < 16; x++) {
            const uint8_t *a = c->cur + (size_t)(y0 + y) * c->stride + (size_t)(x0 + x) * 3, *b = pv[v] + y * TROW + x * 3;
            e[v][y * 16 + x] = (unsigned)(abs(a[0] - b[0]) + abs(a[1] - b[1]) + abs(a[2] - b[2]));
        }
    }
    /* per family: best (pair, mask, orientation) by SAD + lambda x side */
    long bsc[SF_N]; int bA[SF_N], bB[SF_N], bmi[SF_N]; uint8_t bm[SF_N][256];
    for (int f = 0; f < SF_N; f++) { bsc[f] = LONG_MAX; bmi[f] = -1; }
    for (int a = 0; a < nv; a++) for (int b = a + 1; b < nv; b++) {
        const int side = 2 + 3 * (!!(vx[a] | vy[a]) + !!(vx[b] | vy[b]));
        long sA = 0, sB = 0; for (int i = 0; i < 256; i++) { sA += e[a][i]; sB += e[b][i]; }
        for (int mi = 0; mi < sh_nm; mi++) {
            long sd = 0; const uint8_t *m = sh_m[mi];
            for (int i = 0; i < 256; i++) if (m[i]) sd += (long)e[a][i] - (long)e[b][i];
            const int f = sh_fam[mi]; const long pen = (long)SPLIT_LAMBDA * side + SPLIT_LAMBDA * sf_bits[f] / 8;
            for (int o = 0; o < 2; o++) { const long sc = (o ? sA - sd : sB + sd) + pen; /* o=0: m -> a; o=1: m -> b */
                if (sc < bsc[f]) { bsc[f] = sc; bA[f] = o ? b : a; bB[f] = o ? a : b; bmi[f] = mi; memcpy(bm[f], m, 256); } }
        }
        long sg = 0, so = 0; uint8_t mg[256], mo[256];
        for (int by = 0; by < 4; by++) for (int bx = 0; bx < 4; bx++) {
            long da = 0, db = 0;
            for (int y = 4 * by; y < 4 * by + 4; y++) for (int x = 4 * bx; x < 4 * bx + 4; x++) { da += e[a][y * 16 + x]; db += e[b][y * 16 + x]; }
            const int ua = da <= db; sg += ua ? da : db;
            for (int y = 4 * by; y < 4 * by + 4; y++) for (int x = 4 * bx; x < 4 * bx + 4; x++) mg[y * 16 + x] = (uint8_t)ua;
        }
        for (int i = 0; i < 256; i++) { mo[i] = e[a][i] <= e[b][i]; so += mo[i] ? e[a][i] : e[b][i]; }
        sg += (long)SPLIT_LAMBDA * side + SPLIT_LAMBDA * 2; so += (long)SPLIT_LAMBDA * side;
        if (sg < bsc[SF_G]) { bsc[SF_G] = sg; bA[SF_G] = a; bB[SF_G] = b; memcpy(bm[SF_G], mg, 256); }
        if (so < bsc[SF_O]) { bsc[SF_O] = so; bA[SF_O] = a; bB[SF_O] = b; memcpy(bm[SF_O], mo, 256); }
    }
    int u = bestcost, uf = -1;
    for (int f = 0; f < SF_N; f++) {
        if (bsc[f] == LONG_MAX) continue;
        const int side = 2 + 3 * (!!(vx[bA[f]] | vy[bA[f]]) + !!(vx[bB[f]] | vy[bB[f]]));
        const int rc = sh_exact(c, x0, y0, pv[bA[f]], pv[bB[f]], bm[f]);
        if (rc == INT_MAX) continue;
        const int cost = rc + side * 128 + sf_bits[f] * 16;
        if (cost < bestcost) { g_sh_w[f]++; g_sh_g[f] += (bestcost - cost) / 128.0; }
        if (f != SF_O && cost < u) { u = cost; uf = f; }
    }
    if (uf >= 0) { g_sh_w[SF_N]++; g_sh_g[SF_N] += (bestcost - u) / 128.0;
        const int id = uf == SF_G ? SH_MAXM : bmi[uf]; g_sh_mw[id]++; g_sh_mg[id] += (bestcost - u) / 128.0; }
}
void sh_report(void) {
    if (!g_rt_n) return;
    fprintf(stderr, "SH tiles %.0f cost %.0fB masks %d\n", g_rt_n, g_rt_base, sh_nm);
    for (int f = 0; f < SF_N; f++) fprintf(stderr, "SH fam %-6s win %.0f gain %.0fB\n", sf_name[f], g_sh_w[f], g_sh_g[f]);
    fprintf(stderr, "SH union(R,L,W,G) win %.0f gain %.0fB\n", g_sh_w[SF_N], g_sh_g[SF_N]);
    for (int i = 0; i <= SH_MAXM; i++) if (g_sh_mw[i]) {
        if (i == SH_MAXM) { fprintf(stderr, "SHM grid4 - win %.0f gain %.0fB\n", g_sh_mw[i], g_sh_mg[i]); continue; }
        char bits[65]; for (int j = 0; j < 64; j++) bits[j] = sh_m[i][(j / 8) * 32 + (j % 8) * 2] ? '#' : '.'; bits[64] = 0;
        fprintf(stderr, "SHM %s %d win %.0f gain %.0fB %s\n", sf_name[sh_fam[i]], i, g_sh_mw[i], g_sh_mg[i], bits);
    }
}
#endif
#endif
#ifndef LP_MREF
#define LP_MREF 1 /* encoder: search the multi-reference panel (decoder always supports it) */
#endif
#ifndef MREF_TOP
#define MREF_TOP 3
#endif
#ifndef MREF_NBW
#define MREF_NBW 1 /* neighbour window: their frame +-MREF_NBW */
#endif
/* MREF_TOP: panel frames searched per tile by quick score, plus the neighbours' frames +-1 */
#ifndef MREF_SUBGATE
#define MREF_SUBGATE 8 /* quarter-pel search of a panel frame only if its integer cost is within best + best/8 */
#endif
#ifndef MREF_QPOS
#define MREF_QPOS 4 /* quick score positions per panel frame: current vector, scaled, zero, scaled G0 */
#endif
#ifndef MREF_BAR
#define MREF_BAR 16 /* phase 2 only if the panel frame's integer SAD < t-1's * MREF_BAR / 16 (fast presets: 12) */
#endif
#ifndef MREF_ONECC
#define MREF_ONECC 1 /* 1: cost only the cross-channel variant the t-1 choice used */
#endif
#ifndef MREF_FILT
#define MREF_FILT 2 /* panel quarter-pel filters: 2 = both (per LP_QFILT), 0 = bilinear only, 1 = bicubic only */
#endif
#ifndef MREF_START
#define MREF_START 2 /* gate after a keyframe: 2 = live, sleeps after MREF_PATIENCE judged frames that do not pay; 0 = asleep
                        until a probe wakes it (v10sk2). Asleep lost up to 73% on short motion clips (spec section 57) */
#endif
#ifndef MREF_NOINITFAIL
#define MREF_NOINITFAIL 1 /* sleeping after the post-keyframe live start is not a failed wake (no probe backoff) */
#endif
#ifndef MREF_PROBE
#define MREF_PROBE 3 /* was 7 (v10sk2); 3 recovers half of shake's loss for +3% encode; gate: a sleeping panel is still searched when (frame_no & MREF_PROBE) == 0 */
#endif
/* decoder cost model (ns, measured profiles, 1080p class machine): per stream byte, per coded tile, per skip-tile copy,
   extra per tile written into a cold (panel) buffer; LAMBDA weighs decode time against size (1 = equal shares) */
#ifndef MREF_NS_BYTE
#define MREF_NS_BYTE 60.0
#endif
#ifndef MREF_NS_TILE
#define MREF_NS_TILE 150.0
#endif
#ifndef MREF_NS_COPY
#define MREF_NS_COPY 100.0
#endif
#ifndef MREF_NS_COLD
#define MREF_NS_COLD 15.0 /* per tile written into the cold buffer. Fit (callgrind cache-sim, Ir+10*D1+100*LL, 40 frames forced live):
                                clip/scroll/mc3/pan/sc measured +5.9/+4.9/+7.0/-7.9/-0.6% vs model 6.6/6.2/3.4/5.8/0.9% */
#endif
#ifndef MREF_NS_XCOPY
#define MREF_NS_XCOPY 65.0 /* per extra skip copy a live panel forces (cur holds t-(P+1)): ~1470 est. cycles = 12 cold lines */
#endif
#ifndef MREF_LAMBDA
#define MREF_LAMBDA 1.0
#endif
#ifndef MREF_DECAY
#define MREF_DECAY 0.875 /* gate sums: ~8-frame memory */
#endif
#ifndef MREF_FORCE
#define MREF_FORCE 0 /* analysis: panel always live (gate off) */
#endif
#ifndef MREF_PATIENCE
#define MREF_PATIENCE 4 /* gate: a live panel sleeps after this many judged frames in a row that did not pay */
#endif
#ifndef MREF_RAMP
#define MREF_RAMP 4   /* gate: judge a live panel once the decoder holds this many of its frames */
#endif
#ifndef MREF_MIN
#define MREF_MIN 4    /* gate: awake while >= MREF_MIN tiles use the panel and it saves >= 1/MREF_DIV of the frame's cost */
#endif
#ifndef MREF_WAKE
#define MREF_WAKE 333 /* gate: a dry run wakes the panel when it would save >= 1/MREF_WAKE (hysteresis over MREF_DIV) */
#endif
#ifndef MREF_DIV
#define MREF_DIV 333
#endif
#ifndef MREF_EVAL
#define MREF_EVAL 2 /* of those, the best by integer SAD get the quarter-pel search and exact costing */
#endif
/* reference prefix cost (1/16 bit) of switching the row's sticky reference to d */
static inline int rpfx_cost(int d, int sticky) { return d == sticky ? 0 : d <= 17 ? 128 : 256; }
/* multi-reference search for one tile: quick integer SAD of every panel frame at the scaled current vector / zero /
   G0, full search (diamond, quarter-pel, both filters, exact cost) on the best MREF_TOP plus the left / upper
   neighbours' frames +-1; takes over the tile if cheaper than *bestcost (prefix cost included) */
typedef struct { int kind, arg, mvx, mvy, cost, ref; } mref_res;
static void mref_search(const lp_ctx *c, int n, int x0, int y0, int t, int tx, int up_ok, const int *cx, const int *cy,
                        int try0, int try1, int sticky, mref_res *b, uint8_t best_res[3][TP], split_pan *pp, const vlist *vl) {
    const int R = c->cfg.search_range;
    const uint8_t *src = c->cur + (size_t)y0 * c->stride + (size_t)x0 * 3;
    unsigned score[PAN_MAX]; uint8_t sel[PAN_MAX] = {0};
    const int bmx = b->mvx, bmy = b->mvy;
    if (MREF_ONECC && ((b->kind & 7) == LP_K_MCRES || (b->kind & 7) == LP_K_MCRESMV || (b->kind & 7) == LP_K_CODED)) {
        const int cc0 = b->kind >> 3; if ((cc0 ? try1 : try0)) { try0 = !cc0; try1 = cc0; } }
    for (int k = 0; k < n; k++) {
        tl_mref = c->pan[k];
        const int d = k + 2, sx[4] = {bmx, bmx * d, 0, cx[0] * d}, sy[4] = {bmy, bmy * d, 0, cy[0] * d};
        unsigned v = UINT_MAX;
        for (int i = 0; i < MREF_QPOS; i++) { const unsigned s1 = sad_at(c, src, x0, y0, sx[i], sy[i]); if (s1 < v) v = s1; }
        score[k] = v;
    }
    tl_mref = NULL;
    for (int m = 0; m < MREF_TOP; m++) {
        int bk = -1;
        for (int k = 0; k < n; k++) if (!sel[k] && score[k] != UINT_MAX && (bk < 0 || score[k] < score[bk])) bk = k;
        if (bk >= 0) sel[bk] = 1;
    }
    const int nb[2] = {tx > 0 ? c->mref[t - 1] : 0, up_ok ? c->mref[t - c->tx] : 0};
    for (int j = 0; j < 2; j++) if (nb[j] >= 2) for (int k = nb[j] - 2 - MREF_NBW; k <= nb[j] - 2 + MREF_NBW; k++) if (k >= 0 && k < n) sel[k] = 1;
    uint8_t blk[T * TROW], raw[3][TP], res[3][TP];
    static const int dd[8][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}, {1, 1}, {-1, -1}, {1, -1}, {-1, 1}};
    unsigned isad[PAN_MAX]; int ivx[PAN_MAX], ivy[PAN_MAX];
    /* bar: integer SAD of the current choice's vector against t-1 */
    const unsigned base = sad_at(c, src, x0, y0, bmx, bmy);
    for (int k = 0; k < n; k++) { /* phase 1: integer search of the selected frames */
        isad[k] = UINT_MAX;
        if (!sel[k]) continue;
        const int d = k + 2;
        tl_mref = c->pan[k];
        /* integer: best start of the scaled / zero / candidate vectors, then a diamond as for t-1 */
        const int sx[6] = {bmx, bmx * d, 0, cx[0] * d, cx[1], cx[2]}, sy[6] = {bmy, bmy * d, 0, cy[0] * d, cy[1], cy[2]};
        unsigned csad = UINT_MAX; int ccx = 0, ccy = 0;
        for (int i = 0; i < 6; i++) { const unsigned s1 = sad_at(c, src, x0, y0, sx[i], sy[i]); if (s1 < csad) { csad = s1; ccx = sx[i]; ccy = sy[i]; } }
        if (csad == UINT_MAX) { tl_mref = NULL; continue; }
        for (int step = R / 2 > 0 ? R / 2 : 1; step >= 1 && csad; step /= 2)
            for (int moved = 1, it = 0; moved && it < 16; it++) {
                moved = 0;
                for (int q = 0; q < (step == 1 ? 8 : 4); q++) {
                    const int dx = ccx + dd[q][0] * step, dy = ccy + dd[q][1] * step;
                    const unsigned s1 = sad_at(c, src, x0, y0, dx, dy);
                    if (s1 < csad) { csad = s1; ccx = dx; ccy = dy; moved = 1; }
                }
            }
        isad[k] = csad; ivx[k] = ccx; ivy[k] = ccy;
    }
    tl_mref = NULL;
    if (pp) { /* the split tile's panel candidates: best integer SAD, slots a quarter can name (ref nibble 1..15) */
        pp->n = 0;
        for (int m = 0; m < SPLIT_PAN; m++) {
            int k = -1;
            for (int j = 0; j < n && j < 15; j++) if (isad[j] != UINT_MAX && (m == 0 || j != pp->k[0]) && (k < 0 || isad[j] < isad[k])) k = j;
            if (k < 0 || (uint64_t)isad[k] * 16 >= (uint64_t)base * SPLIT_PANBAR) break;
            pp->k[pp->n] = k; pp->vx[pp->n] = ivx[k]; pp->vy[pp->n] = ivy[k]; pp->n++;
        }
    }
    for (int m = 0; m < MREF_EVAL; m++) { /* phase 2: the best by SAD, if they beat the t-1 bar */
        int k = -1;
        for (int j = 0; j < n; j++) if (isad[j] != UINT_MAX && (k < 0 || isad[j] < isad[k])) k = j;
        if (k < 0 || (isad[k] && (uint64_t)isad[k] * 16 >= (uint64_t)base * (c->cfg.fast ? 12 : MREF_BAR))) break;
        const unsigned csad = isad[k]; const int ccx = ivx[k], ccy = ivy[k], d = k + 2, pc = rpfx_cost(d, sticky);
        isad[k] = UINT_MAX;
        if (b->cost <= 2 + pc) continue;
        tl_mref = c->pan[k];
        if (csad == 0) { /* exact copy from the panel frame */
            if (2 + pc < b->cost) { b->kind = LP_K_COPYMV; b->arg = 0; b->mvx = ccx; b->mvy = ccy; b->cost = 2 + pc; b->ref = d; }
            tl_mref = NULL; continue;
        }
        int qx = 4 * ccx, qy = 4 * ccy, sub = 0, done0 = 0;
        { /* integer first; the quarter-pel search only if it comes within 1/MREF_SUBGATE of the best */
            fetch(c, x0 + ccx, y0 + ccy, blk);
            mc_residual(c, x0, y0, blk, raw);
            int c0 = INT_MAX;
            for (int cc = 0; cc <= 1; cc++) {
                if (!(cc ? try1 : try0)) continue;
                const int cost = eval_bounded(c, raw, 0, cc, res, mv_off(vl, 0, ccx, ccy) + pc, b->cost + b->cost / MREF_SUBGATE);
                if (cost < c0) c0 = cost;
                if (cost < b->cost) {
                    b->cost = cost; b->kind = LP_K_MCRESMV | cc << 3; b->arg = 0; b->mvx = ccx; b->mvy = ccy; b->ref = d;
                    memcpy(best_res, res, sizeof res);
                }
            }
            done0 = 1;
#if LP_SUBPEL
            if (c0 != INT_MAX) sub = subpel_search(c, x0, y0, ccx, ccy, csad, &qx, &qy, blk);
#endif
        }
        for (int pass = done0; pass < 1 + 2 * sub; pass++) {
            if (pass && LP_QFILT != 2 && pass != 1 + (LP_QFILT == 1)) continue;
            if (pass && MREF_FILT != 2 && pass != 1 + MREF_FILT) continue;
            const int ix = pass ? qx >> 2 : ccx, iy = pass ? qy >> 2 : ccy, fr = pass ? (qx & 3) | (qy & 3) << 2 | (pass == 2) << 4 : 0;
            if (fr) fetch_sub(c, x0 + ix, y0 + iy, fr, blk); else fetch(c, x0 + ix, y0 + iy, blk);
            mc_residual(c, x0, y0, blk, raw);
            for (int cc = 0; cc <= 1; cc++) {
                if (!(cc ? try1 : try0)) continue;
                const int cost = eval_bounded(c, raw, 0, cc, res, mv_off(vl, fr, ix, iy) + pc, b->cost);
                if (cost < b->cost) {
                    b->cost = cost; b->kind = LP_K_MCRESMV | cc << 3; b->arg = fr; b->mvx = ix; b->mvy = iy; b->ref = d;
                    memcpy(best_res, res, sizeof res);
                }
            }
        }
        tl_mref = NULL;
    }
}
/* header entry out; a new (not repeated) entry also moves its vectors to the front of the estimate list */
static void hw_putv(enc_job *J, const uint8_t *e, int len) {
    const int rep = J->hw.last_len == len && !memcmp(J->hw.last, e, (size_t)len);
    hw_put(&J->hw, e, len);
    if (!rep) { uint64_t k[4]; const int n = entry_keys(e, k); for (int i = 0; i < n; i++) vl_use(&J->evl, k[i]); }
}
static void encode_slice(enc_job *J) {
    lp_ctx *c = J->c;
    const int key = J->key, R = c->cfg.search_range, *g = J->g, ys = J->r0 * T;
    enc_slice *es = &c->es[J - c->ejobs];
    lp_stats *st = &J->st;
    uint8_t res[3][TP], best_res[3][TP], raw[3][TP], blk[T * TROW];
    const int fast = c->cfg.fast && !key && (c->frame_no & 7);
    const int try_cc0 = !(fast && c->cc_prev_pct > 90), try_cc1 = !(fast && c->cc_prev_pct < 10);
    int ibpx = 0, ibpy = 0; /* last intra block copy vector of the slice */
    for (int ty = J->r0; ty < J->r1; ty++) {
        if (ty > J->r0) code_row(c, es, &J->lb);
        int sticky = 0; /* reference of the row's explicit-vector tiles so far (0 = t-1) */
        for (int tx = 0; tx < c->tx; tx++) {
            const int t = ty * c->tx + tx, x0 = tx * T, y0 = ty * T;
            c->mvx[t] = c->mvy[t] = 0; c->mfr[t] = 0; c->mref[t] = 0;
            int mr = 0;
            c->skipb[t] = 0;
            st->tiles++;
            if (!key) {
                size_t o = (size_t)y0 * c->stride + (size_t)x0 * 3;
                if (lp_sad_tile(c->cur + o, c->ref + o, c->stride) == 0) {
                    c->ckind[t] = LP_K_SKIP; c->skipb[t] = 1;
                    st->skipped++; st->kind_hist[LP_K_SKIP]++;
                    continue;
                }
            }
            int cx[4], cy[4], kind = -1, arg = 0, mvx = 0, mvy = 0;
            if (!key) {
                candidates(c, tx, ty, J->r0, g, cx, cy);
                for (int i = 0; i < 4 && kind < 0; i++) {
                    if (!cx[i] && !cy[i]) continue;
                    fetch(c, x0 + cx[i], y0 + cy[i], blk);
                    if (tile_eq_blk(c, x0, y0, blk)) { kind = LP_K_COPY; arg = i; mvx = cx[i]; mvy = cy[i]; }
                }
            }
            int64_t hs = -1;
            if (kind < 0 && !key && c->hlog) hs = hist_match(c, x0, y0);
            int ibc = 0, ibdx = 0, ibdy = 0;
            split_t spl; split_pan span = {0};
            if (kind < 0 && hs < 0 && c->ib_on) ibc = ibc_find(c, 0, x0, y0, x0, y0, IBC_XSLICE ? 0 : ys, ibpx, ibpy, &ibdx, &ibdy);
            if (kind < 0) {
                int bestcost = INT_MAX;
                if (hs >= 0) { kind = LP_K_HIST; bestcost = HIST_COST; }
                if (ibc) { kind = IBC_KIND; bestcost = IBC_COST; /* exact copy: 4 B (an index hit: 1 B); motion may still beat it */
                    if (LP_VIDX) { const int x = vl_find(&J->evl, VK_IBC | ((uint32_t)(ibdx & 0x3FFF) << 14 | (uint32_t)(ibdy & 0x3FFF))); if (x >= 0 && x < VL_TILE) bestcost = 128; } }
                uint8_t P[3][17][17], Rf[3][TP];
                tile_planes(c, x0, y0, ys, P, Rf);
                for (int op = 0; op < (key ? 2 : 4); op++) {          /* kind 0: intra / temporal operators */
                    residual_planes(op, P, Rf, raw);
                    for (int cc = 0; cc <= (op != LP_OP_TXOR); cc++) {
                        if (op != LP_OP_TXOR && !(cc ? try_cc1 : try_cc0)) continue;
                        int cost = eval_bounded(c, raw, op == LP_OP_TXOR, cc, res, 128, bestcost);
                        if (cost < bestcost) { bestcost = cost; kind = LP_K_CODED | cc << 3; arg = op << 2; memcpy(best_res, res, sizeof res); }
                    }
                }
                if (!key && !(ibc && IBC_NOSEARCH)) {
                    for (int i = 0; i < 4; i++) {                      /* kind 2: MC residual from candidates */
                        if (!cx[i] && !cy[i]) continue;
                        int dup = 0;
                        for (int j = 0; j < i; j++) dup |= cx[j] == cx[i] && cy[j] == cy[i];
                        if (dup) continue;
                        fetch(c, x0 + cx[i], y0 + cy[i], blk);
                        mc_residual(c, x0, y0, blk, raw);
                        for (int cc = 0; cc <= 1; cc++) {
                            if (!(cc ? try_cc1 : try_cc0)) continue;
                            int cost = eval_bounded(c, raw, 0, cc, res, 128, bestcost);
                            if (cost < bestcost) {
                                bestcost = cost; kind = LP_K_MCRES | cc << 3; arg = i << 2; mvx = cx[i]; mvy = cy[i];
                                memcpy(best_res, res, sizeof res);
                            }
                        }
                    }
                    /* kinds 3/4: explicit vector, seeded diamond search from the best of {0, G0, G1, left, top} */
                    const int pk_ = c->pkind[t] & ~SPLIT_MARK, lk_ = tx ? c->ckind[t - 1] & ~SPLIT_MARK : 0xFF;
                    const int mv_gate = !fast || c->cfg.fast < 2 || bestcost > 768 * 8 * 16 || pk_ == LP_K_COPYMV || pk_ == LP_K_MCRESMV ||
                                        lk_ == LP_K_COPYMV || lk_ == LP_K_MCRESMV;
                    if (R > 0 && mv_gate) {
                        const uint8_t *src = c->cur + (size_t)y0 * c->stride + (size_t)x0 * 3;
                        unsigned bsad = UINT_MAX, csad = UINT_MAX;
                        int bx = 0, by = 0, sx[5] = {0, cx[0], cx[1], cx[2], cx[3]}, sy[5] = {0, cy[0], cy[1], cy[2], cy[3]};
                        int ccx = 0, ccy = 0;
                        for (int i = 0; i < 5; i++) {
                            unsigned s0 = sad_at(c, src, x0, y0, sx[i], sy[i]);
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
                                    if (s1 < csad) { csad = s1; ccx = dx; ccy = dy; moved = 1; }
                                }
                                if (moved && (ccx || ccy) && csad < bsad) { bsad = csad; bx = ccx; by = ccy; }
                            }
                        }
                        if (bsad == 0) {
                            kind = LP_K_COPYMV; arg = 0; mvx = bx; mvy = by; bestcost = 2;
                        } else if (bsad != UINT_MAX) {
                            /* integer vector, then (LP_SUBPEL) the best quarter-pel position: half-pel ring around it,
                               quarter-pel ring around the best half-pel point, by SAD; both are costed exactly */
                            int qx = 4 * bx, qy = 4 * by;
                            unsigned qsad = UINT_MAX;
#if LP_SUBPEL
                            if (subpel_search(c, x0, y0, bx, by, bsad, &qx, &qy, blk)) qsad = 0;
#endif
                            for (int pass = 0; pass < 1 + 2 * (qsad != UINT_MAX); pass++) { /* integer, then the filters */
                                if (pass && LP_QFILT != 2 && pass != 1 + (LP_QFILT == 1)) continue;
                                const int ix = pass ? qx >> 2 : bx, iy = pass ? qy >> 2 : by, fr = pass ? (qx & 3) | (qy & 3) << 2 | (pass == 2) << 4 : 0;
                                if (fr) fetch_sub(c, x0 + ix, y0 + iy, fr, blk); else fetch(c, x0 + ix, y0 + iy, blk);
                                mc_residual(c, x0, y0, blk, raw);
                                for (int cc = 0; cc <= 1; cc++) {
                                    if (!(cc ? try_cc1 : try_cc0)) continue;
                                    int cost = eval_bounded(c, raw, 0, cc, res, mv_off(&J->evl, fr, ix, iy), bestcost);
                                    if (cost < bestcost) {
                                        bestcost = cost; kind = LP_K_MCRESMV | cc << 3; arg = fr; mvx = ix; mvy = iy;
                                        memcpy(best_res, res, sizeof res);
                                    }
                                }
                            }
                        }
                    }
                }
#if LP_SUBPEL
            if ((kind & 7) == LP_K_MCRES && R > 0) { /* candidate vector won: try quarter-pel around it as an explicit vector */
                fetch(c, x0 + mvx, y0 + mvy, blk);
                int qx, qy;
                if (subpel_search(c, x0, y0, mvx, mvy, sad_blk(c, x0, y0, blk), &qx, &qy, blk))
                  for (int fl = 0; fl < 2; fl++) {
                    if (LP_QFILT != 2 && fl != LP_QFILT) continue;
                    const int ix = qx >> 2, iy = qy >> 2, fr = (qx & 3) | (qy & 3) << 2 | fl << 4;
                    fetch_sub(c, x0 + ix, y0 + iy, fr, blk);
                    mc_residual(c, x0, y0, blk, raw);
                    for (int cc = 0; cc <= 1; cc++) {
                        if (!(cc ? try_cc1 : try_cc0)) continue;
                        int cost = eval_bounded(c, raw, 0, cc, res, mv_off(&J->evl, fr, ix, iy), bestcost - 256); /* +2 header bytes */
                        if (cost < bestcost - 256) { /* INT_MAX = bound exceeded */
                            bestcost = cost + 256; kind = LP_K_MCRESMV | cc << 3; arg = fr; mvx = ix; mvy = iy;
                            memcpy(best_res, res, sizeof res);
                        }
                    }
                }
            }
#endif
#if LP_MREF
                if (!key && kind >= 0 && bestcost != INT_MAX) J->mcost += (uint64_t)bestcost;
                span.n = 0;
                const int mreal = c->pan_L && c->pan_sn > 0, mdry = !c->pan_L && c->pan_n > 0 && J->mref_dry;
                if (!key && R > 0 && kind >= 0 && bestcost > 3 * 128 && (mreal || mdry)) {
                    mref_res mb = {kind, arg, mvx, mvy, bestcost, 0}; const int c1 = bestcost;
                    uint8_t dres[3][TP];
                    mref_search(c, mreal ? c->pan_sn : c->pan_n, x0, y0, t, tx, ty > J->r0, cx, cy, try_cc0, try_cc1, sticky, &mb, mreal ? best_res : dres, (SPLIT_PAN ? mreal : 0) ? &span : NULL, &J->evl);
                    if (mb.ref) {
                        J->nmref++; J->msave += (uint64_t)(c1 - mb.cost); if (mb.ref > J->mdeep) J->mdeep = mb.ref;
                        if (mreal) { kind = mb.kind; arg = mb.arg; mvx = mb.mvx; mvy = mb.mvy; bestcost = mb.cost; mr = mb.ref; }
                    }
                }
#endif
                if (LP_SPLIT && kind >= 0 && kind != IBC_KIND && bestcost > SPLIT_MIN && (!key || c->ib_on) && R > 0 &&
                    (!fast || (c->pkind[t] != 0xFF && c->pkind[t] & SPLIT_MARK) || (tx && c->ckind[t - 1] & SPLIT_MARK) || (ty > J->r0 && c->ckind[t - c->tx] & SPLIT_MARK))) {
                    const int tv = (kind & 7) == LP_K_MCRESMV || (kind & 7) == LP_K_MCRES || (kind & 7) == LP_K_COPYMV;
                    /* an entry equal to the previous one costs ~nothing (REPEAT run): the split must beat that */
                    const int b_ = kind & 7, hk_ = b_ == LP_K_MCRESMV && (arg & 16) ? (kind & 8) | LP_K_MCRESMV2 : kind;
                    const uint8_t e_[3] = {(uint8_t)(hk_ << 4 | (arg & 15)), (uint8_t)(int8_t)mvx, (uint8_t)(int8_t)mvy};
                    const int el_ = (b_ == LP_K_COPYMV || b_ == LP_K_MCRESMV || b_ == LP_K_HIST) ? 3 : 1;
                    const int rep_ = b_ != LP_K_HIST && mr == sticky && J->hw.last_len == el_ && !memcmp(J->hw.last, e_, (size_t)el_);
                    int bound = rep_ ? bestcost - el_ * 128 + 8 : bestcost;
                    J->ntry++;
                    if (bound > 0 && split_try(c, key, x0, y0, ys, cx, cy, tv && !mr ? mvx : 0, tv && !mr ? mvy : 0, try_cc0, try_cc1, &span, LP_VIDX ? &J->evl : NULL, &bound, &spl, best_res)) { kind = SPLIT_KIND; bestcost = bound; }
                }
#ifdef LP_IBCPROBE
                if (kind >= 0 && (kind & 7) != LP_K_COPYMV && (kind & 7) != LP_K_COPY && (kind & 7) != LP_K_HIST && bestcost > 4 * 128) ib_probe(c, key, x0, y0, bestcost);
#endif
#ifdef LP_RTPROBE
                if (!key && R > 0 && kind >= 0 && kind != IBC_KIND && bestcost > SPLIT_MIN && (kind & 7) != LP_K_COPY && (kind & 7) != LP_K_COPYMV && (kind & 7) != LP_K_HIST) {
                    const int mvk = (kind & 7) == LP_K_MCRESMV, tvk = mvk || (kind & 7) == LP_K_MCRES;
#ifdef LP_SHPROBE
                    sh_probe(c, x0, y0, cx, cy, tvk && !mr && kind != SPLIT_KIND ? 4 * mvx + (mvk ? (arg & 3) : 0) : 0, tvk && !mr && kind != SPLIT_KIND ? 4 * mvy + (mvk ? (arg >> 2 & 3) : 0) : 0, bestcost);
                    if (0)
#endif
                    rt_probe(c, x0, y0, cx, cy, tvk && !mr && kind != SPLIT_KIND ? 4 * mvx + (mvk ? (arg & 3) : 0) : 0, tvk && !mr && kind != SPLIT_KIND ? 4 * mvy + (mvk ? (arg >> 2 & 3) : 0) : 0,
                             bestcost, kind == SPLIT_KIND, LP_VIDX ? &J->evl : NULL); }
#endif
#ifdef LP_PTPROBE
                if (!key && kind >= 0 && (kind & 7) != LP_K_COPYMV && (kind & 7) != LP_K_COPY && bestcost > 3 * 128) {
                    const int mv = (kind & 7) == LP_K_MCRESMV; pt_probe(c, x0, y0, cx, cy, mv ? 4 * mvx + (arg & 3) : 4 * mvx, mv ? 4 * mvy + (arg >> 2 & 3) : 4 * mvy, bestcost); }
#endif
            }
            if (kind == SPLIT_KIND) {
                hw_putv(J, spl.e, spl.len);
                split_vec(spl.q, &c->mvx[t], &c->mvy[t]);
                for (int q = 0; q < 4; q++) if (spl.q[q].type == Q_MV && spl.q[q].ref) { c->mref[t] = (uint8_t)(spl.q[q].ref + 1); break; } /* encoder hint only: neighbours' panel search */
                c->ckind[t] = LP_K_MCRESMV | SPLIT_MARK; /* fast mode: motion, and split here */
                if (spl.res) { J->npay++; J->ncc += (unsigned)spl.cc; memcpy(es->rowres[es->nrow++], best_res, sizeof best_res); }
                st->split_tiles++; J->nsplit++; st->split_pan += c->mref[t] != 0;
                { int u = 0; /* phase-correlation gate: a quarter on a global candidate is a use, as for COPY / MCRES tiles */
                  for (int q = 0; q < 4 && !u; q++) if (spl.q[q].type == Q_MV && !spl.q[q].ref && !spl.q[q].fr)
                      for (int i = 0; i < c->npcv; i++) u |= spl.q[q].dx == c->pcvx[i] && spl.q[q].dy == c->pcvy[i];
                  J->pcuse += (unsigned)u; }
                continue;
            }
            if (kind == IBC_KIND) {
                const uint32_t v = (uint32_t)(ibdx & 0x3FFF) << 14 | (uint32_t)(ibdy & 0x3FFF);
                const uint8_t e4[4] = {(uint8_t)(IBC_HDR << 4 | v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v};
                hw_putv(J, e4, 4);
                c->ckind[t] = LP_K_HIST; /* fast mode: a copy without motion */
                st->kind_hist[LP_K_IBC]++; ibpx = ibdx; ibpy = ibdy; J->nibc++;
                continue;
            }
            const int base = kind & 7, cc = kind >> 3;
            const int has_payload = base == LP_K_CODED || base == LP_K_MCRES || base == LP_K_MCRESMV;
            c->ckind[t] = (uint8_t)base;
            if (has_payload) {
#ifdef LP_DUMP
                g_tid[es->nrow] = t; g_frame = c->frame_no;
#endif
                J->npay++; J->ncc += (unsigned)cc; memcpy(es->rowres[es->nrow++], best_res, sizeof best_res); }
            /* header kind 5 (never a stream entry: skips are in the skip map) = explicit vector with the bicubic filter */
            const int hk = base == LP_K_MCRESMV && (arg & 16) ? (kind & 8) | LP_K_MCRESMV2 : kind;
            uint8_t e[3] = {(uint8_t)(hk << 4 | (arg & 15)), (uint8_t)(int8_t)mvx, (uint8_t)(int8_t)mvy};
            if (base == LP_K_HIST) { e[0] = (uint8_t)(LP_K_HIST << 4 | (hs >> 16)); e[1] = (uint8_t)(hs >> 8); e[2] = (uint8_t)hs; }
            if (base == LP_K_COPYMV || base == LP_K_MCRESMV) { /* reference prefix when the row's reference changes */
                if (mr != sticky) {
                    hw_flush(&J->hw);
                    if (!mr) *J->hw.p++ = 0x50;
                    else if (mr <= 17) *J->hw.p++ = (uint8_t)(0xE0 | (mr - 2));
                    else { *J->hw.p++ = 0xD0; *J->hw.p++ = (uint8_t)mr; }
                    sticky = mr;
                }
                c->mref[t] = (uint8_t)mr;
            }
            hw_putv(J, e, (base == LP_K_COPYMV || base == LP_K_MCRESMV || base == LP_K_HIST) ? 3 : 1);
            c->mvx[t] = (int16_t)mvx; c->mvy[t] = (int16_t)mvy; c->mfr[t] = (uint8_t)(base == LP_K_MCRESMV ? arg : 0);
            st->kind_hist[base]++;
            st->cc_tiles += (uint32_t)cc;
            if (base == LP_K_CODED) st->mode_hist[arg]++;
            if ((mvx || mvy) && mvx >= -128 && mvx < 128 && mvy >= -128 && mvy < 128) es->hist[(mvy + 128) * 256 + (mvx + 128)]++;
            if (base == LP_K_COPY || base == LP_K_MCRES)
                for (int i = 0; i < c->npcv; i++) J->pcuse += mvx == c->pcvx[i] && mvy == c->pcvy[i];
        }
    }
    code_row(c, es, &J->lb);
    hw_flush(&J->hw);
    bw_flush(&J->lb);
    { size_t hl = (size_t)(J->hw.p - J->h0); const size_t ft = (size_t)(J->h0 - c->hbuf) / HMAX;
      J->hflag = LP_VIDX && hx_pack(J->h0, &hl, c->hxbuf + ft * HMAX, c->hxkey + ft * 4); J->hw.p = J->h0 + hl;
      const int si = (int)(J - c->ejobs), nts = (J->r1 - J->r0) * c->tx;
      uint32_t (*tc)[NS] = es->fc; J->hac = 0;
      if (LP_HAC && hl) { /* count into a copy first: a header that does not fit stays plain */
          static const size_t hcap_pad = 256;
          uint16_t *hs = c->hsym + 2 * (size_t)ft * HMAX + hcap_pad * (size_t)si;
          uint32_t tmpc[NHC][NS]; memcpy(tmpc, tc + HB, sizeof tmpc);
          J->hac = 3 * hl + 16 <= 3 * (size_t)nts * HMAX + 64 && hk_count(J->h0, hl, J->hflag, hs, 2 * (size_t)nts * HMAX + hcap_pad, &J->hns, tc);
          if (!J->hac) memcpy(tc + HB, tmpc, sizeof tmpc);
      } }
}
static void encode_slice_job(void *arg, int j) { encode_slice(&((enc_job *)arg)[j]); }
static void rans_slice_job(void *arg, int j) {
    enc_job *J = &((enc_job *)arg)[j];
    enc_slice *es = &J->c->es[j];
    J->ms = rans_encode(J->c, es->sym, es->nsym, J->mreg, J->mcap);
    J->ml = (size_t)(J->mreg + J->mcap - J->ms);
    if (J->hac) {
        const lp_ctx *c = J->c;
        const size_t ft = (size_t)(J->h0 - c->hbuf) / HMAX, nts = (size_t)(J->r1 - J->r0) * c->tx, hl = (size_t)(J->hw.p - J->h0);
        uint8_t *reg = c->hcbuf + 3 * ft * HMAX + 64 * (size_t)j;
        J->hc = hk_encode(c, c->hsym + 2 * ft * HMAX + 256 * (size_t)j, J->hns, hl, reg, 3 * nts * HMAX + 64);
        J->hcl = (size_t)(reg + 3 * nts * HMAX + 64 - J->hc);
    }
}

static int frame_slices(const lp_ctx *c) {
    int S = c->cfg.slices > 0 ? c->cfg.slices : (c->ty + 7) / 8;
    if (S > MAXS) S = MAXS;
    if (S > c->ty) S = c->ty;
    return S < 1 ? 1 : S;
}

/* ---------------- frame-parallel batches (lp_encode_frames / lp_decode_frames) ----------------
   Lossless: the encoder's reference is the previous *input* frame, so frames are analysed independently
   (each on its own slot context, deciding with that slot's last model: a stale cost estimate only, <= 0.1%).
   The only ordered step is the model chain: frame i's tables need the counts of frame i-1-LP_DELAY, so
   LP_DELAY + 1 frames are entropy-coded at once. The decoder reconstructs on a row wavefront: row r of frame
   i waits for the rows of frame i-1 its vectors reach. Decoding is identical to the serial calls; the encoded
   bytes are not: a slot's decision state is that of the frame F (= threads + 4) back, so the packaging (size within
   about +-0.5%, larger at more threads) depends on the thread count, and is fixed for a given count. */
typedef struct lp_batch {
    lp_ctx *par; int n, F;
    uint64_t a0;                       /* absolute frame index (fpos) of batch frame 0 */
    const uint8_t *const *rgb; uint8_t *const *out; size_t *len; lp_stats *st;     /* encoder */
    const uint8_t *const *in; const size_t *inlen; uint8_t *const *rgbo;          /* decoder */
    uint8_t *key; int *klast;          /* per frame: key flag; last key index <= i (-1: none in batch) */
    uint32_t (*cnts)[NCTX][NS];        /* per frame: symbol counts */
    int *cready, *rows, *fail, *done;
    int *loaded;                       /* encoder: frame's padded input (1) and G projections (2) are in its slot */
    /* decoder dataflow scheduler: tasks E(i) (headers + entropy) and R(i, rows a..b) (reconstruction) */
    const uint8_t **skm; int *fS;      /* per frame: skip map, slice count */
    uint8_t *skbuf;                    /* decoder: the batch's skip maps, decoded in order by the header scan */
    int *estate, *rbusy;               /* E: 0 waiting, 1 running, 2 done; R: a chunk of the frame is running */
    int next_e, rlo, ndone;
    uint8_t **ownref;                  /* slots' own ref buffers (the batch points c->ref at other frames) */
    uint8_t *cpyrows; size_t cpyb;     /* per frame: damage-tracking copy bitmap (cpyb bytes each) */
    uint32_t ipend[LP_DELAY][NCTX][NS]; /* parent's pending counts at batch start */
    uint32_t mcnt[NCTX][NS]; int pos, pos_end; /* chain: start-of-frame(pos) counts, or end-of-frame if pos_end */
    uint32_t (*scnt)[NCTX][NS];        /* per frame: its start-of-frame counts (the chain runs ahead of the frames) */
    int adv, cprefix;                  /* a thread is advancing the chain; frames 0..cprefix-1 have published counts */
#ifdef LP_THREADS
    pthread_mutex_t mu; pthread_cond_t cv;
#endif
} lp_batch;
#ifdef LP_THREADS
#define B_LOCK(B) pthread_mutex_lock(&(B)->mu)
#define B_UNLOCK(B) pthread_mutex_unlock(&(B)->mu)
#define B_WAIT(B) pthread_cond_wait(&(B)->cv, &(B)->mu)
#define B_BCAST(B) pthread_cond_broadcast(&(B)->cv)
#else
#define B_LOCK(B) (void)0
#define B_UNLOCK(B) (void)0
#define B_WAIT(B) (void)0
#define B_BCAST(B) (void)0
#endif
/* add the counts that join the model at the end of frame g (those of frame g - LP_DELAY, unless a key
   frame came after them); lock held, may wait for them */
static void chain_add_end(lp_batch *B, int g, uint32_t (*cnt)[NS]) {
    const int f = g - LP_DELAY, k = g >= 0 ? B->klast[g] : -1;
    const uint32_t (*src)[NS] = NULL;
    if (k >= 0 && f < k) return;
    if (f < 0) src = (const uint32_t (*)[NS])B->ipend[(B->a0 + (uint64_t)(f + LP_DELAY)) % LP_DELAY];
    else { while (!B->cready[f]) B_WAIT(B); src = (const uint32_t (*)[NS])B->cnts[f]; }
    for (int x = 0; x < NCTX; x++) for (int y = 0; y < NS; y++) cnt[x][y] += src[x][y];
}
/* frame i's start-of-frame model into slot c (tables built; encoder cost too) */
/* frame i's start-of-frame model into slot c (tables built; encoder cost too). The chain itself depends only on
   counts LP_DELAY frames back, so whichever thread gets here first advances it (no wait on frame i-1's work) */
static void chain_step(lp_batch *B, int i, lp_ctx *c, int enc) {
    B_LOCK(B);
    while (B->pos < i) {
        if (B->adv) { B_WAIT(B); continue; }
        B->adv = 1;
        const int k = B->pos + 1;
        if (!B->pos_end) chain_add_end(B, k - 1, B->mcnt); /* may wait (lock released) for counts of k-1-D */
        if (B->key[k]) prior_counts(B->mcnt);
        else for (int x = 0; x < NCTX; x++) for (int y = 0; y < NS; y++) B->mcnt[x][y] = (B->mcnt[x][y] + 1) >> 1;
        renorm_counts(B->mcnt);
        memcpy(B->scnt[k], B->mcnt, sizeof B->mcnt);
        B->pos = k; B->pos_end = 0; B->adv = 0;
        B_BCAST(B);
    }
    memcpy(c->cnt, B->scnt[i], sizeof c->cnt);
    B_UNLOCK(B);
    model_tables(c, enc);
}
static void chain_put(lp_batch *B, int i, const uint32_t (*fc)[NS]) {
    B_LOCK(B);
    memcpy(B->cnts[i], fc, sizeof B->cnts[i]);
    B->cready[i] = 1;
    while (B->cprefix < B->n && B->cready[B->cprefix]) B->cprefix++;
    B_BCAST(B);
    B_UNLOCK(B);
}
static size_t enc_frame(lp_ctx *c, const uint8_t *rgb, const uint8_t *prev, uint8_t *out, lp_stats *st, lp_batch *B, int bi) {
    c->vdrop = c->vext = 0;
    if (!B) vmap_frame(c, rgb, !c->have_ref); /* batch coding is serial when vmap is on */
    load_padded(c, rgb);
    if (c->vmask) vmap_apply((const uint8_t (*)[256])c->vfwd, c->vmask, c->cur, c->stride / 3 * (size_t)c->ph);
#ifdef LP_IBCPROBE
    ib_build(c);
#endif
    const int ntiles = c->tx * c->ty, key = B ? B->key[bi] : !c->have_ref, S = frame_slices(c);
    int g[4] = {0, 0, c->dom_x, c->dom_y};
    if (key) { c->pan_P = B ? 0 : c->enc_P; if (c->pan_P && !pan_alloc(c, c->pan_P)) c->pan_P = 0; c->pan_n = c->pan_sn = 0; c->mref_quiet = 1; c->mref_fail = c->mref_miss = 0; c->mref_deep = MREF_RAMP; c->mref_init = 1; c->mr_b = c->mr_e = c->mr_s = c->mr_c = 0; } /* starts asleep: live only once a dry run shows it pays */
    c->pan_L = c->pan_P && (MREF_FORCE || !c->mref_quiet); /* live: the decoder keeps this frame in its panel */
    const int gp_ok = gproj_alloc(c);
    uint8_t *own_ref = c->ref; uint32_t *own_gpr = c->gpr;
    if (B) {
        /* the previous frame's slot holds its padded input and projections: share them (2 fewer frame passes) */
        if (gp_ok) gproj(c, c->cur, c->gpc);
        B_LOCK(B); B->loaded[bi] = 1 + gp_ok; B_BCAST(B); B_UNLOCK(B);
        c->gpr_ok = 0;
        if (!key && bi > 0) {
            const lp_ctx *pc = B->par->slot[(bi - 1) % B->F];
            B_LOCK(B);
            while (!B->loaded[bi - 1]) B_WAIT(B);
            const int pg = B->loaded[bi - 1] == 2;
            B_UNLOCK(B);
            c->ref = pc->cur;
            if (pg && gp_ok) { c->gpr = pc->gpc; c->gpr_ok = 1; }
        } else if (!key) memcpy(c->ref, B->par->ref, c->stride * (size_t)c->ph);
        (void)prev;
    }
    c->have_ref = !key;
    if (gp_ok) {
        if (!B) gproj(c, c->cur, c->gpc);
        if (!key && !c->gpr_ok) gproj(c, c->ref, c->gpr);
    }
    if (!key && gp_ok) global_motion(c, &g[0], &g[1]);
    if (B) c->pc_ok = 0;   /* batch slot: ref is another slot's frame */
    c->pc_fresh = 0;
    /* phase-correlation gate (encoder only): after PC_GATE frames in a row in which no tile used a vector only PC
       offered, PC sleeps and only probes every 8th frame (its cost is fixed per frame: pan 0.8 -> 1.6 s encode with
       an identical ratio, while mc3 gains 11%) */
    int run_pc = !key && c->cfg.global_range > 0 && !c->cfg.no_pcorr;
    if (run_pc && PC_GATE > 0 && c->pc_quiet >= PC_GATE && (c->frame_no & PC_PROBE)) run_pc = 0;
    c->npcv = 0;
    if (run_pc) {
        const int g0[4] = {g[0], g[1], g[2], g[3]};
        pc_global(c, g);
        for (int i = 0; i < 2; i++) {
            const int vx = g[2 * i], vy = g[2 * i + 1];
            if ((vx || vy) && !(vx == g0[0] && vy == g0[1]) && !(vx == g0[2] && vy == g0[3])) { c->pcvx[c->npcv] = vx; c->pcvy[c->npcv++] = vy; }
        }
    }
    uint8_t *p = out;
    p[0] = MAGIC0; p[1] = MAGIC1; p[2] = VERSION; p[3] = (uint8_t)(key | c->hlog << 1);
    if (key) { hist_reset(c); c->hy_hit = c->hy_ins = 0; }
    put16(p + 4, c->w); put16(p + 6, c->h);
    for (int i = 0; i < 4; i++) put16(p + 8 + 2 * i, key && !i ? c->pan_P : g[i]); /* keyframe: G0 unused, bytes 8-9 = panel size */
    p += HDR_BYTES;
    size_t vb = 0;
    if (key && c->vmask) {
        out[3] |= 0x80; *p++ = c->vmask; vb = 1;
        for (int ch = 0; ch < 3; ch++) if (c->vmask >> ch & 1) { memcpy(p, c->vbits[ch], 32); p += 32; vb += 32; }
    } else if (c->vdrop | c->vext) { /* mid-stream: new mask | extended channels << 3, then their new bitmaps */
        out[3] |= 0x80; *p++ = (uint8_t)(c->vmask | c->vext << 3); vb = 1;
        for (int ch = 0; ch < 3; ch++) if (c->vext >> ch & 1) { memcpy(p, c->vbits[ch], 32); p += 32; vb += 32; }
    }
    uint8_t *skipmap = p; /* skip block: written once the tiles are decided (nothing is written to p before) */
    if (!B) model_frame_start(c, key, 1); /* batch: decide with the slot's last model, exact model below */
    /* intra block copy table: keyframes, P frames while copies were found recently, and a probe every IBC_QUIET-th frame */
    c->ib_on = LP_IBC && c->pw >= T && c->ph >= T && (key || c->ib_quiet <= IBC_TAIL || !(c->frame_no % IBC_QUIET)) && ibc_build(c, &c->ibt[0], T) && (!LP_SPLIT || ibc_build(c, &c->ibt[1], 8));
    enc_job *J = c->ejobs;
    for (int s = 0; s < S; s++) {
        const int r0 = slice_row(c->ty, s, S), r1 = slice_row(c->ty, s + 1, S), ft = r0 * c->tx, nt = (r1 - r0) * c->tx;
        enc_slice *es = &c->es[s];
        es->sym = c->sym + (size_t)ft * (3 * TP + 48); es->nsym = 0; es->nrow = 0;
        memset(es->fc, 0, sizeof es->fc);
        memset(es->hist, 0, 256 * 256 * sizeof *es->hist);
        J[s] = (enc_job){0};
        J[s].c = c; J[s].r0 = r0; J[s].r1 = r1; J[s].key = key; J[s].S = S;
        J[s].mref_dry = (c->frame_no & (((MREF_PROBE + 1) << c->mref_fail) - 1)) == 0; /* backs off after failed wakes */
        memcpy(J[s].g, g, sizeof g);
        J[s].h0 = c->hbuf + (size_t)ft * HMAX;
        J[s].hw = (hw_t){J[s].h0, {0, 0, 0, 0}, 0, 0};
        J[s].l0 = c->lbuf + (size_t)ft * 3 * TP;
        J[s].lb = (bw_t){J[s].l0, 0, 0};
        J[s].mcap = (size_t)nt * (3 * TP + 48) * 2 + 64;
        J[s].mreg = c->mbuf + (size_t)ft * (3 * TP + 48) * 2 + (size_t)s * 64;
    }
    pool_run(c->pool, encode_slice_job, J, S);
    /* merge slice results (counts, vector histogram, stats, fast-mode state) */
    memset(c->fc, 0, sizeof c->fc);
    unsigned npay = 0, ncc = 0;
    if (st) { memset(st, 0, sizeof *st); st->g0x = g[0]; st->g0y = g[1]; st->g1x = g[2]; st->g1y = g[3]; }
    uint32_t bestn = 0;
    c->dom_x = c->dom_y = 0;
    for (int i = 0; i < 256 * 256; i++) {
        uint32_t n = 0;
        for (int s = 0; s < S; s++) n += c->es[s].hist[i];
        if (n > bestn) { bestn = n; c->dom_x = i % 256 - 128; c->dom_y = i / 256 - 128; } /* G1 of the next frame */
    }
    unsigned hhits = 0, nskip = 0, pcuse = 0, nmref = 0, nibc = 0; uint64_t msave = 0, mcost = 0; int mdeep = 0;
    unsigned ibcoded = (unsigned)ntiles;
    for (int s = 0; s < S; s++) { nibc += J[s].nibc; ibcoded -= J[s].st.skipped; }
    if (c->ib_on) c->ib_quiet = nibc >= IBC_MIN && (uint64_t)nibc * (c->cfg.fast ? IBC_SHARE / 8 : IBC_SHARE) >= ibcoded ? 0 : c->ib_quiet + 1;
#ifdef LP_IBCLOG
    if (c->ib_on) fprintf(stderr, "IBC f%d key%d hits %u coded %u\n", c->frame_no, key, nibc, ibcoded);
    { unsigned w_ = 0, t_ = 0; for (int s_ = 0; s_ < S; s_++) { w_ += J[s_].nsplit; t_ += J[s_].ntry; } fprintf(stderr, "SPLIT f%d key%d wins %u tries %u coded %u\n", c->frame_no, key, w_, t_, ibcoded); }
#endif
    for (int s = 0; s < S; s++) {
        pcuse += J[s].pcuse; nmref += J[s].nmref; msave += J[s].msave; mcost += J[s].mcost; if (J[s].mdeep > mdeep) mdeep = J[s].mdeep;
        for (int q = 0; q < NCTX; q++) for (int y = 0; y < NS; y++) c->fc[q][y] += c->es[s].fc[q][y];
        npay += J[s].npay; ncc += J[s].ncc;
        hhits += J[s].st.kind_hist[LP_K_HIST]; nskip += J[s].st.skipped;
        if (st) {
            st->tiles += J[s].st.tiles; st->skipped += J[s].st.skipped; st->cc_tiles += J[s].st.cc_tiles; st->split_tiles += J[s].st.split_tiles; st->split_pan += J[s].st.split_pan;
            for (int k = 0; k < 8; k++) st->kind_hist[k] += J[s].st.kind_hist[k];
            for (int k = 0; k < 16; k++) st->mode_hist[k] += J[s].st.mode_hist[k];
        }
    }
    const size_t nbm = (size_t)(ntiles + 7) / 8;
    memset(c->skm, 0, nbm);
    for (int t = 0; t < ntiles; t++) c->skm[t >> 3] |= (uint8_t)(c->skipb[t] << (t & 7));
    const size_t skl = skm_write(c, skipmap, c->skm, !B); /* batch: frames in parallel, no previous-frame context */
    p = skipmap + skl;
    memcpy(c->pskip, c->skm, nbm);
#ifdef LP_HDUMP /* analysis only: skip map per frame (key, tx, ty, bitmap) */
    { static FILE *sf; if (!sf) sf = fopen(getenv("LP_SDUMP_FILE") ? getenv("LP_SDUMP_FILE") : "lp_sdump.bin", "wb");
      const uint32_t m[3] = {(uint32_t)key, (uint32_t)c->tx, (uint32_t)c->ty}; fwrite(m, 4, 3, sf); fwrite(c->skm, 1, nbm, sf); fflush(sf); }
#endif
    { uint8_t *tk = c->pkind; c->pkind = c->ckind; c->ckind = tk; }
    c->cc_prev_pct = npay ? (int)(100 * ncc / npay) : 50;
    if (run_pc) c->pc_quiet = pcuse >= PC_MIN && pcuse * PC_DIV >= (unsigned)(ntiles - nskip) ? 0 : c->pc_quiet + 1;
    { /* gate: live while the panel pays; asleep it costs the decoder nothing and is dry-run on probe frames.
         Coupled cost: the share of bytes saved must beat the share of decode time a live frame adds. The encoder replays
         the decoder's skip copies (plain: cur holds t-2; live: it holds t-(P+1), written cold) */
        const int64_t f = c->efno++;
        unsigned cp_plain = 0, cp_live = 0, ncoded = 0;
        for (int t = 0; t < ntiles; t++) {
            if (key || !c->skipb[t]) { c->lastchg[t] = f; ncoded++; continue; }
            cp_plain += c->lastchg[t] > f - 2; cp_live += c->lastchg[t] > f - 1 - c->pan_P;
        }
        const double base = MREF_NS_BYTE * (mcost / 128.0) + MREF_NS_TILE * ncoded + MREF_NS_COPY * cp_plain;
        const double extra = MREF_NS_XCOPY * (double)(cp_live - cp_plain) + MREF_NS_COLD * (double)(ncoded + cp_plain);
        /* decayed sums, not one frame: cost alternates frame to frame (duplicated frames), and probes land on one phase */
        if (!key) { c->mr_b = c->mr_b * MREF_DECAY + base; c->mr_e = c->mr_e * MREF_DECAY + extra; }
        if (!key && (c->pan_L || (c->pan_n && J[0].mref_dry))) { c->mr_s = c->mr_s * MREF_DECAY + (double)msave; c->mr_c = c->mr_c * MREF_DECAY + (double)mcost; }
        const int worth = c->mr_s * c->mr_b >= MREF_LAMBDA * c->mr_c * c->mr_e; /* saved/total >= lambda * extra/base */
        const int pays = nmref >= MREF_MIN && msave * MREF_DIV >= mcost && worth;
        if (key) c->mref_quiet = MREF_START == 2 ? 0 : 1;
        else if (c->pan_L) {
            /* judged once the decoder's panel is as deep as the dry run that woke it needed (live frames fill it one by one) */
            if (c->pan_sn >= (c->pan_P < c->mref_deep ? c->pan_P : c->mref_deep)) {
                if (pays) { c->mref_miss = 0; c->mref_fail = 0; c->mref_init = 0; }
                else if (++c->mref_miss >= MREF_PATIENCE) { c->mref_quiet = 1; c->mref_miss = 0; if (c->mref_fail < 3 && !(MREF_NOINITFAIL && c->mref_init)) c->mref_fail++; c->mref_init = 0; }
            }
        }
        else if (c->pan_n && J[0].mref_dry) {
            c->mref_quiet = nmref >= MREF_MIN && msave * MREF_WAKE >= mcost && worth ? 0 : c->mref_quiet + 1;
            c->mref_deep = mdeep - 1 > MREF_RAMP ? mdeep - 1 : MREF_RAMP; /* slots t-2..t-d: d-1 */
        }
    }
    c->frame_no = key ? 1 : c->frame_no + 1;
    /* tables from the frame's counts, then rANS per slice (parallel) */
    uint8_t tbuf[NCTX * (1 + 6 * NS) / 8 + 16];
    bw_t tb = {tbuf, 0, 0};
    if (B) chain_step(B, bi, c, 1);
    choose_tables(c, &tb);
    if (B) chain_put(B, bi, (const uint32_t (*)[NS])c->fc);
    else model_frame_end(c, (const uint32_t (*)[NS])c->fc);
    pool_run(c->pool, rans_slice_job, J, S);
    const size_t tl = (size_t)(tb.p - tbuf);
    put16(p, (int)tl); p[2] = (uint8_t)(S | c->pan_L << 5);
    p += 3;
    memcpy(p, tbuf, tl); p += tl;
    uint8_t *stab = p;
    p += (size_t)S * 12;
    uint64_t hsum = 0, msum = 0, lsum = 0;
    for (int s = 0; s < S; s++) {
        const size_t hl = J[s].hac ? J[s].hcl : (size_t)(J[s].hw.p - J[s].h0), ml = J[s].ml, ll = (size_t)(J[s].lb.p - J[s].l0);
#ifdef LP_HDUMP /* analysis only: per slice header stream (frame, key, tiles, ncoded, len, bytes) */
        { static FILE *hf; if (!hf) hf = fopen(getenv("LP_HDUMP_FILE") ? getenv("LP_HDUMP_FILE") : "lp_hdump.bin", "wb");
          const uint32_t m[4] = {(uint32_t)c->efno, (uint32_t)key, (uint32_t)ntiles, (uint32_t)hl}; fwrite(m, 4, 4, hf); fwrite(J[s].h0, 1, hl, hf); fflush(hf); }
#endif
        put32(stab + 12 * s, hl | (size_t)J[s].hflag << 31 | (size_t)J[s].hac << 30); put32(stab + 12 * s + 4, ml); put32(stab + 12 * s + 8, ll);
        memcpy(p, J[s].hac ? J[s].hc : J[s].h0, hl); p += hl;
        memcpy(p, J[s].ms, ml); p += ml;
        memcpy(p, J[s].l0, ll); p += ll;
        hsum += hl; msum += ml; lsum += ll;
    }
    if (st) {
        st->side_bytes = HDR_BYTES + vb + skl + 3 + tl + 12 * (uint64_t)S;
        st->header_bytes = hsum; st->width_bytes = msum; st->payload_bytes = lsum;
    }
    if (B) { c->ref = own_ref; c->gpr = own_gpr; }
    if (!B && c->hlog) {
        /* insert policy (encoder's choice, flag bit 6 = skip the store update): inserting costs the decoder
           ~1 us per changed tile, so stop feeding the store when under 1% of recently inserted tiles came back
           as HIST hits (decayed over ~32 frames); still insert every 16th frame so new repetition is found */
        c->hy_hit = c->hy_hit * (31.0 / 32) + hhits;
        const int ins = key || c->frame_no < 32 || c->hy_hit >= 0.01 * c->hy_ins || !(c->frame_no & 15);
        if (ins) { hist_update(c, c->cur, c->skipb, NULL); c->hy_ins = c->hy_ins * (31.0 / 32) + (ntiles - nskip); }
        else { out[3] |= 0x40; c->hy_ins *= 31.0 / 32; }
    }
    if (!B) {
        { uint32_t *t2 = c->gpr; c->gpr = c->gpc; c->gpc = t2; }
        c->gpr_ok = gp_ok;
        /* cur's spectrum (computed this frame) is ref's next frame */
        if (c->pcn && !key && c->cfg.global_range > 0 && !c->cfg.no_pcorr) {
            float *t0 = c->pcrre, *t1 = c->pcrim; c->pcrre = c->pccre; c->pcrim = c->pccim; c->pccre = t0; c->pccim = t1;
            c->pc_ok = c->pc_fresh;
        } else c->pc_ok = 0;
        pan_swap(c, key, -1, 1); /* the encoder keeps its own panel always (dry-run probes) */
        c->pan_sn = c->pan_L && !key ? (c->pan_sn < c->pan_P ? c->pan_sn + 1 : c->pan_P) : 0;
    }
    put32(out + 16, frame_crc(out, (size_t)(p - out)));
    return (size_t)(p - out);
}
size_t lp_encode(lp_ctx *c, const uint8_t *rgb, uint8_t *out, lp_stats *st) { if (!enc_alloc(c)) return 0; return enc_frame(c, rgb, NULL, out, st, NULL, 0); }

/* one tile row (16 pixels) of residuals as interleaved values ev[48]: mode 0 unzigzag, 1 unzigzag + colour transform
   (ev0 += ev1, ev2 += ev1), 2 raw (xor residual) */
static inline void res_ev_row(const uint8_t (*res)[TP], int y, int mode, uint8_t *ev) {
#if defined(__SSSE3__)
    __m128i r0 = _mm_loadu_si128((const __m128i *)(res[0] + y * T)), r1 = _mm_loadu_si128((const __m128i *)(res[1] + y * T)),
            r2 = _mm_loadu_si128((const __m128i *)(res[2] + y * T));
    if (mode != 2) {
        const __m128i k7f = _mm_set1_epi8(0x7F), k1 = _mm_set1_epi8(1), z = _mm_setzero_si128();
#define LP_UNZZ(v) _mm_xor_si128(_mm_and_si128(_mm_srli_epi16(v, 1), k7f), _mm_sub_epi8(z, _mm_and_si128(v, k1)))
        r0 = LP_UNZZ(r0); r1 = LP_UNZZ(r1); r2 = LP_UNZZ(r2);
#undef LP_UNZZ
        if (mode == 1) { r0 = _mm_add_epi8(r0, r1); r2 = _mm_add_epi8(r2, r1); }
    }
    const __m128i a0 = _mm_setr_epi8(0, -1, -1, 1, -1, -1, 2, -1, -1, 3, -1, -1, 4, -1, -1, 5),
                  a1 = _mm_setr_epi8(-1, 0, -1, -1, 1, -1, -1, 2, -1, -1, 3, -1, -1, 4, -1, -1),
                  a2 = _mm_setr_epi8(-1, -1, 0, -1, -1, 1, -1, -1, 2, -1, -1, 3, -1, -1, 4, -1),
                  b0 = _mm_setr_epi8(-1, -1, 6, -1, -1, 7, -1, -1, 8, -1, -1, 9, -1, -1, 10, -1),
                  b1 = _mm_setr_epi8(5, -1, -1, 6, -1, -1, 7, -1, -1, 8, -1, -1, 9, -1, -1, 10),
                  b2 = _mm_setr_epi8(-1, 5, -1, -1, 6, -1, -1, 7, -1, -1, 8, -1, -1, 9, -1, -1),
                  c0 = _mm_setr_epi8(-1, 11, -1, -1, 12, -1, -1, 13, -1, -1, 14, -1, -1, 15, -1, -1),
                  c1 = _mm_setr_epi8(-1, -1, 11, -1, -1, 12, -1, -1, 13, -1, -1, 14, -1, -1, 15, -1),
                  c2 = _mm_setr_epi8(10, -1, -1, 11, -1, -1, 12, -1, -1, 13, -1, -1, 14, -1, -1, 15);
    _mm_storeu_si128((__m128i *)ev, _mm_or_si128(_mm_or_si128(_mm_shuffle_epi8(r0, a0), _mm_shuffle_epi8(r1, a1)), _mm_shuffle_epi8(r2, a2)));
    _mm_storeu_si128((__m128i *)(ev + 16), _mm_or_si128(_mm_or_si128(_mm_shuffle_epi8(r0, b0), _mm_shuffle_epi8(r1, b1)), _mm_shuffle_epi8(r2, b2)));
    _mm_storeu_si128((__m128i *)(ev + 32), _mm_or_si128(_mm_or_si128(_mm_shuffle_epi8(r0, c0), _mm_shuffle_epi8(r1, c1)), _mm_shuffle_epi8(r2, c2)));
#else
    for (int x = 0; x < T; x++) {
        const int i = y * T + x;
        if (mode == 2) { ev[3 * x] = res[0][i]; ev[3 * x + 1] = res[1][i]; ev[3 * x + 2] = res[2][i]; continue; }
        uint8_t e0 = unzz(res[0][i]), e1 = unzz(res[1][i]), e2 = unzz(res[2][i]);
        if (mode == 1) { e0 = (uint8_t)(e0 + e1); e2 = (uint8_t)(e2 + e1); }
        ev[3 * x] = e0; ev[3 * x + 1] = e1; ev[3 * x + 2] = e2;
    }
#endif
}
/* d = b + residual, one tile (b: T rows of TROW bytes) */
static void add_res_tile(uint8_t *d, size_t stride, const uint8_t *b, size_t bstride, const uint8_t (*res)[TP], int cc) {
    uint8_t ev[TROW];
    for (int y = 0; y < T; y++, d += stride, b += bstride) {
        res_ev_row(res, y, cc, ev);
        for (int i = 0; i < TROW; i++) d[i] = (uint8_t)(b[i] + ev[i]);
    }
}
/* reconstruct tile row ty (headers validated and vectors resolved by the header pass); ys = first pixel row
   of the slice: intra prediction treats rows above it as unavailable */
static void recon_row(lp_ctx *c, int ty, int ys, const uint8_t *skipmap, const uint8_t (*hdr)[3]) {
    const size_t stride = c->stride;
    uint8_t blk[T * TROW];
    int ri = c->rowpay[ty];
    for (int tx = 0; tx < c->tx; tx++) {
        const int t = ty * c->tx + tx, x0 = tx * T, y0 = ty * T;
        if (skipmap[t >> 3] >> (t & 7) & 1) {
            if (!(c->cpyp[t >> 3] >> (t & 7) & 1)) continue; /* cur already holds this tile */
            for (int y = 0; y < T; y++) { size_t o = (size_t)(y0 + y) * stride + (size_t)x0 * 3; memcpy(c->cur + o, c->ref + o, TROW); }
            continue;
        }
        if (hdr[t][0] >> 4 == SPLIT_HDR) {
            const lp_quarter *Q = c->qd + (size_t)t * 4;
            if (Q[2].type == Q_MASK) {
                uint8_t ta[T * TROW], tb[T * TROW];
                for (int i = 0; i < 2; i++) {
                    uint8_t *tp = i ? tb : ta;
                    if (Q[i].ref) tl_mref = c->pan[Q[i].ref - 1];
                    if (Q[i].fr) fetch_sub(c, x0 + Q[i].dx, y0 + Q[i].dy, Q[i].fr, tp); else fetch(c, x0 + Q[i].dx, y0 + Q[i].dy, tp);
                    tl_mref = NULL;
                }
                const unsigned m = (unsigned)Q[2].dx | (unsigned)Q[2].dy << 8;
                for (int y = 0; y < T; y++) for (int bx = 0; bx < 4; bx++)
                    memcpy(blk + y * TROW + bx * 12, (m >> ((y >> 2) * 4 + bx) & 1 ? ta : tb) + y * TROW + bx * 12, 12);
            } else
            for (int q = 0; q < 4; q++) {
                const int ox = (q & 1) * 8, oy = (q >> 1) * 8;
                if (Q[q].type == Q_MV || Q[q].type == Q_COLOC) {
                    if (Q[q].ref) tl_mref = c->pan[Q[q].ref - 1];
                    uint8_t tmp[T * TROW];
                    if (Q[q].fr) fetch_sub(c, x0 + Q[q].dx, y0 + Q[q].dy, Q[q].fr, tmp); else fetch(c, x0 + Q[q].dx, y0 + Q[q].dy, tmp);
                    tl_mref = NULL;
                    for (int y = oy; y < oy + 8; y++) memcpy(blk + y * TROW + ox * 3, tmp + y * TROW + ox * 3, 24);
                } else if (Q[q].type == Q_IBC) {
                    const uint8_t *sp = c->cur + (size_t)(y0 + oy + Q[q].dy) * stride + (size_t)(x0 + ox + Q[q].dx) * 3;
                    for (int y = 0; y < 8; y++) memcpy(blk + (oy + y) * TROW + ox * 3, sp + (size_t)y * stride, 24);
                } else for (int y = oy; y < oy + 8; y++) memset(blk + y * TROW + ox * 3, 0, 24);
            }
            if (!(hdr[t][0] & 1)) {
                for (int y = 0; y < T; y++) memcpy(c->cur + (size_t)(y0 + y) * stride + (size_t)x0 * 3, blk + y * TROW, TROW);
                continue;
            }
            const int scc = hdr[t][0] >> 1 & 1;
            uint8_t (*res)[TP] = c->fres[ri++];
            add_res_tile(c->cur + (size_t)y0 * stride + (size_t)x0 * 3, stride, blk, TROW, (const uint8_t (*)[TP])res, scc);
            continue;
        }
        if (hdr[t][0] >> 4 == IBC_HDR) {
            const uint8_t *sp = c->cur + (size_t)(y0 + c->iby[t]) * stride + (size_t)(x0 + c->ibx[t]) * 3;
            for (int y = 0; y < T; y++) memcpy(c->cur + (size_t)(y0 + y) * stride + (size_t)x0 * 3, sp + (size_t)y * stride, TROW); /* never overlaps */
            continue;
        }
        const int kind = (hdr[t][0] >> 4) & 7, cc = hdr[t][0] >> 7, arg = hdr[t][0] & 15;
        if (kind == LP_K_CODED) {
            const int op = arg >> 2;
            const uint8_t (*res)[TP] = (const uint8_t (*)[TP])c->fres[ri++];
            uint8_t ev[TROW];
            if (op == LP_OP_TSUB) { const size_t o = (size_t)y0 * stride + (size_t)x0 * 3; add_res_tile(c->cur + o, stride, c->ref + o, stride, res, cc); continue; }
            for (int y = 0; y < T; y++) {
                const int Y = y0 + y;
                uint8_t *d = c->cur + (size_t)Y * stride + (size_t)x0 * 3;
                if (op == LP_OP_TXOR) {
                    const uint8_t *r = c->ref + (size_t)Y * stride + (size_t)x0 * 3;
                    res_ev_row(res, y, 2, ev);
                    for (int i = 0; i < TROW; i++) d[i] = (uint8_t)(r[i] ^ ev[i]);
                    continue;
                }
                res_ev_row(res, y, cc, ev);
                if (op == LP_OP_LEFT) {   /* pr = left sample, 0 in column 0 */
                    int i = 0;
                    if (!x0) for (; i < 3; i++) d[i] = ev[i];
                    for (; i < TROW; i++) d[i] = (uint8_t)(d[i - 3] + ev[i]);
                    continue;
                }
                /* MED: a left, b up, cn up-left; 0 outside the frame's column 0 and above the slice's first row */
                const uint8_t *u = d - stride;
                if (x0 && Y > ys) {
                    for (int i = 0; i < TROW; i++) {
                        const int a = d[i - 3], b = u[i], cn = u[i - 3];
                        const int mx = a > b ? a : b, mn = a < b ? a : b;
                        d[i] = (uint8_t)((cn >= mx ? mn : (cn <= mn ? mx : a + b - cn)) + ev[i]);
                    }
                    continue;
                }
                for (int i = 0; i < TROW; i++) {
                    const int X = x0 + i / 3;
                    const int a = X ? d[i - 3] : 0, b = Y > ys ? u[i] : 0, cn = (X && Y > ys) ? u[i - 3] : 0;
                    const int mx = a > b ? a : b, mn = a < b ? a : b;
                    d[i] = (uint8_t)((cn >= mx ? mn : (cn <= mn ? mx : a + b - cn)) + ev[i]);
                }
            }
            continue;
        }
        if (kind == LP_K_HIST) {
            const uint8_t *hp = c->hpix + (size_t)c->hidx[t] * T * TROW;
            for (int y = 0; y < T; y++) memcpy(c->cur + (size_t)(y0 + y) * stride + (size_t)x0 * 3, hp + y * TROW, TROW);
            continue;
        }
        if (c->mref[t]) tl_mref = c->pan[c->mref[t] - 2];
        if (c->mfr[t]) fetch_sub(c, x0 + c->mvx[t], y0 + c->mvy[t], c->mfr[t], blk);
        else fetch(c, x0 + c->mvx[t], y0 + c->mvy[t], blk);
        tl_mref = NULL;
        if (kind == LP_K_COPY || kind == LP_K_COPYMV) {
            for (int y = 0; y < T; y++) memcpy(c->cur + (size_t)(y0 + y) * stride + (size_t)x0 * 3, blk + y * TROW, TROW);
            continue;
        }
        uint8_t (*res)[TP] = c->fres[ri++];
        add_res_tile(c->cur + (size_t)y0 * stride + (size_t)x0 * 3, stride, blk, TROW, (const uint8_t (*)[TP])res, cc);
    }
}
/* ---------------- slices (decoder) ----------------
   Frame layout after the skip map: u16 table-section bytes, u8 S, table section, S x (u32 H, u32 M, u32 L
   bytes), then per slice its H, M, L streams. Slice s = tile rows ty*s/S .. ty*(s+1)/S - 1. Slices share
   only the frame tables and the reference frame: each one parses its headers, entropy-decodes and
   reconstructs its rows independently (thread pool). */
/* planar output of one picture row: channel k of the n pixels at s to o[k] (NULL = skip), then the value map per plane
   (the same result as mapping the interleaved row first: each map is per channel) */
static void row_planes(const lp_ctx *c, const uint8_t *s, size_t n, uint8_t *const o[3]) {
    uint8_t *a = o[0], *b = o[1], *e = o[2];
    size_t i = 0;
#if defined(LP_HAVE_SSSE3)
    /* 16 pixels (48 bytes) per step: each channel gathered from the three 16-byte loads with byte shuffles */
    const __m128i r0 = _mm_setr_epi8(0, 3, 6, 9, 12, 15, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1),
                  r1 = _mm_setr_epi8(-1, -1, -1, -1, -1, -1, 2, 5, 8, 11, 14, -1, -1, -1, -1, -1),
                  r2 = _mm_setr_epi8(-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 1, 4, 7, 10, 13),
                  g0 = _mm_setr_epi8(1, 4, 7, 10, 13, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1),
                  g1 = _mm_setr_epi8(-1, -1, -1, -1, -1, 0, 3, 6, 9, 12, 15, -1, -1, -1, -1, -1),
                  g2 = _mm_setr_epi8(-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 2, 5, 8, 11, 14),
                  b0 = _mm_setr_epi8(2, 5, 8, 11, 14, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1),
                  b1 = _mm_setr_epi8(-1, -1, -1, -1, -1, 1, 4, 7, 10, 13, -1, -1, -1, -1, -1, -1),
                  b2 = _mm_setr_epi8(-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 0, 3, 6, 9, 12, 15);
    for (; i + 16 <= n; i += 16) {
        const __m128i v0 = _mm_loadu_si128((const __m128i *)(s + 3 * i)), v1 = _mm_loadu_si128((const __m128i *)(s + 3 * i + 16)),
                      v2 = _mm_loadu_si128((const __m128i *)(s + 3 * i + 32));
        if (a) _mm_storeu_si128((__m128i *)(a + i), _mm_or_si128(_mm_or_si128(_mm_shuffle_epi8(v0, r0), _mm_shuffle_epi8(v1, r1)), _mm_shuffle_epi8(v2, r2)));
        if (b) _mm_storeu_si128((__m128i *)(b + i), _mm_or_si128(_mm_or_si128(_mm_shuffle_epi8(v0, g0), _mm_shuffle_epi8(v1, g1)), _mm_shuffle_epi8(v2, g2)));
        if (e) _mm_storeu_si128((__m128i *)(e + i), _mm_or_si128(_mm_or_si128(_mm_shuffle_epi8(v0, b0), _mm_shuffle_epi8(v1, b1)), _mm_shuffle_epi8(v2, b2)));
    }
#endif
    for (; i < n; i++) { if (a) a[i] = s[3 * i]; if (b) b[i] = s[3 * i + 1]; if (e) e[i] = s[3 * i + 2]; }
    for (int ch = 0; ch < 3; ch++)
        if ((c->vmask >> ch & 1) && o[ch]) { const uint8_t *l = c->vinv[ch]; uint8_t *d = o[ch]; for (size_t k = 0; k < n; k++) d[k] = l[d[k]]; }
}
typedef struct slice_job_s {
    lp_ctx *c; const uint8_t *hp, *mp, *lp; size_t hl, ml, ll; int r0, r1, key; const int *g;
    const uint8_t *skipmap; uint8_t *rgb; int ok, hf, hac;
} slice_job;
static size_t slice_job_size(void) { return sizeof(slice_job); }
/* decoder: an entropy-coded header stream into the slice's region of hdbuf (j->hp, j->hl then point there) */
static int hdr_unpack(slice_job *j, int s, uint32_t (*cnt)[NS]) {
    if (!j->hac) return 1;
    lp_ctx *c = j->c;
    const size_t ft = (size_t)j->r0 * c->tx, nts = (size_t)(j->r1 - j->r0) * c->tx;
    uint8_t *out = c->hdbuf + ft * HMAX + 256 * (size_t)s;
    const long n = hk_decode(c, j->hp, j->hl, j->hf, out, nts * HMAX + 256, cnt);
    if (n < 0) return 0;
    j->hp = out; j->hl = (size_t)n; j->hac = 0;
    return 1;
}
/* parse and validate the headers of tile row ty, resolve vectors; returns payload tiles or -1 */
static int parse_row(lp_ctx *c, hr_t *hr, int ty, int r0, int key, const int *g, const uint8_t *skipmap) {
    uint8_t (*hdr)[3] = (uint8_t (*)[3])c->hbuf;
    int np = 0, sticky = 0;
    for (int tx = 0; tx < c->tx; tx++) {
        const int t = ty * c->tx + tx;
        c->mvx[t] = c->mvy[t] = 0; c->mfr[t] = 0; c->mref[t] = 0;
        if (skipmap[t >> 3] >> (t & 7) & 1) { if (key) return -1; continue; }
        const uint8_t *e = hr_next(hr);
        if (!e) return -1;
        const int pend = hr->pfx != 0;
        if (pend) { sticky = hr->pfx == 1 ? 0 : hr->pfx; hr->pfx = 0; if (sticky > c->pan_n + 1) return -1; }
        memcpy(hdr[t], e, 3);
        if (e[0] >> 4 == SPLIT_HDR) { /* split tile: arg bit 0 = residual follows, bit 1 = its cross-channel flag */
            const int x0 = tx * T, y0 = ty * T, res = e[0] & 1;
            if (pend || (e[0] & 12) || ((e[0] & 2) && !res)) return -1;
            const uint8_t *d = e + 2;
            lp_quarter *Q = c->qd + (size_t)t * 4;
            if (is_mask_e1(e[1])) { /* mask split: sources A, B (t-1 / panel vector or colocated), 16-bit 4x4-block mask */
                if (key || (e[1] >> 6) != Q_SAME) return -1;
                for (int i = 0; i < 2; i++) {
                    const int ty_ = e[1] >> (2 + 2 * i) & 3;
                    if (ty_ == Q_MV) {
                        if ((d[0] >> 4) > c->pan_n) return -1;
                        Q[i] = (lp_quarter){(int8_t)d[1], (int8_t)d[2], Q_MV, (uint8_t)(d[0] >> 4), (uint8_t)(d[0] & 15)}; d += 3;
                        if (!Q[i].dx && !Q[i].dy && !Q[i].fr && !Q[i].ref) return -1; /* canonical: that source is Q_COLOC */
                    } else if (ty_ == Q_COLOC) Q[i] = (lp_quarter){0, 0, Q_COLOC, 0, 0};
                    else return -1;
                }
                if (Q[0].type == Q[1].type && Q[0].dx == Q[1].dx && Q[0].dy == Q[1].dy && Q[0].fr == Q[1].fr && Q[0].ref == Q[1].ref) return -1; /* A == B */
                const unsigned m = (unsigned)d[0] | (unsigned)d[1] << 8;
                if (!(m & 1) || m == 0xFFFF) return -1;
                Q[2] = (lp_quarter){d[0], d[1], Q_MASK, 0, 0}; Q[3] = (lp_quarter){0, 0, Q_MASK, 0, 0}; /* mask bytes, low / high */
                np += res;
                split_vec(Q, &c->mvx[t], &c->mvy[t]);
                continue;
            }
            for (int q = 0; q < 4; q++) {
                const int ty_ = e[1] >> (2 * q) & 3, bx = x0 + (q & 1) * 8, by = y0 + (q >> 1) * 8;
                if (ty_ == Q_SAME) { if (!q) return -1; Q[q] = Q[q - 1]; }
                else if (ty_ == Q_MV) {
                    if (key || (d[0] >> 4) > c->pan_n) return -1;
                    Q[q] = (lp_quarter){(int8_t)d[1], (int8_t)d[2], Q_MV, (uint8_t)(d[0] >> 4), (uint8_t)(d[0] & 15)}; d += 3;
                } else if (ty_ == Q_IBC) {
                    if (d[0] >> 4) return -1;
                    const uint32_t v = (uint32_t)d[0] << 24 | (uint32_t)d[1] << 16 | (uint32_t)d[2] << 8 | d[3];
                    Q[q] = (lp_quarter){(int16_t)((int)(v >> 14) - ((v >> 27) << 14)), (int16_t)((int)(v & 0x3FFF) - ((v >> 13 & 1) << 14)), Q_IBC, 0, 0}; d += 4;
                } else Q[q] = (lp_quarter){0, 0, (uint8_t)(key ? Q_ZERO : Q_COLOC), 0, 0};
                if (Q[q].type == Q_IBC) {
                    const int sx = bx + Q[q].dx, sy = by + Q[q].dy;
                    if (sx < 0 || sx + 8 > c->pw || sy < 0 || !(sy + 8 <= y0 || (sx + 8 <= x0 && sy + 8 <= y0 + T))) return -1;
                }
            }
            np += res;
            split_vec(Q, &c->mvx[t], &c->mvy[t]);
            continue;
        }
        if (e[0] >> 4 == IBC_HDR) { /* intra block copy: source fully above the tile row (any slice), or fully left of the tile */
            const uint32_t v = (uint32_t)(e[0] & 15) << 24 | (uint32_t)e[1] << 16 | (uint32_t)e[2] << 8 | e[3];
            const int dx = (int)(v >> 14) - ((v >> 27) << 14), dy = (int)(v & 0x3FFF) - ((v >> 13 & 1) << 14);
            const int x0 = tx * T, y0 = ty * T, sx = x0 + dx, sy = y0 + dy;
            if (pend || sx < 0 || sx + T > c->pw || sy < 0 || !(sy + T <= y0 || (sx + T <= x0 && sy <= y0))) return -1;
            c->ibx[t] = (int16_t)dx; c->iby[t] = (int16_t)dy;
            continue;
        }
        int kind = (e[0] >> 4) & 7;
        const int cc = e[0] >> 7, arg = e[0] & 15, bic = kind == LP_K_MCRESMV2;
        if (bic) { if (!arg) return -1; kind = LP_K_MCRESMV; hdr[t][0] = (uint8_t)((e[0] & 0x8F) | LP_K_MCRESMV << 4); }
        if ((kind > LP_K_MCRESMV && kind != LP_K_HIST) || (key && kind != LP_K_CODED)) return -1;
        if (cc && kind != LP_K_CODED && kind != LP_K_MCRES && kind != LP_K_MCRESMV) return -1;
        np += kind == LP_K_CODED || kind == LP_K_MCRES || kind == LP_K_MCRESMV;
        if (kind == LP_K_CODED) {
            const int op = arg >> 2;
            if ((key && op >= LP_OP_TSUB) || (cc && op == LP_OP_TXOR) || (arg & 3)) return -1;
        } else if (kind == LP_K_COPY || kind == LP_K_MCRES) {
            int cx[4], cy[4];
            const int i = kind == LP_K_COPY ? arg : arg >> 2;
            if (i > 3 || (kind == LP_K_MCRES && (arg & 3))) return -1;
            candidates(c, tx, ty, r0, g, cx, cy);
            c->mvx[t] = (int16_t)cx[i]; c->mvy[t] = (int16_t)cy[i];
        } else if (kind == LP_K_HIST) {
            const uint32_t idx = (uint32_t)arg << 16 | (uint32_t)e[1] << 8 | e[2];
            if (!c->hlog || idx >= c->hcap || !c->hkeys[idx]) return -1;
            c->hidx[t] = idx;
        } else {
            if (arg && kind != LP_K_MCRESMV) return -1; /* MCRESMV: arg = quarter-pel fraction */
            c->mvx[t] = (int8_t)e[1]; c->mvy[t] = (int8_t)e[2]; c->mfr[t] = (uint8_t)(arg | bic << 4);
            c->mref[t] = (uint8_t)sticky;
        }
        if (pend && kind != LP_K_COPYMV && kind != LP_K_MCRESMV) return -1;
    }
    return np;
}
/* threaded slice decoding with intra block copies from slices above: a row waits until the rows its sources lie in
   are reconstructed. Slices are taken in order (pool_run), so every slice waited on is running or done: no deadlock */
static void rows_mark(lp_ctx *c, int r0, int r1) {
#ifdef LP_THREADS
    pthread_mutex_lock(&c->rmu);
    for (int r = r0; r < r1; r++) c->rdone[r] = 1;
    pthread_cond_broadcast(&c->rcv);
    pthread_mutex_unlock(&c->rmu);
#else
    (void)c; (void)r0; (void)r1;
#endif
}
static void rows_wait(lp_ctx *c, int ty, int r0, const uint8_t *skipmap) {
    int lo = r0, hi = -1;
    const uint8_t (*hdr)[3] = (const uint8_t (*)[3])c->hbuf;
    for (int tx = 0; tx < c->tx; tx++) {
        const int t = ty * c->tx + tx;
        if (skipmap[t >> 3] >> (t & 7) & 1) continue;
        const int k = hdr[t][0] >> 4;
        for (int q = 0; q < (k == IBC_HDR ? 1 : k == SPLIT_HDR ? 4 : 0); q++) {
            const lp_quarter *Q = c->qd + (size_t)t * 4 + q;
            if (k == SPLIT_HDR && Q->type != Q_IBC) continue;
            const int n = k == IBC_HDR ? T : 8, sy = ty * T + (k == IBC_HDR ? c->iby[t] : (q >> 1) * 8 + Q->dy);
            if (sy >= r0 * T) continue;
            if (sy / T < lo) lo = sy / T;
            const int e = (sy + n - 1) / T < r0 ? (sy + n - 1) / T : r0 - 1;
            if (e > hi) hi = e;
        }
    }
#ifdef LP_THREADS
    if (hi < lo) return;
    pthread_mutex_lock(&c->rmu);
    for (int r = lo; r <= hi; r++) while (!c->rdone[r]) pthread_cond_wait(&c->rcv, &c->rmu);
    pthread_mutex_unlock(&c->rmu);
#else
    (void)lo; (void)hi;
#endif
}
static void slice_decode(void *arg, int s) {
    slice_job *j = &((slice_job *)arg)[s];
    lp_ctx *c = j->c;
    uint32_t (*cnt)[NS] = c->wcnt[s];
    memset(c->wcnt[s], 0, sizeof c->wcnt[s]);
    const int hok = hdr_unpack(j, s, cnt);
    hr_t hr = {j->hp, j->hp + j->hl, {0, 0, 0, 0}, 0, 0, 0, 0, {{0}, 0}};
    rd_t md;
    br_t lr = {j->lp, j->lp + j->ll, 0, 0, 0};
    j->ok = hok && rd_init(&md, j->mp, j->mp + j->ml) && (!j->hf || hr_vinit(&hr));
    int base = j->r0 * c->tx; /* payload residuals of the slice are stored from its first tile index on */
    for (int r = j->r0; r < j->r1 && j->ok; r++) {
        const int np = parse_row(c, &hr, r, j->r0, j->key, j->g, j->skipmap);
        if (np < 0) { j->ok = 0; break; }
        c->rowpay[r] = base;
        for (int g0 = 0; g0 < np && j->ok; g0 += KT) {
            const int kk = np - g0 < KT ? np - g0 : KT;
            j->ok = decode_group(c, cnt, &md, c->fres + base + g0, kk) && lsb_pass(&lr, c->fres + base + g0, kk);
        }
        if (!j->ok) break;
        base += np;
        if (c->rsync) rows_wait(c, r, j->r0, j->skipmap);
        recon_row(c, r, j->r0 * T, j->skipmap, (const uint8_t (*)[3])c->hbuf);
        if (c->rsync) rows_mark(c, r, r + 1);
        const int y1 = (r + 1) * T < c->h ? (r + 1) * T : c->h;
        if (c->dmg_out && !j->key) {
            for (int tx = 0; tx < c->tx; tx++) {
                const int t = r * c->tx + tx;
                if (j->skipmap[t >> 3] >> (t & 7) & 1) continue;
                const int x0 = tx * T, wd = (x0 + T <= c->w ? T : c->w - x0) * 3;
                for (int y = r * T; y < y1; y++) {
                    uint8_t *d = j->rgb + ((size_t)y * c->w + (size_t)x0) * 3;
                    memcpy(d, c->cur + (size_t)y * c->stride + (size_t)x0 * 3, (size_t)wd);
                    if (c->vmask) vmap_apply((const uint8_t (*)[256])c->vinv, c->vmask, d, (size_t)wd / 3);
                }
            }
        } else if (c->pl_on)
            for (int y = r * T; y < y1; y++) {
                const size_t o = (size_t)y * c->w;
                uint8_t *const pl[3] = {c->pl_out[0] ? c->pl_out[0] + o : NULL, c->pl_out[1] ? c->pl_out[1] + o : NULL, c->pl_out[2] ? c->pl_out[2] + o : NULL};
                row_planes(c, c->cur + (size_t)y * c->stride, (size_t)c->w, pl);
            }
        else
            for (int y = r * T; y < y1; y++) {
                uint8_t *d = j->rgb + (size_t)y * c->w * 3;
                memcpy(d, c->cur + (size_t)y * c->stride, (size_t)c->w * 3);
                if (c->vmask) vmap_apply((const uint8_t (*)[256])c->vinv, c->vmask, d, (size_t)c->w);
            }
    }
    if (c->rsync) rows_mark(c, j->r0, j->r1); /* also on failure: nothing waits forever (the frame is rejected) */
}

/* batch decoder, one slice: headers + entropy of all its rows (no reconstruction) */
static int slice_entropy(slice_job *j, int s) {
    lp_ctx *c = j->c;
    uint32_t (*cnt)[NS] = c->wcnt[s];
    memset(c->wcnt[s], 0, sizeof c->wcnt[s]);
    if (!hdr_unpack(j, s, cnt)) return 0;
    hr_t hr = {j->hp, j->hp + j->hl, {0, 0, 0, 0}, 0, 0, 0, 0, {{0}, 0}};
    rd_t md;
    br_t lr = {j->lp, j->lp + j->ll, 0, 0, 0};
    if (!rd_init(&md, j->mp, j->mp + j->ml) || (j->hf && !hr_vinit(&hr))) return 0;
    int base = j->r0 * c->tx;
    for (int r = j->r0; r < j->r1; r++) {
        const int np = parse_row(c, &hr, r, j->r0, j->key, j->g, j->skipmap);
        if (np < 0) return 0;
        c->rowpay[r] = base;
        for (int g0 = 0; g0 < np; g0 += KT) {
            const int kk = np - g0 < KT ? np - g0 : KT;
            if (!decode_group(c, cnt, &md, c->fres + base + g0, kk) || !lsb_pass(&lr, c->fres + base + g0, kk)) return 0;
        }
        base += np;
    }
    return 1;
}
/* which skipped tiles of frame idx need a copy into a buffer holding frame 'holds'; then record its changes */
static void damage_frame(const lp_ctx *c, int64_t *lastchg, const uint8_t *skipmap, int64_t idx, int64_t holds, uint8_t *cpy) {
    const int nt = c->tx * c->ty;
    memset(cpy, 0, (size_t)nt / 8 + 1);
    for (int t = 0; t < nt; t++) {
        if (skipmap[t >> 3] >> (t & 7) & 1) { if (holds < 0 || lastchg[t] > holds) cpy[t >> 3] |= (uint8_t)(1u << (t & 7)); }
        else lastchg[t] = idx;
    }
}
/* last row of the reference that tile row ty reads (vectors are resolved by parse_row) */
static int ref_need(const lp_ctx *c, int ty, const uint8_t *skipmap) {
    int m = ty;
    const uint8_t (*hdr)[3] = (const uint8_t (*)[3])c->hbuf;
    for (int tx = 0; tx < c->tx; tx++) {
        const int t = ty * c->tx + tx;
        if (!(skipmap[t >> 3] >> (t & 7) & 1) && hdr[t][0] >> 4 == SPLIT_HDR) { /* split: each t-1 quarter */
            for (int q = 0; q < 4; q++) {
                const lp_quarter *Q = c->qd + (size_t)t * 4 + q;
                if ((Q->type != Q_MV && Q->type != Q_COLOC) || Q->ref) continue;
                const int y = clampi(ty * T + Q->dy + T - 1 + ((Q->fr & 12) ? QF_DN : 0), 0, c->ph - 1) / T;
                if (y > m) m = y;
            }
            continue;
        }
        const int y = clampi(ty * T + c->mvy[ty * c->tx + tx] + T - 1 + ((c->mfr[ty * c->tx + tx] & 12) ? QF_DN : 0), 0, c->ph - 1) / T;
        if (y > m) m = y;
    }
    return m;
}

static size_t dec_frame(lp_ctx *c, const uint8_t *in, size_t in_len, uint8_t *rgb, lp_batch *B, int bi) {
    const int ntiles = c->tx * c->ty;
    if (in_len < HDR_BYTES || in[0] != MAGIC0 || in[1] != MAGIC1 || in[2] != VERSION) return 0;
    if (!B && !frame_crc_ok(in, in_len)) return 0; /* batch: checked by the header scan */
    int key = in[3] & 1, w = in[4] | in[5] << 8, h = in[6] | in[7] << 8, hl = (in[3] >> 1) & 31;
    if (w != c->w || h != c->h || (!key && !c->have_ref && !B)) return 0;
    if ((in[3] & 0x80) && B) return 0;
    if (hl != c->hlog && (!key || !hist_alloc(c, hl))) return 0;
    if (key) hist_reset(c);
    int g[4];
    for (int i = 0; i < 4; i++) g[i] = get16s(in + 8 + 2 * i);
    if (key) { /* panel size for frames up to the next keyframe */
        const int P = g[0]; g[0] = 0;
        if (P < 0 || P > PAN_MAX || (P && B) || (P && !pan_alloc(c, P))) return 0;
        c->pan_P = P; c->pan_n = 0;
    }
    const uint8_t *p = in + HDR_BYTES, *end = in + in_len;
    if (key && !B) { /* value map: replaced on every keyframe (absent = none) */
        int vm = 0;
        if (in[3] & 0x80) {
            if (end - p < 1 || !(vm = p[0]) || vm > 7) return 0;
            p++;
            for (int ch = 0; ch < 3; ch++) if (vm >> ch & 1) {
                if (end - p < 32) return 0;
                memcpy(c->vbits[ch], p, 32); p += 32; vmap_build(c, ch);
            }
        }
        c->vmask = (uint8_t)vm;
    } else if (in[3] & 0x80) { /* maps changed mid-stream: kept mask (a subset) | extended << 3, new bitmaps */
        if (end - p < 1) return 0;
        const int nm = p[0] & 7, ext = p[0] >> 3, drop = c->vmask & ~nm;
        if ((nm & ~c->vmask) || ext > 7 || (ext & ~nm) || !(drop | ext)) return 0;
        p++;
        uint8_t nb[3][32];
        for (int ch = 0; ch < 3; ch++) if (ext >> ch & 1) {
            if (end - p < 32) return 0;
            int k = 0;
            for (int b = 0; b < 32; b++) { nb[ch][b] = p[b]; k += __builtin_popcount(p[b]); if (c->vbits[ch][b] & ~p[b]) return 0; }
            if (k > 256) return 0;
            p += 32;
        }
        vmap_change(c, drop, ext, (const uint8_t (*)[32])nb);
    }
    const uint8_t *skipmap;
    if (B) { skipmap = B->skbuf + (size_t)bi * ((size_t)(ntiles + 7) / 8); if (!(p = skm_skip(c, p, end))) return 0; }
    else { if (!skm_read(c, &p, end, c->pskip, c->skm, key)) return 0; skipmap = c->skm; }
    if ((size_t)(end - p) < 3) return 0;
    const size_t tl = (size_t)(p[0] | p[1] << 8);
    const int S = p[2] & 31, live = p[2] >> 5 & 1; /* bit 5: frame is live (joins the panel at its end) */
    if ((p[2] >> 6) || (live && (!c->pan_P || B))) return 0;
    p += 3;
    if (S < 1 || S > MAXS || S > c->ty || (size_t)(end - p) < tl || (size_t)(end - p) - tl < (size_t)S * 12) return 0;
    if (B) chain_step(B, bi, c, 0);
    else model_frame_start(c, key, 0);
    br_t tr = {p, p + tl, 0, 0, 0};
    if (!read_tables(c, &tr)) return 0;
    p += tl;
    slice_job *jobs = c->djobs;
    const uint8_t *q = p + (size_t)S * 12;
    for (int s = 0; s < S; s++, p += 12) {
        const size_t hf = get32(p) >> 31, hac = get32(p) >> 30 & 1, hl = get32(p) & 0x3FFFFFFF, ml = get32(p + 4), ll = get32(p + 8);
        if ((size_t)(end - q) < hl || (size_t)(end - q) - hl < ml || (size_t)(end - q) - hl - ml < ll) return 0;
        jobs[s] = (slice_job){c, q, q + hl, q + hl + ml, hl, ml, ll, slice_row(c->ty, s, S), slice_row(c->ty, s + 1, S), key, g, skipmap, rgb, 0, (int)hf, (int)hac};
        q += hl + ml + ll;
    }
    if (B) { /* batch: entropy of all slices and publish the counts; reconstruction is scheduled separately */
        int ok = 1;
        for (int s = 0; s < S && ok; s++) ok = slice_entropy(&jobs[s], s);
        memset(c->fc, 0, sizeof c->fc);
        for (int s = 0; s < S && ok; s++)
            for (int y = 0; y < NCTX; y++) for (int k = 0; k < NS; k++) c->fc[y][k] += c->wcnt[s][y][k];
        chain_put(B, bi, (const uint32_t (*)[NS])c->fc);
        if (!ok) return 0;
        for (int r = 0; r < c->ty; r++) c->rneed[r] = ref_need(c, r, skipmap) + 1;
        B->skm[bi] = skipmap; B->fS[bi] = S;
        return (size_t)(q - in);
    }
    { /* damage: cur holds frame cur_holds; lastchg is updated for this frame (undone below on failure: holds = -1) */
        damage_frame(c, c->lastchg, skipmap, (int64_t)c->fpos, c->cur_holds, c->cpy);
        c->cpyp = c->cpy; c->cur_holds = -1;
    }
    c->rsync = c->pool && S > 1;
    if (c->rsync) memset(c->rdone, 0, (size_t)c->ty * sizeof *c->rdone);
    pool_run(c->pool, slice_decode, jobs, S);
    c->rsync = 0;
    int ok = 1;
    for (int s = 0; s < S; s++) ok &= jobs[s].ok;
    if (!ok) return 0;
    memset(c->fc, 0, sizeof c->fc);
    for (int s = 0; s < S; s++)
        for (int y = 0; y < NCTX; y++) for (int k = 0; k < NS; k++) c->fc[y][k] += c->wcnt[s][y][k];
    const int64_t idx = (int64_t)c->fpos;
    model_frame_end(c, (const uint32_t (*)[NS])c->fc);
    if (!(in[3] & 0x40)) hist_update(c, c->cur, NULL, skipmap);
    pan_swap(c, key, idx, live);
    memcpy(c->pskip, c->skm, (size_t)(ntiles + 7) / 8);
    return (size_t)(q - in);
}
/* decoder entry: buffers on first use; a refused frame without a more specific reason is invalid data */
static size_t dec_one(lp_ctx *c, const uint8_t *in, size_t in_len, uint8_t *rgb) {
    c->err = LP_OK;
    if (!dec_alloc(c)) return 0;
    const size_t r = dec_frame(c, in, in_len, rgb, NULL, 0);
    if (!r && !c->err) c->err = LP_E_DATA;
    return r;
}
size_t lp_decode(lp_ctx *c, const uint8_t *in, size_t in_len, uint8_t *rgb) { c->dmg_out = c->dmg_ok = 0; return dec_one(c, in, in_len, rgb); }
size_t lp_decode_planes(lp_ctx *c, const uint8_t *in, size_t in_len, uint8_t *const planes[3]) {
    c->dmg_out = c->dmg_ok = 0;
    for (int k = 0; k < 3; k++) c->pl_out[k] = planes[k];
    c->pl_on = 1;
    const size_t r = dec_one(c, in, in_len, NULL);
    c->pl_on = 0;
    return r;
}
size_t lp_decode_damage(lp_ctx *c, const uint8_t *in, size_t in_len, uint8_t *rgb) {
    /* the buffer holds the previous output only after a successful lp_decode_damage into it */
    c->dmg_out = c->dmg_ok;
    const size_t r = dec_one(c, in, in_len, rgb);
    c->dmg_ok = r != 0; c->dmg_out = 0;
    return r;
}

/* ---------------- batch API ---------------- */
/* slot contexts for a batch (role 1 encoder, 2 decoder); returns how many are usable (<= F): decoder slots are
   counted against the limit (each ~ shared + decoder buffers) and stop where the next one would not fit */
static int slots_ready(lp_ctx *c, int F, int role) {
    if (c->nslot >= F) {
        for (int i = 0; i < F; i++) if (!(role == 1 ? enc_alloc(c->slot[i]) : dec_alloc(c->slot[i]))) return i;
        return F;
    }
    lp_ctx **sl = (lp_ctx **)realloc(c->slot, (size_t)F * sizeof *sl);
    if (!sl) return c->nslot < F ? c->nslot : F;
    c->slot = sl;
    lp_config sc = c->cfg;
    sc.threads = 1; sc.mem_limit = (size_t)-1;
    const msz_t m = msz_of(c->w, c->h);
    while (c->nslot < F) {
        if (role == 2 && (*c->mtot > c->mlimit || c->mlimit - *c->mtot < mem_shared(m) + mem_dec(m))) break;
        lp_ctx *x = lp_create_cfg(c->w, c->h, &sc);
        if (!x) break;
        *c->mtot += x->mem; x->mtot = c->mtot; x->mlimit = role == 2 ? c->mlimit : (size_t)-1;
        c->slot[c->nslot++] = x;
    }
    int k = 0;
    while (k < c->nslot && k < F && (role == 1 ? enc_alloc(c->slot[k]) : dec_alloc(c->slot[k]))) k++;
    return k;
}
/* slots: threads + 4. Run-ahead: fast threads keep claiming frames while a slow one is in flight (measured:
   +0 -> +4 slots = decode +25..70%, +8 no better; ~18 MiB per slot at 1080p) */
static int batch_frames(const lp_ctx *c) { return c->pool && c->cfg.threads > 1 && !c->hlog && !c->cfg.hist && !c->vmask && !c->pan_P ? c->cfg.threads + 4 : 1; }
static void batch_free(lp_batch *B) {
    free(B->key); free(B->klast); free(B->cnts); free(B->scnt); free(B->cready); free(B->rows); free(B->fail); free(B->done); free(B->loaded);
    free(B->skm); free(B->fS); free(B->estate); free(B->rbusy); free(B->ownref); free(B->cpyrows); free(B->skbuf); free(B);
}
static lp_batch *batch_new(lp_ctx *c, int n, int role) {
    lp_batch *B = (lp_batch *)calloc(1, sizeof *B);
    if (!B) return NULL;
    B->par = c; B->n = n; B->F = slots_ready(c, batch_frames(c), role); B->a0 = c->fpos;
    if (B->F < 2) { free(B); return NULL; } /* memory allows one frame in flight: the serial calls */
    B->key = (uint8_t *)calloc((size_t)n, 1);
    B->klast = (int *)calloc((size_t)n, sizeof(int));
    B->cnts = malloc((size_t)n * sizeof *B->cnts); B->scnt = malloc((size_t)n * sizeof *B->scnt);
    B->cready = (int *)calloc((size_t)n, sizeof(int)); B->rows = (int *)calloc((size_t)n, sizeof(int));
    B->fail = (int *)calloc((size_t)n, sizeof(int)); B->done = (int *)calloc((size_t)n, sizeof(int));
    B->loaded = (int *)calloc((size_t)n, sizeof(int));
    B->skm = (const uint8_t **)calloc((size_t)n, sizeof *B->skm); B->fS = (int *)calloc((size_t)n, sizeof(int));
    B->estate = (int *)calloc((size_t)n, sizeof(int)); B->rbusy = (int *)calloc((size_t)n, sizeof(int));
    B->ownref = (uint8_t **)calloc((size_t)B->F, sizeof *B->ownref);
    memcpy(B->ipend, c->pend, sizeof B->ipend);
    memcpy(B->mcnt, c->cnt, sizeof B->mcnt);
    B->pos = -1; B->pos_end = 1;
#ifdef LP_THREADS
    pthread_mutex_init(&B->mu, NULL); pthread_cond_init(&B->cv, NULL);
#endif
    if (!B->key || !B->klast || !B->cnts || !B->scnt || !B->cready || !B->rows || !B->fail || !B->done || !B->loaded || !B->skm || !B->fS ||
        !B->estate || !B->rbusy || !B->ownref) {
        batch_free(B);
        return NULL;
    }
    return B;
}
static void batch_keys(lp_batch *B) {
    for (int i = 0, k = -1; i < B->n; i++) { if (B->key[i]) k = i; B->klast[i] = k; }
}
/* parent state = as if the batch had been coded by the serial calls */
static void batch_end(lp_batch *B) {
    lp_ctx *c = B->par;
    const int n = B->n;
    B_LOCK(B);
    while (B->adv) B_WAIT(B);
    chain_add_end(B, n - 1, B->mcnt); /* pos == n - 1: every frame stepped */
    B_UNLOCK(B);
    memcpy(c->cnt, B->mcnt, sizeof c->cnt);
    for (int f = n - LP_DELAY; f < n; f++) {
        uint32_t (*q)[NS] = c->pend[(B->a0 + (uint64_t)(f + LP_DELAY)) % LP_DELAY];
        if (B->klast[n - 1] >= 0 && f < B->klast[n - 1]) memset(q, 0, sizeof c->pend[0]);
        else if (f >= 0) memcpy(q, B->cnts[f], sizeof c->pend[0]);
    }
    c->fpos = B->a0 + (uint64_t)n;
    c->have_ref = 1;
#ifdef LP_THREADS
    pthread_mutex_destroy(&B->mu); pthread_cond_destroy(&B->cv);
#endif
    batch_free(B);
}
/* a slot is reused by frame i only once frame i - F has finished with it (jobs are claimed in order, but a
   fast thread can claim i while a slow one still runs i - F) */
static void slot_acquire(lp_batch *B, int i) { /* encoder: frame i-F+1 also reads the slot (its reference) */
    if (i < B->F) return;
    B_LOCK(B);
    while (!B->done[i - B->F] || !B->done[i - B->F + 1]) B_WAIT(B);
    B_UNLOCK(B);
}
static void slot_release(lp_batch *B, int i) { B_LOCK(B); B->done[i] = 1; B_BCAST(B); B_UNLOCK(B); }
static void enc_batch_job(void *arg, int i) {
    lp_batch *B = (lp_batch *)arg;
    lp_ctx *c = B->par->slot[i % B->F], *p = B->par;
    const int k = i ? B->klast[i - 1] : -1;
    slot_acquire(B, i);
    c->frame_no = k >= 0 ? i - k : p->frame_no + i;
    B->len[i] = enc_frame(c, B->rgb[i], i ? B->rgb[i - 1] : NULL, B->out[i], B->st ? &B->st[i] : NULL, B, i);
    slot_release(B, i);
}
static size_t enc_frames_impl(lp_ctx *c, const uint8_t *const *rgb, int n, uint8_t *const *out, size_t *len, lp_stats *st);
size_t lp_encode_frames(lp_ctx *c, const uint8_t *const *rgb, int n, uint8_t *const *out, size_t *len, lp_stats *st) {
    size_t total = 0;
    for (int i = 0; i < n; i += LP_BATCH_MAX)
        total += enc_frames_impl(c, rgb + i, n - i < LP_BATCH_MAX ? n - i : LP_BATCH_MAX, out + i, len + i, st ? st + i : NULL);
    return total;
}
static size_t enc_frames_impl(lp_ctx *c, const uint8_t *const *rgb, int n, uint8_t *const *out, size_t *len, lp_stats *st) {
    size_t total = 0;
    if (n <= 0) return 0;
    if (c->cfg.vmap >= 0 && !c->have_ref && batch_frames(c) > 1) { /* keyframe: the value-map decision is serial */
        total += len[0] = lp_encode(c, rgb[0], out[0], st ? &st[0] : NULL);
        if (n == 1) return total;
        return total + enc_frames_impl(c, rgb + 1, n - 1, out + 1, len + 1, st ? st + 1 : NULL);
    }
    if (!enc_alloc(c)) return 0;
    lp_batch *B = batch_frames(c) > 1 && !c->enc_P ? batch_new(c, n, 1) : NULL;
    if (!B) { /* one frame at a time (history store, value map or panel on) */
        for (int i = 0; i < n; i++) total += len[i] = lp_encode(c, rgb[i], out[i], st ? &st[i] : NULL);
        return total;
    }
    B->rgb = rgb; B->out = out; B->len = len; B->st = st;
    B->key[0] = (uint8_t)!c->have_ref;
    batch_keys(B);
    { /* decision costs of the batch's first frames: the model serial coding would start frame 0 with */
        lp_ctx *x = c->slot[0];
        if (B->key[0]) model_prior(x);
        else for (int q = 0; q < NCTX; q++) for (int y = 0; y < NS; y++) x->cnt[q][y] = (c->cnt[q][y] + 1) >> 1;
        model_renorm(x, 1);
    }
    for (int f = 0; f < B->F; f++) { /* slots start from the parent's decision state */
        lp_ctx *x = c->slot[f];
        if (f) memcpy(x->cost, c->slot[0]->cost, sizeof x->cost);
        x->dom_x = c->dom_x; x->dom_y = c->dom_y; x->cc_prev_pct = c->cc_prev_pct;
        memcpy(x->pkind, c->pkind, (size_t)c->tx * c->ty);
    }
    pool_run(c->pool, enc_batch_job, B, n);
    lp_ctx *last = c->slot[(n - 1) % B->F];
    load_padded(c, rgb[n - 1]);
    { uint8_t *t = c->ref; c->ref = c->cur; c->cur = t; }
    c->gpr_ok = 0; c->pc_ok = 0; /* the parent's carried spectra are stale after a batch */
    c->dom_x = last->dom_x; c->dom_y = last->dom_y; c->cc_prev_pct = last->cc_prev_pct;
    memcpy(c->pkind, last->pkind, (size_t)c->tx * c->ty);
    memcpy(c->pskip, last->skm, (size_t)(c->tx * c->ty + 7) / 8);
    c->frame_no = B->klast[n - 1] >= 0 ? n - B->klast[n - 1] : c->frame_no + n;
    batch_end(B);
    for (int i = 0; i < n; i++) total += len[i];
    return total;
}
/* reconstruct rows r0..r1-1 of frame i (its E task is done, the reference rows they read are ready) */
static void dec_recon(lp_batch *B, int i, int r0, int r1) {
    lp_ctx *c = B->par->slot[i % B->F];
    const int S = B->fS[i];
    for (int r = r0; r < r1; r++) {
        recon_row(c, r, slice_row(c->ty, slice_of(c->ty, r, S), S) * T, B->skm[i], (const uint8_t (*)[3])c->hbuf);
        const int y1 = (r + 1) * T < c->h ? (r + 1) * T : c->h;
        for (int y = r * T; y < y1; y++) memcpy(B->rgbo[i] + (size_t)y * c->w * 3, c->cur + (size_t)y * c->stride, (size_t)c->w * 3);
    }
}
static void dec_entropy_task(lp_batch *B, int i) {
    lp_ctx *c = B->par->slot[i % B->F];
    c->ref = B->key[i] ? B->ownref[i % B->F] : i ? B->par->slot[(i - 1) % B->F]->cur : B->par->ref;
    c->have_ref = !B->key[i];
    c->cpyp = B->cpyrows + (size_t)i * B->cpyb;
    if (dec_frame(c, B->in[i], B->inlen[i], B->rgbo[i], B, i) != B->inlen[i]) { /* as lp_decode: all bytes consumed */
        B_LOCK(B);
        const int stepped = B->pos >= i, put = B->cready[i];
        B->fail[i] = 1;
        B_UNLOCK(B);
        if (!stepped) chain_step(B, i, c, 0);
        if (!put) { memset(c->fc, 0, sizeof c->fc); chain_put(B, i, (const uint32_t (*)[NS])c->fc); }
    }
}
#define RCHUNK 4 /* tile rows per reconstruction task */
/* worker: take the oldest reconstruction chunk whose reference rows are done, else the next entropy task;
   no task ever blocks inside (dependencies are checked when it is taken) */
static void dec_worker(void *arg, int w) {
    lp_batch *B = (lp_batch *)arg;
    const int ty = B->par->ty, m = B->n, F = B->F;
    (void)w;
    B_LOCK(B);
    while (B->ndone < m) {
        int task = 0, fi = -1, ra = 0, rb = 0;
        for (int i = B->rlo; i < B->next_e && !task; i++) {
            if (B->estate[i] != 2 || B->rbusy[i] || B->rows[i] >= ty) continue;
            const lp_ctx *c = B->par->slot[i % F];
            const int indep = B->key[i] || i == 0, have = indep ? ty : B->rows[i - 1];
            int e = B->rows[i];
            while (e < ty && e - B->rows[i] < RCHUNK && (indep || c->rneed[e] <= have)) e++;
            if (e > B->rows[i]) { task = 2; fi = i; ra = B->rows[i]; rb = e; }
        }
        if (!task && B->next_e < m) {
            const int j = B->next_e;
            const int slot_free = j < F || (B->rows[j - F] >= ty && B->rows[j - F + 1] >= ty);
            const int chain_ok = B->pos >= j || j - 1 - LP_DELAY < B->cprefix; /* chain_step(j) will not wait */
            if (slot_free && chain_ok) { task = 1; fi = j; B->next_e++; B->estate[j] = 1; }
        }
        if (!task) { B_WAIT(B); continue; }
        if (task == 2) B->rbusy[fi] = 1;
        B_UNLOCK(B);
        if (task == 1) dec_entropy_task(B, fi);
        else dec_recon(B, fi, ra, rb);
        B_LOCK(B);
        if (task == 1) {
            B->estate[fi] = 2;
            if (B->fail[fi]) { B->rows[fi] = ty; B->ndone++; }
        } else {
            B->rows[fi] = rb; B->rbusy[fi] = 0;
            if (rb == ty) B->ndone++;
        }
        while (B->rlo < m && B->rows[B->rlo] >= ty) B->rlo++;
        B_BCAST(B);
    }
    B_BCAST(B);
    B_UNLOCK(B);
}
static int dec_frames_impl(lp_ctx *c, const uint8_t *const *in, const size_t *len, int n, uint8_t *const *rgb);
int lp_decode_frames(lp_ctx *c, const uint8_t *const *in, const size_t *len, int n, uint8_t *const *rgb) {
    int done = 0;
    while (done < n) {
        const int k = n - done < LP_BATCH_MAX ? n - done : LP_BATCH_MAX;
        c->err = LP_OK;
        const int r = dec_frames_impl(c, in + done, len + done, k, rgb + done);
        done += r;
        if (r < k) { if (!c->err) c->err = LP_E_DATA; break; }
    }
    return done;
}
static int dec_frames_impl(lp_ctx *c, const uint8_t *const *in, const size_t *len, int n, uint8_t *const *rgb) {
    c->dmg_ok = 0;
    int m = 0; /* frames with a valid header, in order */
    for (; m < n; m++) {
        const uint8_t *h = in[m];
        if (len[m] < HDR_BYTES || h[0] != MAGIC0 || h[1] != MAGIC1 || h[2] != VERSION) break;
        if ((h[4] | h[5] << 8) != c->w || (h[6] | h[7] << 8) != c->h) break;
        if (!(h[3] & 1) && !m && !c->have_ref) break;
        if (len[m] < HDR_BYTES + 1 + 3) break;
        if (!frame_crc_ok(h, len[m])) break;
    }
    int hist_on = c->hlog;
    for (int i = 0; i < m; i++) hist_on |= ((in[i][3] >> 1) & 31) | (in[i][3] & 0x80) | ((in[i][3] & 1) && (in[i][8] | in[i][9]));
    if (!m) return 0;
    if (!dec_alloc(c)) return 0;
    lp_batch *B = batch_frames(c) > 1 && m > 1 && !hist_on ? batch_new(c, m, 2) : NULL;
    if (!B) {
        for (int i = 0; i < m; i++) if (lp_decode(c, in[i], len[i], rgb[i]) != len[i]) return i;
        return m;
    }
    const size_t nbm = (size_t)(c->tx * c->ty + 7) / 8;
    if (!(B->skbuf = (uint8_t *)malloc((size_t)m * nbm))) { batch_free(B); return 0; }
    for (int i = 0; i < m; i++) { /* skip maps in order: each one's context is the map before it */
        const uint8_t *sp = in[i] + HDR_BYTES;
        if (!skm_read(c, &sp, in[i] + len[i], i ? B->skbuf + (size_t)(i - 1) * nbm : c->pskip, B->skbuf + (size_t)i * nbm, in[i][3] & 1)) {
            batch_free(B); /* serial decode stops at the bad frame */
            for (int k = 0; k < m; k++) if (lp_decode(c, in[k], len[k], rgb[k]) != len[k]) return k;
            return m;
        }
    }
    B->in = in; B->inlen = len; B->rgbo = rgb;
    for (int i = 0; i < m; i++) B->key[i] = in[i][3] & 1;
    batch_keys(B);
    for (int f = 0; f < B->F; f++) B->ownref[f] = c->slot[f]->ref;
    B->cpyb = (size_t)(c->tx * c->ty) / 8 + 1;
    B->cpyrows = (uint8_t *)malloc((size_t)m * B->cpyb);
    if (!B->cpyrows) { batch_free(B); return 0; } /* parent state untouched */
    for (int i = 0; i < m; i++) { /* frame i lands in slot i % F, which holds frame i - F (or its last one) */
        const int64_t holds = i >= B->F ? (int64_t)(B->a0 + (uint64_t)(i - B->F)) : c->slot[i]->cur_holds;
        damage_frame(c, c->lastchg, B->skbuf + (size_t)i * nbm, (int64_t)(B->a0 + (uint64_t)i), holds, B->cpyrows + (size_t)i * B->cpyb);
    }
    pool_run(c->pool, dec_worker, B, c->cfg.threads);
    for (int f = 0; f < B->F; f++) c->slot[f]->ref = B->ownref[f];
    for (int i = m - B->F < 0 ? 0 : m - B->F; i < m; i++) /* what each slot holds now */
        c->slot[i % B->F]->cur_holds = B->fail[i] ? -1 : (int64_t)(B->a0 + (uint64_t)i);
    int ok = 0;
    while (ok < m && !B->fail[ok]) ok++;
    memcpy(c->ref, c->slot[(m - 1) % B->F]->cur, c->stride * (size_t)c->ph);
    c->ref_holds = (int64_t)(B->a0 + (uint64_t)m - 1);
    memcpy(c->pskip, B->skbuf + (size_t)(m - 1) * nbm, nbm);
    batch_end(B);
    return ok;
}

static int slices_alloc(lp_ctx *c, int role) {
    if (role == 2) return c->djobs || (c->djobs = (slice_job *)mx(c, MAXS * sizeof *c->djobs, 1, MX_CHK));
    c->es = (enc_slice *)mx(c, MAXS * sizeof *c->es, 1, MX_ENC);
    c->ejobs = (enc_job *)mx(c, MAXS * sizeof *c->ejobs, 1, MX_ENC);
    if (!c->es || !c->ejobs) return 0;
    for (int s = 0; s < MAXS; s++) {
        c->es[s].rowres = mx(c, (size_t)c->tx * sizeof *c->es[s].rowres, 0, MX_ENC);
        c->es[s].hist = (uint16_t *)mx(c, 256 * 256 * sizeof *c->es[s].hist, 0, MX_ENC);
        if (!c->es[s].rowres || !c->es[s].hist) return 0;
    }
    return 1;
}
static void slices_free(lp_ctx *c) {
    if (c->es) for (int s = 0; s < MAXS; s++) { free(c->es[s].rowres); free(c->es[s].hist); }
    free(c->es); free(c->ejobs); free(c->djobs);
}
