/* lowpair: the low pair of 10-bit samples (format and model in include/lowpair.h; spec §72) */
#include "lowpair.h"
#include <stdlib.h>
#include <string.h>

#define TS 16                     /* tile size (activity bins, copy flags) */
#define NF (64 * 4 * 8)           /* fine tables: activity bin x previous pair x relative state */
#define NC (8 * 4 * 8)            /* coarse tables */
#define TMAX (LOWPAIR_LIMIT + 2)     /* largest table total */
#define FINE_MIN 132u             /* fine table in use once it holds 64 samples: total = 4 + 2 x 64 */


#define ONES 0x0001000100010001ull
typedef uint64_t tab4;           /* four 16-bit entries in one word (loads and stores of the same width: no store-forwarding stall) */
typedef struct { uint16_t e[2]; } tab2;
typedef struct { tab4 fine[NF], coarse[NC]; tab2 flag[3]; } tables;

struct lowpair {
    uint32_t w, h, tw, th;
    tables tb, snap, keep;
    uint8_t *prev_hi, *prev_lo, *tk, *tf, *buf[2];
    size_t rawb;
    int has_prev;
    uint32_t recip[TMAX + 1];     /* floor(2^32 / t) */
};

/* 2^(5k/64) in Q16, k = 0..63: activity bin thresholds */
static const uint32_t ACT_T[64] = {
    65536u, 69183u, 73032u, 77096u, 81386u, 85915u, 90696u, 95743u,
    101070u, 106694u, 112631u, 118899u, 125515u, 132499u, 139872u, 147655u,
    155872u, 164545u, 173701u, 183367u, 193571u, 204342u, 215712u, 227716u,
    240387u, 253763u, 267884u, 282791u, 298527u, 315138u, 332674u, 351186u,
    370728u, 391357u, 413134u, 436123u, 460391u, 486010u, 513054u, 541603u,
    571740u, 603555u, 637140u, 672593u, 710020u, 749529u, 791237u, 835265u,
    881744u, 930809u, 982604u, 1037281u, 1095000u, 1155932u, 1220254u, 1288155u,
    1359835u, 1435503u, 1515382u, 1599706u, 1688722u, 1782691u, 1881889u, 1986607u};

static void tables_init(tables *t) {
    for (int i = 0; i < NF; i++) t->fine[i] = ONES;
    for (int i = 0; i < NC; i++) t->coarse[i] = ONES;
    for (int i = 0; i < 3; i++) t->flag[i] = (tab2){{1, 1}};
}
static inline uint32_t e4(tab4 v, int s) { return (uint32_t)(v >> 16 * s) & 0xFFFFu; }
static inline uint32_t tot4(tab4 v) { return (uint32_t)((v * ONES) >> 48); }     /* sum of the four entries (< 2^16) */
static inline void upd4(tab4 *c, int s) {
    tab4 v = *c + (2ull << 16 * s);
    if (tot4(v) > LOWPAIR_LIMIT) v = ((v + ONES) >> 1) & 0x7FFF7FFF7FFF7FFFull;   /* every entry (e + 1) >> 1 */
    *c = v;
}
static inline void upd2(tab2 *c, int s) {
    c->e[s] = (uint16_t)(c->e[s] + 2);
    if ((uint32_t)c->e[0] + c->e[1] > LOWPAIR_LIMIT) { c->e[0] = (uint16_t)((c->e[0] + 1u) >> 1); c->e[1] = (uint16_t)((c->e[1] + 1u) >> 1); }
}

/* ---- range coder (32-bit range, 64-bit low with carry propagation; totals <= LOWPAIR_LIMIT + 2) ----
   r = range / total without a division: r = (range x RECIP[total]) >> 32, RECIP[t] = floor(2^32 / t), so r x total
   <= range; encoder and decoder compute the same r (integer only). */
static void recip_init(uint32_t *rc) { /* per coder instance: no shared mutable state */
    rc[0] = rc[1] = 0xFFFFFFFFu;
    for (uint32_t t = 2; t <= TMAX; t++) rc[t] = (uint32_t)((((uint64_t)1) << 32) / t);
}
static inline uint32_t rdiv(const uint32_t *rc, uint32_t range, uint32_t t) { return (uint32_t)(((uint64_t)range * rc[t]) >> 32); }
typedef struct { uint64_t low; uint32_t range; uint8_t cache; uint64_t csize; uint8_t *p, *end; int over; const uint32_t *rc; } rce;
typedef struct { uint32_t range, code; const uint8_t *p, *end; int over; const uint32_t *rc; } rcd;
static void rce_init(rce *e, uint8_t *p, size_t cap, const uint32_t *rc) { e->rc = rc; e->low = 0; e->range = 0xFFFFFFFFu; e->cache = 0; e->csize = 1; e->p = p; e->end = p + cap; e->over = 0; }
static inline void rce_shift(rce *e) {
    if ((uint32_t)e->low < 0xFF000000u || (e->low >> 32)) {
        const uint8_t carry = (uint8_t)(e->low >> 32); uint8_t t = e->cache;
        do { if (e->p < e->end) *e->p++ = (uint8_t)(t + carry); else e->over = 1; t = 0xFF; } while (--e->csize);
        e->cache = (uint8_t)(e->low >> 24);
    }
    e->csize++; e->low = (uint32_t)((uint32_t)e->low << 8);
}
static inline void rce_put(rce *e, uint32_t start, uint32_t freq, uint32_t tot) {
    const uint32_t r = rdiv(e->rc, e->range, tot);
    e->low += (uint64_t)r * start; e->range = r * freq;
    while (e->range < (1u << 24)) { e->range <<= 8; rce_shift(e); }
}
static void rce_flush(rce *e) { for (int i = 0; i < 5; i++) rce_shift(e); }
static inline uint8_t rcd_byte(rcd *d) { if (d->p < d->end) return *d->p++; d->over = 1; return 0; }
static void rcd_init(rcd *d, const uint8_t *p, size_t n, const uint32_t *rc) {
    d->rc = rc;
    d->p = p; d->end = p + n; d->over = 0; d->range = 0xFFFFFFFFu; d->code = 0;
    for (int i = 0; i < 5; i++) d->code = d->code << 8 | rcd_byte(d);
}
static inline void rcd_norm(rcd *d) { while (d->range < (1u << 24)) { d->range <<= 8; d->code = d->code << 8 | rcd_byte(d); } }
static inline int rcd_get4(rcd *d, tab4 c) { /* symbol s: r x cum(s) <= code < r x cum(s + 1) */
    const uint32_t r = rdiv(d->rc, d->range, tot4(c));
    uint32_t b[5]; b[0] = 0; b[1] = r * e4(c, 0); b[2] = b[1] + r * e4(c, 1); b[3] = b[2] + r * e4(c, 2); b[4] = b[3] + r * e4(c, 3);
    const int s = (d->code >= b[1]) + (d->code >= b[2]) + (d->code >= b[3]);   /* branchless: the low pair is near random */
    d->code -= b[s]; d->range = b[s + 1] - b[s]; rcd_norm(d);
    return s;
}
static inline void rce_put4(rce *e, tab4 c, int s) {
    const uint32_t cum = s ? (uint32_t)(((c << (64 - 16 * s)) * ONES) >> 48) : 0;   /* entries below s */
    rce_put(e, cum, e4(c, s), tot4(c));
}
static inline int rcd_get2(rcd *d, const tab2 *c) {
    const uint32_t r = rdiv(d->rc, d->range, (uint32_t)c->e[0] + c->e[1]), b = r * c->e[0];
    const int s = d->code >= b;
    if (s) { d->code -= b; d->range = r * c->e[1]; } else d->range = b;
    rcd_norm(d);
    return s;
}
static inline void rce_put2(rce *e, const tab2 *c, int s) { rce_put(e, s ? c->e[0] : 0, c->e[s], (uint32_t)c->e[0] + c->e[1]); }

/* ---- plane ---- */
size_t lowpair_cap(uint32_t w, uint32_t h) { return 5 + ((size_t)w * h + 3) / 4; } /* coded planes are kept only below raw */
lowpair *lowpair_create(uint32_t w, uint32_t h) {
    if (!w || !h) return NULL;
    lowpair *s = (lowpair *)calloc(1, sizeof *s);
    if (!s) return NULL;
    const size_t n = (size_t)w * h;
    recip_init(s->recip);
    s->w = w; s->h = h; s->tw = (w + TS - 1) / TS; s->th = (h + TS - 1) / TS; s->rawb = (n + 3) / 4;
    s->prev_hi = (uint8_t *)malloc(n); s->prev_lo = (uint8_t *)malloc(n);
    s->tk = (uint8_t *)malloc((size_t)s->tw * s->th); s->tf = (uint8_t *)malloc((size_t)s->tw * s->th);
    s->buf[0] = s->buf[1] = NULL;   /* encoder scratch: allocated on the first encode */
    if (!s->prev_hi || !s->prev_lo || !s->tk || !s->tf) { lowpair_destroy(s); return NULL; }
    lowpair_reset(s);
    return s;
}
void lowpair_destroy(lowpair *s) {
    if (!s) return;
    free(s->prev_hi); free(s->prev_lo); free(s->tk); free(s->tf); free(s->buf[0]); free(s->buf[1]); free(s);
}
void lowpair_reset(lowpair *s) { tables_init(&s->tb); s->has_prev = 0; }
size_t lowpair_mem(const lowpair *s) { return sizeof *s + (size_t)s->w * s->h * 2 + (size_t)s->tw * s->th * 2 + (s->buf[0] ? 2 * s->rawb : 0); }

static inline int med(int a, int b, int c) { /* median of a, b, a + b - c (= MED); written for conditional moves */
    const int mx = a > b ? a : b, mn = a < b ? a : b, g = a + b - c;
    const int t = g < mx ? g : mx;
    return t > mn ? t : mn;
}
/* activity bin per tile, from the top 8 bits */
static void activity(lowpair *s, const uint8_t *hi) {
    const uint32_t w = s->w, h = s->h, tw = s->tw;
    uint32_t *sum = (uint32_t *)calloc(tw, sizeof *sum);   /* one tile row at a time */
    if (!sum) { memset(s->tk, 0, (size_t)tw * s->th); return; }
    for (uint32_t ty = 0; ty < s->th; ty++) {
        memset(sum, 0, tw * sizeof *sum);
        const uint32_t y1 = (ty + 1) * TS < h ? (ty + 1) * TS : h;
        for (uint32_t y = ty * TS; y < y1; y++) {
            const uint8_t *r = hi + (size_t)y * w, *u = y ? r - w : NULL;
            for (uint32_t x = 0; x < w; x++) {
                int p;
                if (!y) p = x ? r[x - 1] : 0;
                else if (!x) p = u[0];
                else p = med(r[x - 1], u[x], u[x - 1]);
                const int d = r[x] - p;
                sum[x / TS] += (uint32_t)(d < 0 ? -d : d);
            }
        }
        for (uint32_t tx = 0; tx < tw; tx++) {
            const uint32_t x1 = (tx + 1) * TS < w ? (tx + 1) * TS : w;
            const uint64_t n = (uint64_t)(x1 - tx * TS) * (y1 - ty * TS), v = (n + sum[tx]) << 16;
            int k = 0;
            while (k < 63 && v >= n * ACT_T[k + 1]) k++;
            s->tk[ty * tw + tx] = (uint8_t)k;
        }
    }
    free(sum);
}
/* tile states: 0 not eligible, 1 eligible (flag 0: coded), 2 copied (flag 1) */
static int eligible(lowpair *s, const uint8_t *hi, int key) {
    const uint32_t w = s->w, h = s->h, tw = s->tw; int any = 0;
    memset(s->tf, 0, (size_t)tw * s->th);
    if (key || !s->has_prev) return 0;
    for (uint32_t ty = 0; ty < s->th; ty++)
        for (uint32_t tx = 0; tx < tw; tx++) {
            const uint32_t x0 = tx * TS, x1 = x0 + TS < w ? x0 + TS : w, y1 = (ty + 1) * TS < h ? (ty + 1) * TS : h;
            int same = 1;
            for (uint32_t y = ty * TS; y < y1 && same; y++) same = !memcmp(hi + (size_t)y * w + x0, s->prev_hi + (size_t)y * w + x0, x1 - x0);
            if (same) { s->tf[ty * tw + tx] = 1; any = 1; }
        }
    return any;
}
static int tile_lo_same(const lowpair *s, const uint8_t *lo, uint32_t tx, uint32_t ty) {
    const uint32_t w = s->w, x0 = tx * TS, x1 = x0 + TS < w ? x0 + TS : w, y1 = (ty + 1) * TS < s->h ? (ty + 1) * TS : s->h;
    for (uint32_t y = ty * TS; y < y1; y++) if (memcmp(lo + (size_t)y * w + x0, s->prev_lo + (size_t)y * w + x0, x1 - x0)) return 0;
    return 1;
}

/* One sample: context, then code (enc) or decode it; tables updated. Row y at column x; rows of a group run on a
   diagonal (row j of the group one column behind row j - 1), each row group member with its own coder. */
/* Codes (enc) or decodes the flags and samples of one plane with the current tables; lo is read (encoder) or written */
static inline void code_plane_t(lowpair *s, const uint8_t *hi, uint8_t *lo, int flags, int key, int enc, rce *e, rcd *d) {
    const uint32_t w = s->w, h = s->h, tw = s->tw;
    tables *T = &s->tb;
    if (flags) /* all flags first */
        for (uint32_t ty = 0; ty < s->th; ty++)
            for (uint32_t tx = 0; tx < tw; tx++) {
                uint8_t *f = &s->tf[ty * tw + tx];
                if (!*f) continue;
                tab2 *c = &T->flag[tx ? s->tf[ty * tw + tx - 1] : 0];
                int b;
                if (enc) { b = tile_lo_same(s, lo, tx, ty); rce_put2(e, c, b); } else b = rcd_get2(d, c);
                upd2(c, b); *f = (uint8_t)(1 + b);
            }
    const int usep = !key && s->has_prev;
    for (uint32_t y = 0; y < h; y++) {
        const size_t o = (size_t)y * w;
        const uint8_t *hr = hi + o, *hu = y ? hr - w : NULL, *pl = usep ? s->prev_lo + o : NULL;
        uint8_t *lr = lo + o; const uint8_t *lu = y ? lr - w : NULL;
        const uint8_t *tk = s->tk + (size_t)(y / TS) * tw, *tf = s->tf + (size_t)(y / TS) * tw;
        for (uint32_t x = 0; x < w; x++) {
            if (flags && tf[x / TS] == 2) { if (!enc) lr[x] = s->prev_lo[o + x]; continue; }
            int p;
            if (!y) p = x ? (hr[x - 1] << 2 | lr[x - 1]) : 0;
            else if (!x) p = hu[0] << 2 | lu[0];
            else p = med(hr[x - 1] << 2 | lr[x - 1], hu[x] << 2 | lu[x], hu[x - 1] << 2 | lu[x - 1]);
            int r = p - (hr[x] << 2) + 2;
            r = r < 0 ? 0 : r > 7 ? 7 : r;
            const int pp = pl ? pl[x] : 0, k = tk[x / TS];
            tab4 *cf = &T->fine[(k * 4 + pp) * 8 + r], *cc = &T->coarse[((k >> 3) * 4 + pp) * 8 + r];
            const tab4 m = tot4(*cf) >= FINE_MIN ? *cf : *cc;
            int sym;
            if (enc) { sym = lr[x]; rce_put4(e, m, sym); } else { sym = rcd_get4(d, m); lr[x] = (uint8_t)sym; }
            upd4(cf, sym); upd4(cc, sym);
        }
    }
}
static void encode_plane(lowpair *s, const uint8_t *hi, const uint8_t *lo, int flags, int key, rce *e) { code_plane_t(s, hi, (uint8_t *)lo, flags, key, 1, e, NULL); }
static void decode_plane(lowpair *s, const uint8_t *hi, uint8_t *lo, int flags, int key, rcd *d) { code_plane_t(s, hi, lo, flags, key, 0, NULL, d); }
static void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> 8 * i); }
static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void remember(lowpair *s, const uint8_t *hi, const uint8_t *lo) {
    const size_t n = (size_t)s->w * s->h;
    memcpy(s->prev_hi, hi, n); memcpy(s->prev_lo, lo, n); s->has_prev = 1;
}

static size_t try_code(lowpair *s, const uint8_t *hi, const uint8_t *lo, int flags, int key, int c) {
    rce e; rce_init(&e, s->buf[c], s->rawb, s->recip);
    encode_plane(s, hi, lo, flags, key, &e); rce_flush(&e);
    return e.over ? (size_t)-1 : (size_t)(e.p - s->buf[c]);
}
size_t lowpair_encode(lowpair *s, const uint8_t *hi, const uint8_t *lo, int key, uint8_t *out) {
    const size_t n = (size_t)s->w * s->h;
    if (!s->buf[0]) {
        s->buf[0] = (uint8_t *)malloc(s->rawb); s->buf[1] = (uint8_t *)malloc(s->rawb);
        if (!s->buf[0] || !s->buf[1]) return 0;
    }
    if (key) lowpair_reset(s);
    activity(s, hi);
    const int elig = eligible(s, hi, key);
    s->snap = s->tb;
    size_t best = try_code(s, hi, lo, 0, key, 0); int c = 0;       /* without flags */
    if (elig) {                                                     /* with flags: keep the smaller */
        s->keep = s->tb; s->tb = s->snap;
        const size_t b = try_code(s, hi, lo, 1, key, 1);
        if (b < best) { best = b; c = 1; } else s->tb = s->keep;
    }
    if (best >= s->rawb) { /* raw: tables as before this plane */
        s->tb = s->snap; out[0] = 1; put32(out + 1, (uint32_t)s->rawb);
        memset(out + 5, 0, s->rawb);
        for (size_t i = 0; i < n; i++) out[5 + i / 4] |= (uint8_t)((lo[i] & 3) << 2 * (i & 3));
        remember(s, hi, lo);
        return 5 + s->rawb;
    }
    out[0] = (uint8_t)(c ? 4 : 0); put32(out + 1, (uint32_t)best);
    memcpy(out + 5, s->buf[c], best);
    remember(s, hi, lo);
    return 5 + best;
}

size_t lowpair_decode(lowpair *s, const uint8_t *hi, const uint8_t *in, size_t len, int key, uint8_t *lo) {
    const size_t n = (size_t)s->w * s->h;
    if (len < 5) return 0;
    const int mode = in[0]; const size_t pb = get32(in + 1);
    if (pb > len - 5 || (mode & ~5)) return 0;
    if (key) lowpair_reset(s);
    else if (!s->has_prev) return 0;
    if ((mode & 3) == 1) {
        if (pb != s->rawb || (mode & 4)) return 0;
        for (size_t i = 0; i < n; i++) lo[i] = (uint8_t)(in[5 + i / 4] >> 2 * (i & 3) & 3);
    } else {
        activity(s, hi);
        const int elig = eligible(s, hi, key);
        if ((mode & 4) && !elig) return 0;
        rcd d; rcd_init(&d, in + 5, pb, s->recip);
        decode_plane(s, hi, lo, (mode & 4) != 0, key, &d);
        if (d.over) return 0;
    }
    remember(s, hi, lo);
    return 5 + pb;
}
