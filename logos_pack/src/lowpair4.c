/* lowpair4: low pair with static tables and kernel tiles (format and model in include/lowpair4.h; spec §77) */
#include "lowpair4.h"
#include <stdlib.h>
#include <string.h>

#define TS 16                     /* activity tiles */
#define KB 8                      /* kernel tiles */
#define NF 2048                   /* fine contexts */
#define NC 256                    /* coarse contexts */
#define TB 12                     /* table precision: entries sum to 4096 */
#define Q16 65536u
#define NB 10                     /* table precisions 2^3 .. 2^12 */

typedef uint64_t tab4;            /* cumulative table: c1 | c2 << 16 | c3 << 32 (c1 = e0, c2 = e0 + e1, c3 = e0 + e1 + e2) */
typedef uint16_t ent4[4];         /* table entries */
typedef struct {                  /* one table record */
    ent4 rel[8];
    uint8_t ccls[NC]; ent4 cq[NC];
    uint8_t fmode[NF], fb[NF], fpr[NF]; ent4 fq[NF];
} tdesc;
typedef struct { uint32_t f[12], tot; int n; } amodel;   /* small adaptive model (table records, kernel map) */
#define AM_INC 24u
#define AM_LIMIT 4096u

struct lowpair4 {
    uint32_t w, h, tw, th, kw, kh, bh, nb;   /* bh: band rows (a multiple of 16), nb: bands */
    int has_prev, has_table, raw, anyk;
    size_t rawb, pb, nbcap;
    uint8_t *prev, *tk, *km, *buf;
    uint16_t *rows, *ctx;                /* decoder: 4 rows of w per band; encoder: context per sample */
    const uint8_t **bp; size_t *bl;      /* decoder: band streams */
    tab4 st[NF];                         /* current tables (cumulative) */
    ent4 cur[NF], nxt[NF];               /* current tables (entries), scratch */
    tdesc d;
    uint64_t (*cn)[4], (*ck)[4], (*cc)[4];   /* encoder counts: this frame (coded, kernel), work */
    ent4 (*fq)[NB], (*cp)[NB]; uint64_t (*od)[NB], *kd; uint8_t (*ep)[NB];   /* encoder: table builder scratch */
    uint32_t l2[4097];                   /* log2(q) in Q16, q = 1..4096 */
    lowpair4_stats last;
};

/* 2^(5k/64) in Q16, k = 0..63: activity bin thresholds (as lowpair.c) */
static const uint32_t ACT_T[64] = {
    65536u, 69183u, 73032u, 77096u, 81386u, 85915u, 90696u, 95743u,
    101070u, 106694u, 112631u, 118899u, 125515u, 132499u, 139872u, 147655u,
    155872u, 164545u, 173701u, 183367u, 193571u, 204342u, 215712u, 227716u,
    240387u, 253763u, 267884u, 282791u, 298527u, 315138u, 332674u, 351186u,
    370728u, 391357u, 413134u, 436123u, 460391u, 486010u, 513054u, 541603u,
    571740u, 603555u, 637140u, 672593u, 710020u, 749529u, 791237u, 835265u,
    881744u, 930809u, 982604u, 1037281u, 1095000u, 1155932u, 1220254u, 1288155u,
    1359835u, 1435503u, 1515382u, 1599706u, 1688722u, 1782691u, 1881889u, 1986607u};

/* ---- integer helpers ---- */
static uint32_t lg16(uint64_t v) {   /* floor(log2(v) x 2^16) for v >= 1, integer only (repeated squaring) */
    int ip = 0; while (ip < 63 && (v >> (ip + 1))) ip++;
    uint64_t m = ip >= 31 ? v >> (ip - 31) : v << (31 - ip);   /* Q31 mantissa in [1, 2) */
    uint32_t f = 0;
    for (int i = 0; i < 16; i++) { m = (m * m) >> 31; f <<= 1; if (m >> 32) { m >>= 1; f |= 1; } }
    return (uint32_t)ip << 16 | f;
}
static void qz(const uint64_t *c, int b, uint16_t *q) {   /* rescale counts to entries summing to 2^b (header) */
    const uint64_t T = 1ull << b, n = c[0] + c[1] + c[2] + c[3];
    if (!n) { for (int s = 0; s < 4; s++) q[s] = (uint16_t)(T / 4); return; }
    int64_t sum = 0; int mx = 0;
    for (int s = 0; s < 4; s++) {
        uint64_t v = (c[s] * T + n / 2) / n; if (v < 1) v = 1;
        q[s] = (uint16_t)v; sum += (int64_t)v; if (q[s] > q[mx]) mx = s;
    }
    const int64_t fix = (int64_t)q[mx] + (int64_t)T - sum;
    if (fix < 1) { for (int s = 0; s < 4; s++) q[s] = (uint16_t)(T / 4); return; }
    q[mx] = (uint16_t)fix;
}
static void qz16(const uint16_t *e, int b, uint16_t *q) { const uint64_t c[4] = {e[0], e[1], e[2], e[3]}; qz(c, b, q); }
static inline tab4 cum4(const uint16_t *e) { return (tab4)e[0] | (tab4)(e[0] + e[1]) << 16 | (tab4)(e[0] + e[1] + e[2]) << 32; }
static inline int coarse_of(int i) { return ((i >> 8) * 4 + ((i >> 3) & 3)) * 8 + (i & 7); }
static inline int medi(int a, int b, int c) { const int mx = a > b ? a : b, mn = a < b ? a : b, g = a + b - c, t = g < mx ? g : mx; return t > mn ? t : mn; }
static inline int clamp7(int r) { return r < 0 ? 0 : r > 7 ? 7 : r; }

static void am_init(amodel *m, int n) { m->n = n; for (int s = 0; s < n; s++) m->f[s] = 1; m->tot = (uint32_t)n; }
static void am_upd(amodel *m, int s) {
    m->f[s] += AM_INC; m->tot += AM_INC;
    if (m->tot > AM_LIMIT) { m->tot = 0; for (int i = 0; i < m->n; i++) { m->f[i] = (m->f[i] + 1) >> 1; m->tot += m->f[i]; } }
}

/* ---- range coder (32-bit range, 64-bit low with carry propagation) ---- */
typedef struct { uint64_t low; uint32_t range; uint8_t cache; uint64_t csize; uint8_t *p, *end; int over; } rce;
typedef struct { uint32_t range, code; const uint8_t *p, *end; int over; } rcd;
static void rce_init(rce *e, uint8_t *p, size_t cap) { e->low = 0; e->range = 0xFFFFFFFFu; e->cache = 0; e->csize = 1; e->p = p; e->end = p + cap; e->over = 0; }
static inline void rce_shift(rce *e) {
    if ((uint32_t)e->low < 0xFF000000u || (e->low >> 32)) {
        const uint8_t carry = (uint8_t)(e->low >> 32); uint8_t t = e->cache;
        do { if (e->p < e->end) *e->p++ = (uint8_t)(t + carry); else e->over = 1; t = 0xFF; } while (--e->csize);
        e->cache = (uint8_t)(e->low >> 24);
    }
    e->csize++; e->low = (uint32_t)((uint32_t)e->low << 8);
}
static inline void rce_norm(rce *e) { while (e->range < (1u << 24)) { e->range <<= 8; rce_shift(e); } }
static void rce_flush(rce *e) { for (int i = 0; i < 5; i++) rce_shift(e); }
static inline uint8_t rcd_byte(rcd *d) { if (d->p < d->end) return *d->p++; d->over = 1; return 0; }
static void rcd_init(rcd *d, const uint8_t *p, size_t n) {
    d->p = p; d->end = p + n; d->over = 0; d->range = 0xFFFFFFFFu; d->code = 0;
    for (int i = 0; i < 5; i++) d->code = d->code << 8 | rcd_byte(d);
}
static inline void rcd_norm(rcd *d) { while (d->range < (1u << 24)) { d->range <<= 8; d->code = d->code << 8 | rcd_byte(d); } }
/* static tables: r = range >> 12 */
static inline void put_s(rce *e, tab4 c, int s) {
    const uint32_t r = e->range >> TB, lo = s ? (uint32_t)(c >> 16 * (s - 1)) & 0xFFFFu : 0, hi = s < 3 ? (uint32_t)(c >> 16 * s) & 0xFFFFu : 1u << TB;
    e->low += (uint64_t)r * lo; e->range = r * (hi - lo); rce_norm(e);
}
static inline int get_s(rcd *d, tab4 c) {
    const uint32_t r = d->range >> TB;
    uint32_t b[5]; b[0] = 0; b[1] = r * (uint32_t)(c & 0xFFFF); b[2] = r * (uint32_t)(c >> 16 & 0xFFFF); b[3] = r * (uint32_t)(c >> 32 & 0xFFFF); b[4] = r << TB;
    const int s = (d->code >= b[1]) + (d->code >= b[2]) + (d->code >= b[3]);   /* branchless: the low pair is near random */
    d->code -= b[s]; d->range = b[s + 1] - b[s]; rcd_norm(d);
    return s;
}
/* raw values and bits */
static void put_raw(rce *e, uint32_t v, int bits) { const uint32_t r = e->range >> bits; e->low += (uint64_t)r * v; e->range = r; rce_norm(e); }
static uint32_t get_raw(rcd *d, int bits) {
    const uint32_t r = d->range >> bits; uint32_t v = d->code / r;
    if (v >> bits) { v = (1u << bits) - 1; d->over = 1; }
    d->code -= r * v; d->range = r; rcd_norm(d);
    return v;
}
/* adaptive small models (division: rare symbols) */
static void put_am(rce *e, amodel *m, int s) {
    uint32_t lo = 0; for (int i = 0; i < s; i++) lo += m->f[i];
    const uint32_t r = e->range / m->tot; e->low += (uint64_t)r * lo; e->range = r * m->f[s]; rce_norm(e);
    am_upd(m, s);
}
static int get_am(rcd *d, amodel *m) {
    const uint32_t r = d->range / m->tot; uint32_t v = d->code / r;
    if (v >= m->tot) { v = m->tot - 1; d->over = 1; }
    int s = 0; uint32_t lo = 0;
    while (lo + m->f[s] <= v) lo += m->f[s++];
    d->code -= r * lo; d->range = r * m->f[s]; rcd_norm(d);
    am_upd(m, s);
    return s;
}
/* Elias gamma of zigzag(v) (bits through the coder, equiprobable) */
static void put_eg(rce *e, int v) {
    const uint32_t z = (v >= 0 ? 2u * (uint32_t)v : 2u * (uint32_t)(-v) - 1) + 1;
    int n = 0; while (z >> (n + 1)) n++;
    for (int i = 0; i < n; i++) put_raw(e, 0, 1);
    for (int i = n; i >= 0; i--) put_raw(e, z >> i & 1, 1);
}
static int get_eg(rcd *d) {
    int n = 0; while (!get_raw(d, 1)) if (++n > 14) { d->over = 1; return 0; }
    uint32_t z = 1; for (int i = 0; i < n; i++) z = z << 1 | get_raw(d, 1);
    z -= 1;
    return z & 1 ? -(int)((z + 1) >> 1) : (int)(z >> 1);
}
static uint32_t eg_bits(int v) { const uint32_t z = (v >= 0 ? 2u * (uint32_t)v : 2u * (uint32_t)(-v) - 1) + 1; int n = 0; while (z >> (n + 1)) n++; return (uint32_t)(2 * n + 1); }

/* ---- table records ---- */
/* resolved tables from a record: coarse (entries, 12-bit) into cq12, fine into out; prev = current tables or NULL */
static void expand(const uint16_t *q, int b, uint16_t *o) { for (int s = 0; s < 4; s++) o[s] = (uint16_t)(q[s] << (TB - b)); }
static void resolve(const tdesc *t, const ent4 *prev, ent4 *cq12, ent4 *out) {
    for (int c = 0; c < NC; c++) { if (t->ccls[c]) expand(t->cq[c], t->ccls[c] + 2, cq12[c]); else memcpy(cq12[c], t->rel[c & 7], sizeof(ent4)); }
    for (int i = 0; i < NF; i++) {
        if (t->fmode[i] == 0) memcpy(out[i], cq12[coarse_of(i)], sizeof(ent4));
        else if (t->fmode[i] == 1) memcpy(out[i], prev[i], sizeof(ent4));
        else expand(t->fq[i], t->fb[i], out[i]);
    }
}
static void put_table(rce *e, const tdesc *t, const ent4 *prev) {
    ent4 cq12[NC]; amodel mc, mm[3], mb, mp;
    am_init(&mc, 11); for (int i = 0; i < 3; i++) am_init(&mm[i], 3); am_init(&mb, 10); am_init(&mp, 2);
    for (int r = 0; r < 8; r++) for (int s = 0; s < 3; s++) put_raw(e, t->rel[r][s], TB);
    for (int c = 0; c < NC; c++) {
        put_am(e, &mc, t->ccls[c]);
        if (!t->ccls[c]) { memcpy(cq12[c], t->rel[c & 7], sizeof(ent4)); continue; }
        const int b = t->ccls[c] + 2; uint16_t pr[4]; qz16(t->rel[c & 7], b, pr);
        for (int s = 0; s < 3; s++) put_eg(e, (int)t->cq[c][s] - pr[s]);
        expand(t->cq[c], b, cq12[c]);
    }
    int pm = 0;
    for (int i = 0; i < NF; i++) {
        const int m = t->fmode[i]; put_am(e, &mm[pm], m); pm = m;
        if (m != 2) continue;
        const int b = t->fb[i]; put_am(e, &mb, b - 3);
        if (prev) put_am(e, &mp, t->fpr[i]);
        uint16_t pr[4]; qz16(t->fpr[i] ? prev[i] : cq12[coarse_of(i)], b, pr);
        for (int s = 0; s < 3; s++) put_eg(e, (int)t->fq[i][s] - pr[s]);
    }
}
static int read_q(rcd *d, const uint16_t *pr, int b, uint16_t *q) {   /* 3 differences; 1 ok */
    const int T = 1 << b; int sum = 0;
    for (int s = 0; s < 3; s++) { const int v = pr[s] + get_eg(d); if (v < 1 || v >= T) return 0; q[s] = (uint16_t)v; sum += v; }
    if (sum > T - 1) return 0;
    q[3] = (uint16_t)(T - sum);
    return !d->over;
}
static int get_table(rcd *d, tdesc *t, const ent4 *prev, ent4 *cq12) {   /* 1 ok */
    amodel mc, mm[3], mb, mp;
    am_init(&mc, 11); for (int i = 0; i < 3; i++) am_init(&mm[i], 3); am_init(&mb, 10); am_init(&mp, 2);
    for (int r = 0; r < 8; r++) {
        uint32_t sum = 0;
        for (int s = 0; s < 3; s++) { const uint32_t v = get_raw(d, TB); if (!v) return 0; t->rel[r][s] = (uint16_t)v; sum += v; }
        if (sum > (1u << TB) - 1) return 0;
        t->rel[r][3] = (uint16_t)((1u << TB) - sum);
    }
    for (int c = 0; c < NC; c++) {
        const int k = get_am(d, &mc); t->ccls[c] = (uint8_t)k;
        if (!k) { memcpy(cq12[c], t->rel[c & 7], sizeof(ent4)); continue; }
        uint16_t pr[4]; qz16(t->rel[c & 7], k + 2, pr);
        if (!read_q(d, pr, k + 2, t->cq[c])) return 0;
        expand(t->cq[c], k + 2, cq12[c]);
    }
    int pm = 0;
    for (int i = 0; i < NF; i++) {
        const int m = get_am(d, &mm[pm]); pm = m; t->fmode[i] = (uint8_t)m;
        if (m == 1 && !prev) return 0;
        if (m != 2) continue;
        const int b = get_am(d, &mb) + 3; t->fb[i] = (uint8_t)b;
        t->fpr[i] = (uint8_t)(prev ? get_am(d, &mp) : 0);
        uint16_t pr[4]; qz16(t->fpr[i] ? prev[i] : cq12[coarse_of(i)], b, pr);
        if (!read_q(d, pr, b, t->fq[i])) return 0;
    }
    return !d->over;
}

/* ---- plane state ---- */
size_t lowpair4_cap(uint32_t w, uint32_t h) { return 5 + ((size_t)w * h + 3) / 4; }   /* coded planes are kept only below raw */
#define BAND_SAMPLES 262144u   /* default band: about 256K samples (2-3 ms of decode), a multiple of 16 rows */
static uint32_t default_band_rows(uint32_t w) {
    const uint32_t r = (BAND_SAMPLES / w + TS - 1) / TS * TS;
    return r < TS ? TS : r > 255 * TS ? 255 * TS : r;
}
lowpair4 *lowpair4_create(uint32_t w, uint32_t h) {
    if (!w || !h) return NULL;
    lowpair4 *s = (lowpair4 *)calloc(1, sizeof *s);
    if (!s) return NULL;
    const size_t n = (size_t)w * h;
    s->w = w; s->h = h; s->tw = (w + TS - 1) / TS; s->th = (h + TS - 1) / TS; s->kw = (w + KB - 1) / KB; s->kh = (h + KB - 1) / KB;
    s->rawb = (n + 3) / 4; s->bh = default_band_rows(w);
    s->prev = (uint8_t *)malloc(n); s->tk = (uint8_t *)malloc((size_t)s->tw * s->th); s->km = (uint8_t *)calloc((size_t)s->kw * s->kh, 1);
    if (!s->prev || !s->tk || !s->km) { lowpair4_destroy(s); return NULL; }
    for (uint32_t q = 1; q <= 4096; q++) s->l2[q] = lg16(q);
    lowpair4_restart(s);
    return s;
}
void lowpair4_destroy(lowpair4 *s) {
    if (!s) return;
    free(s->prev); free(s->tk); free(s->km); free(s->buf); free(s->rows); free(s->ctx); free((void *)s->bp); free(s->bl);
    free(s->cn); free(s->ck); free(s->cc); free(s->fq); free(s->cp); free(s->od); free(s->kd); free(s->ep); free(s);
}
void lowpair4_restart(lowpair4 *s) { s->has_prev = 0; s->has_table = 0; }
void lowpair4_set_band_rows(lowpair4 *s, uint32_t rows) {
    if (!rows) rows = default_band_rows(s->w);
    rows = (rows + TS - 1) / TS * TS; if (rows > 255 * TS) rows = 255 * TS;
    s->bh = rows;
}
size_t lowpair4_mem(const lowpair4 *s) {
    return sizeof *s + (size_t)s->w * s->h + (size_t)s->tw * s->th + (size_t)s->kw * s->kh + s->nbcap * (8u * s->w + sizeof(void *) + sizeof(size_t))
         + (s->buf ? s->rawb + (size_t)s->w * s->h * 2 + 3 * NF * sizeof *s->cn : 0);
}
void lowpair4_last(const lowpair4 *s, lowpair4_stats *st) { *st = s->last; }
int lowpair4_copy(lowpair4 *d, const lowpair4 *s) {
    if (d->w != s->w || d->h != s->h) return 0;
    memcpy(d->prev, s->prev, (size_t)s->w * s->h); d->has_prev = s->has_prev; d->has_table = s->has_table; d->bh = s->bh;
    memcpy(d->cur, s->cur, sizeof d->cur); memcpy(d->st, s->st, sizeof d->st);
    return 1;
}

/* activity bin per 16x16 tile (tile rows ty0..ty1-1), from the top 8 bits (as lowpair.c) */
static void activity(lowpair4 *s, const uint8_t *hi, uint32_t ty0, uint32_t ty1) {
    const uint32_t w = s->w, h = s->h, tw = s->tw;
    uint32_t sum[4096 / TS + 1], *sp = tw <= 4096 / TS + 1 ? sum : (uint32_t *)malloc(tw * sizeof *sp);
    if (!sp) { memset(s->tk + (size_t)ty0 * tw, 0, (size_t)tw * (ty1 - ty0)); return; }
    for (uint32_t ty = ty0; ty < ty1; ty++) {
        memset(sp, 0, tw * sizeof *sp);
        const uint32_t y1 = (ty + 1) * TS < h ? (ty + 1) * TS : h;
        for (uint32_t y = ty * TS; y < y1; y++) {
            const uint8_t *r = hi + (size_t)y * w, *u = y ? r - w : NULL;
            if (!y) { for (uint32_t x = 0; x < w; x++) { const int d = r[x] - (x ? r[x - 1] : 0); sp[x / TS] += (uint32_t)(d < 0 ? -d : d); } continue; }
            { const int d = r[0] - u[0]; sp[0] += (uint32_t)(d < 0 ? -d : d); }
            for (uint32_t x = 1; x < w; x++) { const int d = r[x] - medi(r[x - 1], u[x], u[x - 1]); sp[x / TS] += (uint32_t)(d < 0 ? -d : d); }
        }
        for (uint32_t tx = 0; tx < tw; tx++) {
            const uint32_t x1 = (tx + 1) * TS < w ? (tx + 1) * TS : w;
            const uint64_t n = (uint64_t)(x1 - tx * TS) * (y1 - ty * TS), v = (n + sp[tx]) << 16;
            int k = 0;
            while (k < 63 && v >= n * ACT_T[k + 1]) k++;
            s->tk[ty * tw + tx] = (uint8_t)k;
        }
    }
    if (sp != sum) free(sp);
}

/* kernel tiles: fill (decoder) */
static void flash(const lowpair4 *s, const uint8_t *hi, uint8_t *lo) {
    const uint32_t w = s->w, h = s->h;
    for (uint32_t ty = 0; ty < s->kh; ty++)
        for (uint32_t tx = 0; tx < s->kw; tx++) {
            const int k = s->km[ty * s->kw + tx]; if (!k) continue;
            const uint32_t x0 = tx * KB, n = x0 + KB <= w ? KB : w - x0, y1 = (ty + 1) * KB < h ? (ty + 1) * KB : h;
            for (uint32_t y = ty * KB; y < y1; y++) {
                const size_t o = (size_t)y * w + x0;
                if (k == 1) memset(lo + o, 0, n);
                else if (k == 2) memcpy(lo + o, s->prev + o, n);
                else for (uint32_t i = 0; i < n; i++) lo[o + i] = (uint8_t)(hi[o + i] >> 6);
            }
        }
}
static void put_map(rce *e, const lowpair4 *s) {
    amodel m[4]; for (int i = 0; i < 4; i++) am_init(&m[i], 4);
    for (uint32_t ty = 0; ty < s->kh; ty++) { int l = 0; for (uint32_t tx = 0; tx < s->kw; tx++) { const int k = s->km[ty * s->kw + tx]; put_am(e, &m[l], k); l = k; } }
}
static int get_map(rcd *d, lowpair4 *s) {   /* returns the number of kernel tiles, -1 damaged */
    amodel m[4]; for (int i = 0; i < 4; i++) am_init(&m[i], 4);
    int nk = 0;
    for (uint32_t ty = 0; ty < s->kh; ty++) {
        int l = 0;
        for (uint32_t tx = 0; tx < s->kw; tx++) {
            const int k = get_am(d, &m[l]); l = k;
            if (k == 2 && !s->has_prev) return -1;
            s->km[ty * s->kw + tx] = (uint8_t)k; nk += k != 0;
        }
    }
    return d->over ? -1 : nk;
}
static int band_coded(const lowpair4 *s, uint32_t y0, uint32_t y1) {   /* band has samples to code */
    if (!s->anyk) return 1;
    for (uint32_t ty = y0 / KB; ty < (y1 + KB - 1) / KB; ty++) for (uint32_t tx = 0; tx < s->kw; tx++) if (!s->km[ty * s->kw + tx]) return 1;
    return 0;
}

/* ---- decoder sample loop: static tables, speculative next context (the 4 candidate contexts of the next sample are
   computed while the current symbol decodes), kernel runs skipped. Rows y0..y1-1 of one band; the band's first row
   (y0 > 0) takes the row above as top 8 bits x 4 + 2 (its low pairs belong to another band). ---- */
static void decode_rows(const lowpair4 *s, const uint8_t *hi, uint8_t *lo, rcd *d, uint32_t y0, uint32_t y1, uint16_t *rows) {
    const uint32_t w = s->w, kw = s->kw; const int anyk = s->anyk;
    uint16_t *RU = rows, *RC = rows + w, *H4 = rows + 2 * w, *FI = rows + 3 * w;
    const tab4 *ST = s->st;
    if (y0) { const uint8_t *hu = hi + (size_t)(y0 - 1) * w; for (uint32_t x = 0; x < w; x++) RU[x] = (uint16_t)(hu[x] << 2 | 2); }
    for (uint32_t y = y0; y < y1; y++) {
        const size_t o = (size_t)y * w;
        const uint8_t *hr = hi + o, *pl = s->has_prev ? s->prev + o : NULL, *km = s->km + (size_t)(y / KB) * kw;
        uint8_t *lr = lo + o;
        int allk = anyk; for (uint32_t t = 0; allk && t < kw; t++) allk = km[t] != 0;
        if (allk) { for (uint32_t x = 0; x < w; x++) RC[x] = (uint16_t)(hr[x] << 2 | lr[x]); uint16_t *t = RU; RU = RC; RC = t; continue; }
        const uint8_t *tk = s->tk + (size_t)(y / TS) * s->tw;
        for (uint32_t x = 0; x < w; x++) { H4[x] = (uint16_t)(hr[x] << 2); FI[x] = (uint16_t)(tk[x / TS] * 32 + (pl ? pl[x] * 8 : 0)); }
        if (!y) {
            int a = 0;
            for (uint32_t x = 0; x < w; x++) {
                const int sy = anyk && km[x / KB] ? lr[x] : get_s(d, ST[FI[x] + clamp7(a - H4[x] + 2)]);
                lr[x] = (uint8_t)sy; a = H4[x] | sy; RC[x] = (uint16_t)a;
            }
        } else {
            int r = clamp7(RU[0] - H4[0] + 2);
            for (uint32_t x0 = 0; x0 < w; ) {
                uint32_t x1;
                if (anyk && km[x0 / KB]) {   /* kernel run: rebuild the row, then the next coded sample's context */
                    x1 = x0; while (x1 < w && km[x1 / KB]) x1 += KB; if (x1 > w) x1 = w;
                    for (uint32_t x = x0; x < x1; x++) RC[x] = (uint16_t)(H4[x] | lr[x]);
                    if (x1 < w) r = clamp7(medi(RC[x1 - 1], RU[x1], RU[x1 - 1]) - H4[x1] + 2);
                    x0 = x1; continue;
                }
                x1 = x0; if (anyk) { while (x1 < w && !km[x1 / KB]) x1 += KB; if (x1 > w) x1 = w; } else x1 = w;
                const uint32_t xe = x1 < w ? x1 : w - 1;   /* samples x0..xe-1 have a next sample in the row */
                for (uint32_t x = x0; x < xe; x++) {
                    const int b = RU[x + 1], c = RU[x], hn = H4[x + 1] - 2, h0 = H4[x];
                    const uint32_t R = (uint32_t)clamp7(medi(h0, b, c) - hn) | (uint32_t)clamp7(medi(h0 | 1, b, c) - hn) << 4
                                     | (uint32_t)clamp7(medi(h0 | 2, b, c) - hn) << 8 | (uint32_t)clamp7(medi(h0 | 3, b, c) - hn) << 12;
                    const int sy = get_s(d, ST[FI[x] + r]);
                    lr[x] = (uint8_t)sy; RC[x] = (uint16_t)(h0 | sy); r = (int)(R >> 4 * sy) & 7;
                }
                if (xe < x1) { const int sy = get_s(d, ST[FI[xe] + r]); lr[xe] = (uint8_t)sy; RC[xe] = (uint16_t)(H4[xe] | sy); }
                x0 = x1;
            }
        }
        uint16_t *t = RU; RU = RC; RC = t;
    }
}

static void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> 8 * i); }
static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void remember(lowpair4 *s, const uint8_t *lo) { memcpy(s->prev, lo, (size_t)s->w * s->h); s->has_prev = 1; }

int lowpair4_begin(lowpair4 *s, const uint8_t *hi, const uint8_t *in, size_t len, int restart, uint8_t *lo) {
    const size_t n = (size_t)s->w * s->h;
    if (len < 5) return -1;
    const int mode = in[0]; const size_t pb = get32(in + 1);
    if (pb > len - 5 || (mode & ~0xD)) return -1;
    if (restart) lowpair4_restart(s);
    else if (!s->has_prev) return -1;
    s->pb = pb; s->raw = (mode & 3) == 1; s->nb = 0;
    if (s->raw) {
        if (pb != s->rawb || (mode & 0xC)) return -1;
        for (size_t i = 0; i < n; i++) lo[i] = (uint8_t)(in[5 + i / 4] >> 2 * (i & 3) & 3);
        return 0;
    }
    const uint8_t *p = in + 5, *e = p + pb;
    if (e - p < 5 || !p[0]) return -1;
    s->bh = p[0] * (uint32_t)TS; s->nb = (s->h + s->bh - 1) / s->bh;
    const size_t hl = get32(p + 1); p += 5;
    if (hl > (size_t)(e - p)) return -1;
    int nk = 0;
    if (mode & 0xC) {
        rcd d; rcd_init(&d, p, hl);
        if (mode & 4) {
            ent4 cq12[NC];
            if (!get_table(&d, &s->d, s->has_table ? s->cur : NULL, cq12)) return -1;
            resolve(&s->d, s->has_table ? s->cur : NULL, cq12, s->nxt);
            memcpy(s->cur, s->nxt, sizeof s->cur);
            for (int i = 0; i < NF; i++) s->st[i] = cum4(s->cur[i]);
            s->has_table = 1;
        }
        if (mode & 8) { if ((nk = get_map(&d, s)) < 0) return -1; flash(s, hi, lo); }
        if (d.over) return -1;
    } else if (hl) return -1;
    if (!(mode & 8)) memset(s->km, 0, (size_t)s->kw * s->kh);
    s->anyk = nk > 0;
    p += hl;
    if (s->nb > s->nbcap) {
        uint16_t *r = (uint16_t *)malloc((size_t)s->nb * 8u * s->w); const uint8_t **bp = (const uint8_t **)malloc(s->nb * sizeof *bp); size_t *bl = (size_t *)malloc(s->nb * sizeof *bl);
        if (!r || !bp || !bl) { free(r); free((void *)bp); free(bl); return -1; }
        free(s->rows); free((void *)s->bp); free(s->bl); s->rows = r; s->bp = bp; s->bl = bl; s->nbcap = s->nb;
    }
    for (uint32_t b = 0; b < s->nb; b++) {
        if (e - p < 4) return -1;
        const size_t l = get32(p); p += 4;
        if (l > (size_t)(e - p)) return -1;
        s->bp[b] = p; s->bl[b] = l; p += l;
    }
    if (p != e) return -1;
    if ((uint32_t)nk < s->kw * s->kh && !s->has_table) return -1;
    return (int)s->nb;
}
void lowpair4_band_rows(const lowpair4 *s, int b, uint32_t *y0, uint32_t *y1) {
    *y0 = (uint32_t)b * s->bh; *y1 = *y0 + s->bh < s->h ? *y0 + s->bh : s->h;
}
/* a band keeps its own rows as the previous frame when it is done: no other band reads them (kernel tiles were filled
   from the previous frame in begin) */
int lowpair4_band(lowpair4 *s, const uint8_t *hi, int b, uint8_t *lo) {
    if (b < 0 || (uint32_t)b >= s->nb) return 0;
    uint32_t y0, y1; lowpair4_band_rows(s, b, &y0, &y1);
    int ok = 1;
    if (band_coded(s, y0, y1)) {
        activity(s, hi, y0 / TS, (y1 + TS - 1) / TS);
        rcd d; rcd_init(&d, s->bp[b], s->bl[b]);
        decode_rows(s, hi, lo, &d, y0, y1, s->rows + (size_t)b * 4 * s->w);
        ok = !d.over;
    }
    memcpy(s->prev + (size_t)y0 * s->w, lo + (size_t)y0 * s->w, (size_t)(y1 - y0) * s->w);
    return ok;
}
size_t lowpair4_end(lowpair4 *s, const uint8_t *lo) {
    if (s->raw) memcpy(s->prev, lo, (size_t)s->w * s->h);   /* coded planes: every band kept its rows */
    s->has_prev = 1;
    return 5 + s->pb;
}
size_t lowpair4_decode(lowpair4 *s, const uint8_t *hi, const uint8_t *in, size_t len, int restart, uint8_t *lo) {
    const int nb = lowpair4_begin(s, hi, in, len, restart, lo);
    if (nb < 0) return 0;
    for (int b = 0; b < nb; b++) if (!lowpair4_band(s, hi, b, lo)) return 0;
    return lowpair4_end(s, lo);
}

/* ---- encoder ---- */
/* data cost (Q16 bits) of counts c under entries q at precision b */
static inline uint64_t dcost(const lowpair4 *s, const uint64_t *c, const uint16_t *q, int b) {
    uint64_t t = 0; for (int k = 0; k < 4; k++) if (c[k]) t += c[k] * (((uint64_t)b << 16) - s->l2[q[k]]);
    return t;
}
static uint64_t cost12(const lowpair4 *s, const uint64_t *c) {   /* Q16 bits of counts under their own 12-bit table */
    uint16_t q[4]; qz(c, TB, q); return dcost(s, c, q, TB);
}
#define MODE_C (2u * Q16)    /* estimated bits of one mode symbol */
#define CLS_C (3u * Q16)     /* of one precision class */
/* Builds a table record from counts F (prev: current tables or NULL); returns estimated table + data bits (Q16). */
static uint64_t build(lowpair4 *s, const uint64_t (*F)[4], const ent4 *prev, tdesc *t, ent4 *out) {
    uint64_t (*CC)[4] = s->cc; ent4 cq12[NC];
    uint64_t rr[8][4] = {{0}};
    for (int i = 0; i < NF; i++) for (int k = 0; k < 4; k++) rr[i & 7][k] += F[i][k];
    for (int r = 0; r < 8; r++) qz(rr[r], TB, t->rel[r]);
    uint16_t rp[8][NB][4];   /* relative-state tables at each precision */
    for (int r = 0; r < 8; r++) for (int b = 3; b <= TB; b++) qz16(t->rel[r], b, rp[r][b - 3]);
    /* per fine context, independent of the coarse tables: own table, its data bits and its difference bits from the
       current table, at each precision; the data bits of keeping the current table */
    for (int i = 0; i < NF; i++) {
        const uint64_t *f = F[i]; const uint64_t n = f[0] + f[1] + f[2] + f[3];
        t->fmode[i] = (uint8_t)(n < 64 ? (prev && !n ? 1 : 0) : 2);
        if (!n) continue;
        for (int b = 3; b <= TB; b++) {
            uint16_t *q = s->fq[i][b - 3]; qz(f, b, q); s->od[i][b - 3] = dcost(s, f, q, b);
            if (prev) { uint16_t pp[4]; qz16(prev[i], b, pp); uint32_t e = 0; for (int k = 0; k < 3; k++) e += eg_bits((int)q[k] - pp[k]); s->ep[i][b - 3] = (uint8_t)e; }
        }
        if (prev) s->kd[i] = dcost(s, f, prev[i], TB);
    }
    uint64_t total = 0;
    for (int round = 0; round < 3; round++) {
        memset(CC, 0, NC * sizeof *CC);
        for (int i = 0; i < NF; i++) if (t->fmode[i] == 0) for (int k = 0; k < 4; k++) CC[coarse_of(i)][k] += F[i][k];
        uint64_t cbits = 8 * 36 * (uint64_t)Q16;
        for (int c = 0; c < NC; c++) {
            const uint64_t *cc = CC[c];
            uint64_t best = dcost(s, cc, t->rel[c & 7], TB) + Q16; int bb = 0;   /* class 0: the relative-state table */
            if (cc[0] + cc[1] + cc[2] + cc[3])
                for (int b = 3; b <= TB; b++) {
                    uint16_t q[4]; const uint16_t *pr = rp[c & 7][b - 3]; qz(cc, b, q);
                    uint64_t tb = CLS_C; for (int k = 0; k < 3; k++) tb += (uint64_t)eg_bits((int)q[k] - pr[k]) << 16;
                    const uint64_t v = dcost(s, cc, q, b) + tb;
                    if (v < best) { best = v; bb = b; }
                }
            t->ccls[c] = (uint8_t)(bb ? bb - 2 : 0);
            if (bb) { qz(cc, bb, t->cq[c]); expand(t->cq[c], bb, cq12[c]); } else memcpy(cq12[c], t->rel[c & 7], sizeof(ent4));
            /* table bits only: the samples' data bits are counted per fine context */
            if (bb) { const uint16_t *pr = rp[c & 7][bb - 3]; cbits += CLS_C; for (int k = 0; k < 3; k++) cbits += (uint64_t)eg_bits((int)t->cq[c][k] - pr[k]) << 16; }
            else cbits += Q16;
        }
        for (int c = 0; c < NC; c++) for (int b = 3; b <= TB; b++) qz16(cq12[c], b, s->cp[c][b - 3]);   /* coarse priors */
        uint64_t fbits = 0;
        for (int i = 0; i < NF; i++) {
            const uint64_t *f = F[i]; const int c = coarse_of(i);
            int bm = 0, bb = 0, bp = 0;
            uint64_t best = dcost(s, f, cq12[c], TB) + MODE_C;                      /* coarse */
            if (prev) { const uint64_t v = s->kd[i] * (f[0] + f[1] + f[2] + f[3] != 0) + MODE_C; if (v <= best) { best = v; bm = 1; } }   /* keep (ties: keep) */
            if (f[0] + f[1] + f[2] + f[3])
                for (int b = 3; b <= TB; b++) {
                    const uint16_t *q = s->fq[i][b - 3], *pr = s->cp[c][b - 3];
                    uint64_t tb = 0; for (int k = 0; k < 3; k++) tb += eg_bits((int)q[k] - pr[k]);
                    int p = 0;
                    if (prev) { const uint64_t t2 = s->ep[i][b - 3]; if (t2 < tb) { tb = t2; p = 1; } tb += 1; }
                    const uint64_t v = s->od[i][b - 3] + (tb << 16) + MODE_C + CLS_C;
                    if (v < best) { best = v; bm = 2; bb = b; bp = p; }
                }
            t->fmode[i] = (uint8_t)bm; t->fb[i] = (uint8_t)bb; t->fpr[i] = (uint8_t)bp;
            if (bm == 2) memcpy(t->fq[i], s->fq[i][bb - 3], sizeof(ent4));
            fbits += best;
        }
        total = cbits + fbits;
    }
    resolve(t, prev, cq12, out);
    return total;
}
static uint64_t table_bits(lowpair4 *s, const tdesc *t, const ent4 *prev) {   /* Q16 bits of the coded record */
    rce e; rce_init(&e, s->buf, s->rawb); put_table(&e, t, prev); rce_flush(&e);
    return (uint64_t)(e.p - s->buf) * 8 * Q16;
}
static uint64_t data_bits(const lowpair4 *s, const uint64_t (*F)[4], const ent4 *tab) { uint64_t t = 0; for (int i = 0; i < NF; i++) t += dcost(s, F[i], tab[i], TB); return t; }

static size_t enc_raw(lowpair4 *s, const uint8_t *lo, uint8_t *out) {   /* raw: tables as before this plane */
    const size_t n = (size_t)s->w * s->h;
    out[0] = 1; put32(out + 1, (uint32_t)s->rawb); memset(out + 5, 0, s->rawb);
    for (size_t i = 0; i < n; i++) out[5 + i / 4] |= (uint8_t)((lo[i] & 3) << 2 * (i & 3));
    remember(s, lo); s->last.table = 0;
    return 5 + s->rawb;
}
size_t lowpair4_encode(lowpair4 *s, const uint8_t *hi, const uint8_t *lo, int restart, uint8_t *out) {
    const uint32_t w = s->w, h = s->h, kw = s->kw, bh = s->bh; const size_t n = (size_t)w * h;
    if (!s->buf || !s->ctx || !s->cn || !s->ck || !s->cc || !s->fq || !s->cp || !s->od || !s->kd || !s->ep) {
        /* encoder buffers on first use; only what is missing (a retry after a failed allocation) */
        if (!s->buf) s->buf = (uint8_t *)malloc(s->rawb);
        if (!s->ctx) s->ctx = (uint16_t *)malloc(n * 2);
        if (!s->cn) s->cn = calloc(NF, sizeof *s->cn);
        if (!s->ck) s->ck = calloc(NF, sizeof *s->ck);
        if (!s->cc) s->cc = calloc(NF, sizeof *s->cc);
        if (!s->fq) s->fq = calloc(NF, sizeof *s->fq);
        if (!s->cp) s->cp = calloc(NC, sizeof *s->cp);
        if (!s->od) s->od = calloc(NF, sizeof *s->od);
        if (!s->kd) s->kd = calloc(NF, sizeof *s->kd);
        if (!s->ep) s->ep = calloc(NF, sizeof *s->ep);
        if (!s->buf || !s->ctx || !s->cn || !s->ck || !s->cc || !s->fq || !s->cp || !s->od || !s->kd || !s->ep) return 0;
    }
    if (restart) lowpair4_restart(s);
    memset(&s->last, 0, sizeof s->last);
    activity(s, hi, 0, s->th);
    /* kernel tiles: zero, else previous frame, else hi >> 6 */
    uint32_t nk = 0, kc[4][4] = {{0}};
    for (uint32_t ty = 0; ty < s->kh; ty++) {
        int l = 0;
        for (uint32_t tx = 0; tx < kw; tx++) {
            int z = 1, pv = s->has_prev, rp = 1;
            const uint32_t x1 = (tx + 1) * KB < w ? (tx + 1) * KB : w, y1 = (ty + 1) * KB < h ? (ty + 1) * KB : h;
            for (uint32_t y = ty * KB; y < y1; y++) for (uint32_t x = tx * KB; x < x1; x++) {
                const size_t i = (size_t)y * w + x; z &= lo[i] == 0; if (pv) pv &= lo[i] == s->prev[i]; rp &= lo[i] == (hi[i] >> 6);
            }
            const int k = z ? 1 : pv ? 2 : rp ? 3 : 0;
            s->km[ty * kw + tx] = (uint8_t)k; nk += k != 0; kc[l][k]++; l = k;
        }
    }
    /* contexts and counts (coded / kernel samples); a band's first row takes the row above as top 8 bits x 4 + 2 */
    memset(s->cn, 0, NF * sizeof *s->cn); memset(s->ck, 0, NF * sizeof *s->ck);
    for (uint32_t y = 0; y < h; y++) {
        const size_t o = (size_t)y * w; const uint8_t *hr = hi + o, *hu = y ? hr - w : NULL, *lr = lo + o, *lu = y ? lr - w : NULL;
        const uint8_t *pl = s->has_prev ? s->prev + o : NULL, *tk = s->tk + (size_t)(y / TS) * s->tw, *km = s->km + (size_t)(y / KB) * kw;
        const int bs = y && y % bh == 0;
        for (uint32_t x = 0; x < w; x++) {
            int p;
            if (!y) p = x ? (hr[x - 1] << 2 | lr[x - 1]) : 0;
            else if (!x) p = hu[0] << 2 | (bs ? 2 : lu[0]);
            else p = medi(hr[x - 1] << 2 | lr[x - 1], hu[x] << 2 | (bs ? 2 : lu[x]), hu[x - 1] << 2 | (bs ? 2 : lu[x - 1]));
            const int i = tk[x / TS] * 32 + (pl ? pl[x] * 8 : 0) + clamp7(p - (hr[x] << 2) + 2);
            s->ctx[o + x] = (uint16_t)i;
            (km[x / KB] ? s->ck : s->cn)[i][lr[x]]++;
        }
    }
    /* kernel map: kept if its estimated bits are below what the kernel samples cost under 12-bit tables (enumeration) */
    int usek = 0;
    if (nk) {
        uint64_t mb = 16 * 6 * (uint64_t)Q16, gain = 0;
        for (int a = 0; a < 4; a++) { uint64_t m = 0; for (int b = 0; b < 4; b++) m += kc[a][b]; for (int b = 0; b < 4; b++) if (kc[a][b]) mb += kc[a][b] * (uint64_t)(lg16(m) - lg16(kc[a][b])); }
        for (int i = 0; i < NF; i++) { uint64_t t[4]; for (int k = 0; k < 4; k++) t[k] = s->cn[i][k] + s->ck[i][k]; gain += cost12(s, t) - cost12(s, s->cn[i]); }
        usek = mb < gain;
    }
    if (!usek) { for (int i = 0; i < NF; i++) for (int k = 0; k < 4; k++) s->cn[i][k] += s->ck[i][k]; memset(s->km, 0, (size_t)kw * s->kh); nk = 0; }
    s->anyk = usek;
    const int coded = (uint32_t)nk < kw * s->kh;
    /* table: keep the current one, or a new record fitted to this frame; each candidate costed as its coded table
       bytes + this frame's data bits (enumeration). A third candidate, fitted to the counts since the restart, gained
       <= 0.001% and cost up to 29% of the encode time (spec §77) */
    int tab = 0; const ent4 *prev = s->has_table ? s->cur : NULL;
    if (coded) {
        uint64_t best = prev ? data_bits(s, (const uint64_t (*)[4])s->cn, s->cur) : UINT64_MAX;
        build(s, (const uint64_t (*)[4])s->cn, prev, &s->d, s->nxt);
        uint64_t v = table_bits(s, &s->d, prev) + data_bits(s, (const uint64_t (*)[4])s->cn, (const ent4 *)s->nxt);
        if (v < best) { best = v; tab = 1; }
    }
    s->last.kernels = usek; s->last.kernel_tiles = nk; s->last.tiles = kw * s->kh; s->last.table = tab;
    /* code: u8 band rows / 16, u32 head bytes, head (table record, kernel map), then per band u32 bytes, stream */
    uint8_t *o = s->buf, *const oe = s->buf + s->rawb;
    if (oe - o < 5) return enc_raw(s, lo, out);
    o[0] = (uint8_t)(bh / TS); uint8_t *hp = o + 1; o += 5;
    size_t hl = 0;
    if (tab || usek) {
        rce e; rce_init(&e, o, (size_t)(oe - o));
        if (tab) put_table(&e, &s->d, prev);
        s->last.table_bytes_est = (uint32_t)(e.p - o);
        if (usek) put_map(&e, s);
        rce_flush(&e);
        if (e.over) return enc_raw(s, lo, out);
        hl = (size_t)(e.p - o); o = e.p;
    }
    put32(hp, (uint32_t)hl);
    tab4 st[NF]; const ent4 *T = tab ? s->nxt : s->cur;
    if (coded) for (int i = 0; i < NF; i++) st[i] = cum4(T[i]);
    for (uint32_t y0 = 0; y0 < h; y0 += bh) {
        const uint32_t y1 = y0 + bh < h ? y0 + bh : h;
        if (oe - o < 4) return enc_raw(s, lo, out);
        uint8_t *lp = o; o += 4; size_t bl = 0;
        if (coded && band_coded(s, y0, y1)) {
            rce e; rce_init(&e, o, (size_t)(oe - o));
            for (uint32_t y = y0; y < y1; y++) {
                const size_t r = (size_t)y * w; const uint8_t *km = s->km + (size_t)(y / KB) * kw;
                for (uint32_t x = 0; x < w; x++) if (!usek || !km[x / KB]) put_s(&e, st[s->ctx[r + x]], lo[r + x]);
            }
            rce_flush(&e);
            if (e.over) return enc_raw(s, lo, out);
            bl = (size_t)(e.p - o); o = e.p;
        }
        put32(lp, (uint32_t)bl);
    }
    const size_t len = (size_t)(o - s->buf);
    if (len >= s->rawb) return enc_raw(s, lo, out);
    if (tab) { memcpy(s->cur, s->nxt, sizeof(ent4) * NF); s->has_table = 1; }
    out[0] = (uint8_t)((tab ? 4 : 0) | (usek ? 8 : 0)); put32(out + 1, (uint32_t)len); memcpy(out + 5, s->buf, len);
    remember(s, lo);
    return 5 + len;
}
