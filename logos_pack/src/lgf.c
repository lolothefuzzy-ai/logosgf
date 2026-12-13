/* lgf: .lgf container reader / writer (format in include/lgf.h) */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#if !defined(_WIN32) && !defined(_FILE_OFFSET_BITS)
#define _FILE_OFFSET_BITS 64
#endif
#include "lgf.h"
#include "logos_pack.h"
#include "lowpair.h"
#include "lowpair4.h"
#include <stdlib.h>
#ifdef LP_THREADS
#include <pthread.h>
#endif
#include <string.h>

#ifdef _WIN32
#define LGF_SEEK(f, o, w) _fseeki64(f, (long long)(o), w)
#define LGF_TELL(f) ((int64_t)_ftelli64(f))
#else
#include <sys/types.h>
#define LGF_SEEK(f, o, w) fseeko(f, (off_t)(o), w)
#define LGF_TELL(f) ((int64_t)ftello(f))
#endif

static const uint8_t MAGIC[8] = {'L', 'O', 'G', 'O', 'S', 'G', 'F', 0};
#define LGF_MAX_DIM 16384u
#define LGF_MAX_KEYS (1u << 24)

uint32_t lgf_crc32(const uint8_t *p, size_t n) {
    static uint32_t t[256]; static int init;
    if (!init) { for (uint32_t i = 0; i < 256; i++) { uint32_t c = i; for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1; t[i] = c; } init = 1; }
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) c = t[(c ^ p[i]) & 255] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}
static void p16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void p32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> 8 * i); }
static void p64(uint8_t *p, uint64_t v) { for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> 8 * i); }
static uint32_t g16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t g32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t g64(const uint8_t *p) { return (uint64_t)g32(p) | (uint64_t)g32(p + 4) << 32; }

void lgf_put_header(uint8_t o[LGF_HDR], const lgf_header *h) {
    memset(o, 0, LGF_HDR);
    memcpy(o, MAGIC, 8); p16(o + 8, h->depth > 8 ? (h->version == 3 ? 3 : 4) : 2);   /* 8-bit files stay readable by version-2 readers; 10-bit: version 4 (3 kept when rewriting a version-3 header) */ p16(o + 10, LGF_HDR);
    p32(o + 12, h->width); p32(o + 16, h->height); p32(o + 20, h->fps_num); p32(o + 24, h->fps_den);
    p32(o + 28, h->frames); p64(o + 32, h->index_offset); p32(o + 40, h->flags); p32(o + 44, h->max_frame);
    o[48] = h->layout; o[49] = h->csx; o[50] = h->csy; o[51] = h->matrix; o[52] = h->primaries; o[53] = h->transfer;
    o[54] = h->range; o[55] = h->chroma_loc; o[56] = h->depth ? h->depth : 8;
    p32(o + 60, lgf_crc32(o, 60));
}
int lgf_get_header(const uint8_t in[LGF_HDR], lgf_header *h) {
    const uint32_t ver = g16(in + 8);
    if (memcmp(in, MAGIC, 8) || ver < 1 || ver > LGF_VERSION || g16(in + 10) != LGF_HDR || g32(in + 60) != lgf_crc32(in, 60)) return 0;
    memset(h, 0, sizeof *h);
    h->version = (uint16_t)ver;
    h->width = g32(in + 12); h->height = g32(in + 16); h->fps_num = g32(in + 20); h->fps_den = g32(in + 24);
    h->frames = g32(in + 28); h->index_offset = g64(in + 32); h->flags = g32(in + 40); h->max_frame = g32(in + 44);
    if (ver >= 2) { h->layout = in[48]; h->csx = in[49]; h->csy = in[50]; h->matrix = in[51]; h->primaries = in[52];
                    h->transfer = in[53]; h->range = in[54]; h->chroma_loc = in[55]; h->depth = in[56]; }
    else { h->matrix = h->primaries = h->transfer = 2; h->range = 2; h->depth = 8; } /* v1: RGB, colour unknown */
    if (!h->width || !h->height || h->width > LGF_MAX_DIM || h->height > LGF_MAX_DIM || !h->fps_num || !h->fps_den) return 0;
    if ((h->depth > 8) != (ver >= 3)) return 0;
    return lgf_layout_valid(h);
}

struct lgf_writer {
    FILE *f; lgf_header h; uint64_t pos; int ok;
    lgf_key *keys; uint32_t nk, ck;
};
lgf_writer *lgf_open_write(FILE *f, const lgf_header *hd) {
    if (!lgf_layout_valid(hd)) return NULL;
    lgf_writer *wr = (lgf_writer *)calloc(1, sizeof *wr);
    if (!wr) return NULL;
    wr->f = f; wr->h = *hd; wr->h.frames = 0; wr->h.index_offset = 0; wr->h.flags &= ~LGF_F_INDEX; wr->h.max_frame = 0;
    if (!wr->h.fps_num || !wr->h.fps_den) { wr->h.fps_num = 30; wr->h.fps_den = 1; }
    uint8_t b[LGF_HDR]; lgf_put_header(b, &wr->h);
    wr->ok = fwrite(b, 1, LGF_HDR, f) == LGF_HDR; wr->pos = LGF_HDR;
    if (!wr->ok) { free(wr); return NULL; }
    return wr;
}
uint64_t lgf_written(const lgf_writer *wr) { return wr->pos; }
int lgf_write_frame(lgf_writer *wr, const uint8_t *frame, size_t len, int key) {
    if (!wr->ok || !len || len >= (1u << 31)) return wr->ok = 0;
    if (key) {
        if (wr->nk == wr->ck) {
            const uint32_t nc = wr->ck ? wr->ck * 2 : 64;
            lgf_key *k = (lgf_key *)realloc(wr->keys, nc * sizeof *k);
            if (!k) return wr->ok = 0;
            wr->keys = k; wr->ck = nc;
        }
        wr->keys[wr->nk++] = (lgf_key){wr->h.frames, wr->pos};
    }
    uint8_t r[4]; p32(r, (uint32_t)len | (key ? 1u << 31 : 0));
    if (fwrite(r, 1, 4, wr->f) != 4 || fwrite(frame, 1, len, wr->f) != len) return wr->ok = 0;
    wr->pos += 4 + len; wr->h.frames++;
    if (len > wr->h.max_frame) wr->h.max_frame = (uint32_t)len;
    return 1;
}
int lgf_close_write(lgf_writer *wr) {
    int ok = wr->ok;
    if (ok && wr->nk) {
        const uint64_t at = wr->pos;
        const size_t eb = (size_t)wr->nk * 12;
        uint8_t *b = (uint8_t *)malloc(8 + eb + 4 + LGF_TRAILER);
        if (!b) ok = 0;
        else {
            memcpy(b, "LGFI", 4); p32(b + 4, wr->nk);
            for (uint32_t i = 0; i < wr->nk; i++) { p32(b + 8 + 12 * i, wr->keys[i].frame); p64(b + 12 + 12 * i, wr->keys[i].offset); }
            p32(b + 8 + eb, lgf_crc32(b + 8, eb));
            uint8_t *t = b + 12 + eb; p64(t, at); p32(t + 8, wr->nk); memcpy(t + 12, "LGFX", 4);
            ok = fwrite(b, 1, 12 + eb + LGF_TRAILER, wr->f) == 12 + eb + LGF_TRAILER;
            free(b);
            if (ok) { wr->h.index_offset = at; wr->h.flags |= LGF_F_INDEX; }
        }
    }
    if (ok && LGF_SEEK(wr->f, 0, SEEK_SET) == 0) { /* seekable: final header (frame count, index); a pipe keeps the first */
        uint8_t h[LGF_HDR]; lgf_put_header(h, &wr->h);
        ok = fwrite(h, 1, LGF_HDR, wr->f) == LGF_HDR && LGF_SEEK(wr->f, 0, SEEK_END) == 0;
    }
    if (fflush(wr->f)) ok = 0;
    free(wr->keys); free(wr);
    return ok;
}

static size_t record_cap(const lgf_header *h); /* largest valid frame record payload for the layout */
struct lgf_reader {
    FILE *f; lgf_header h; uint8_t *buf; size_t cap, maxf; uint32_t nread; uint64_t pos;
    lgf_key *keys; uint32_t nk;
};
lgf_reader *lgf_open_read(FILE *f, lgf_header *h) {
    uint8_t b[LGF_HDR];
    if (fread(b, 1, LGF_HDR, f) != LGF_HDR) return NULL;
    lgf_reader *rd = (lgf_reader *)calloc(1, sizeof *rd);
    if (!rd) return NULL;
    if (!lgf_get_header(b, &rd->h)) { free(rd); return NULL; }
    rd->f = f; rd->pos = LGF_HDR;
    rd->maxf = record_cap(&rd->h);
    if (h) *h = rd->h;
    return rd;
}
int lgf_next(lgf_reader *rd, uint8_t **frame, size_t *len, int *key) {
    uint8_t r[4];
    if (rd->h.index_offset && rd->pos >= rd->h.index_offset) return 0;
    const size_t got = fread(r, 1, 4, rd->f);
    if (got == 0) return 0;
    if (got != 4) return -1;
    if (!memcmp(r, "LGFI", 4)) return 0; /* index of a file whose header was not patched (written to a pipe) */
    const uint32_t v = g32(r), n = v & 0x7FFFFFFFu;
    if (!n || n > rd->maxf) return -1;
    if (n > rd->cap) { uint8_t *nb = (uint8_t *)realloc(rd->buf, n); if (!nb) return -1; rd->buf = nb; rd->cap = n; }
    if (fread(rd->buf, 1, n, rd->f) != n) return -1;
    rd->pos += 4 + (uint64_t)n; rd->nread++;
    *frame = rd->buf; *len = n; *key = (int)(v >> 31);
    return 1;
}
int lgf_load_index(lgf_reader *rd, const lgf_key **keys, uint32_t *n) {
    const int64_t here = LGF_TELL(rd->f);
    if (here < 0 || LGF_SEEK(rd->f, -LGF_TRAILER, SEEK_END)) return 0;
    const int64_t end = LGF_TELL(rd->f) + LGF_TRAILER;
    uint8_t t[LGF_TRAILER]; int ok = 0;
    if (fread(t, 1, LGF_TRAILER, rd->f) == LGF_TRAILER && !memcmp(t + 12, "LGFX", 4)) {
        const uint64_t at = g64(t); const uint32_t nk = g32(t + 8);
        const uint64_t need = 12 + (uint64_t)nk * 12 + LGF_TRAILER;
        if (nk && nk <= LGF_MAX_KEYS && at >= LGF_HDR && at + need == (uint64_t)end && LGF_SEEK(rd->f, (int64_t)at, SEEK_SET) == 0) {
            const size_t eb = (size_t)nk * 12;
            uint8_t *b = (uint8_t *)malloc(12 + eb);
            if (b && fread(b, 1, 12 + eb, rd->f) == 12 + eb && !memcmp(b, "LGFI", 4) && g32(b + 4) == nk && g32(b + 8 + eb) == lgf_crc32(b + 8, eb)) {
                lgf_key *k = (lgf_key *)malloc(nk * sizeof *k);
                if (k) {
                    ok = 1;
                    for (uint32_t i = 0; i < nk; i++) {
                        k[i].frame = g32(b + 8 + 12 * i); k[i].offset = g64(b + 12 + 12 * i);
                        if (k[i].offset < LGF_HDR || k[i].offset >= at || (i && (k[i].frame <= k[i - 1].frame || k[i].offset <= k[i - 1].offset))) ok = 0;
                    }
                    if (ok) { free(rd->keys); rd->keys = k; rd->nk = nk; if (!rd->h.index_offset) rd->h.index_offset = at; }
                    else free(k);
                }
            }
            free(b);
        }
    }
    LGF_SEEK(rd->f, here, SEEK_SET);
    if (ok) { *keys = rd->keys; *n = rd->nk; }
    return ok;
}
int lgf_seek_key(lgf_reader *rd, uint32_t k) {
    if (k >= rd->nk || LGF_SEEK(rd->f, (int64_t)rd->keys[k].offset, SEEK_SET)) return 0;
    rd->pos = rd->keys[k].offset; rd->nread = rd->keys[k].frame;
    return 1;
}
void lgf_close_read(lgf_reader *rd) { free(rd->buf); free(rd->keys); free(rd); }

/* ---------------- layouts: picture geometry and the codec for each ---------------- */
static uint32_t cdiv(uint32_t a, unsigned sh) { return (a + (1u << sh) - 1) >> sh; }
int lgf_layout_valid(const lgf_header *h) {
    const int d = h->depth ? h->depth : 8;
    if (d != 8 && d != 10) return 0;
    if (d == 10 && (h->layout == LGF_RGB || (h->layout == LGF_PLANAR && h->csx > 1))) return 0; /* no 10-bit RGB / 4:1:1 / 4:1:0 */
    switch (h->layout) {
    case LGF_RGB: case LGF_YUV444: case LGF_GRAY: return h->csx == 0 && h->csy == 0;
    case LGF_PLANAR: return h->csx <= 2 && h->csy <= 1 && (h->csx || h->csy);
    default: return 0;
    }
}
const char *lgf_pix_fmt(const lgf_header *h) {
    if (h->depth > 8) switch (h->layout) {
        case LGF_YUV444: return "yuv444p10le";
        case LGF_GRAY: return "gray10le";
        default: return h->csx == 1 && h->csy == 1 ? "yuv420p10le" : h->csx == 1 ? "yuv422p10le" : "yuv440p10le";
    }
    switch (h->layout) {
    case LGF_RGB: return "rgb24";
    case LGF_YUV444: return h->range == 1 ? "yuvj444p" : "yuv444p";
    case LGF_GRAY: return "gray";
    default:
        if (h->csx == 1 && h->csy == 1) return h->range == 1 ? "yuvj420p" : "yuv420p";
        if (h->csx == 1 && h->csy == 0) return h->range == 1 ? "yuvj422p" : "yuv422p";
        if (h->csx == 0 && h->csy == 1) return "yuv440p";
        if (h->csx == 2 && h->csy == 0) return "yuv411p";
        return "yuv410p";
    }
}
int lgf_planes(const lgf_header *h) { return h->layout == LGF_RGB || h->layout == LGF_GRAY ? 1 : 3; }
void lgf_plane_dims(const lgf_header *h, int p, uint32_t *w, uint32_t *ht) {
    *w = h->width; *ht = h->height;
    if (p && h->layout == LGF_PLANAR) { *w = cdiv(h->width, h->csx); *ht = cdiv(h->height, h->csy); }
}
size_t lgf_picture_bytes(const lgf_header *h) {
    if (h->layout == LGF_RGB) return (size_t)h->width * h->height * 3;
    size_t n = 0; uint32_t w, ht;
    for (int p = 0; p < lgf_planes(h); p++) { lgf_plane_dims(h, p, &w, &ht); n += (size_t)w * ht; }
    return h->depth > 8 ? 2 * n : n;
}
static size_t record_cap(const lgf_header *h) {
    size_t n = lp_max_frame_bytes((int)h->width, (int)h->height);
    if (h->layout == LGF_PLANAR) n += 4 + lp_max_frame_bytes((int)cdiv(h->width, h->csx), (int)cdiv(h->height, h->csy));
    if (h->depth > 8) { /* u32 base length, base, u8 section flags, one low-pair record per plane */
        uint32_t w, ht; n += 5;
        for (int p = 0; p < lgf_planes(h); p++) { lgf_plane_dims(h, p, &w, &ht); n += lowpair_cap(w, ht) > lowpair4_cap(w, ht) ? lowpair_cap(w, ht) : lowpair4_cap(w, ht); }
    }
    return n;
}

struct lgf_codec {
    lgf_header h;
    lp_ctx *c[2]; int ns;         /* contexts: [0] main / luma, [1] chroma */
    uint32_t w[2], ht[2];         /* stream frame sizes */
    uint8_t *buf[2];              /* packed stream frames (rgb24 layout) */
    int err;
    /* 10-bit: the top 8 bits as an 8-bit picture of the same layout, the low pairs, one low-pair coder per plane */
    uint8_t *hi, *lo; lowpair *lp[3]; lowpair4 *l4[3]; int np, v4; size_t poff[3]; uint32_t pw[3], ph[3];   /* v4: lowpair4 (.lgf v4), else lowpair (v3, decode only) */
    uint8_t *pout[3];             /* encoder: each plane's record before they are joined */
    struct lgf_pipe *pipe; uint8_t *pic1;   /* lgf_codec_push */
    int threads;                  /* > 1: planes coded in parallel */
};
static void pipe_reset(lgf_codec *k);
static void pipe_free(lgf_codec *k);
lgf_codec *lgf_codec_create(const lgf_header *h, const lp_config *cfg) {
    if (!lgf_layout_valid(h)) return NULL;
    lgf_codec *k = (lgf_codec *)calloc(1, sizeof *k);
    if (!k) return NULL;
    k->h = *h; k->threads = cfg ? cfg->threads : 1;
    if (h->layout == LGF_RGB || h->layout == LGF_YUV444) { k->ns = 1; k->w[0] = h->width; k->ht[0] = h->height; }
    else {
        k->ns = h->layout == LGF_PLANAR ? 2 : 1;
        k->w[0] = h->width; k->ht[0] = h->height;
        if (k->ns == 2) { k->w[1] = cdiv(h->width, h->csx); k->ht[1] = cdiv(h->height, h->csy); }
    }
    for (int i = 0; i < k->ns; i++) {
        k->c[i] = cfg ? lp_create_cfg((int)k->w[i], (int)k->ht[i], cfg) : lp_create((int)k->w[i], (int)k->ht[i]);
        k->buf[i] = (uint8_t *)malloc((size_t)k->w[i] * k->ht[i] * 3);
        if (!k->c[i] || !k->buf[i]) { lgf_codec_destroy(k); return NULL; }
    }
    if (h->depth > 8) {
        lgf_header h8 = *h; h8.depth = 8;
        const size_t n = lgf_picture_bytes(&h8);
        k->hi = (uint8_t *)malloc(n); k->lo = (uint8_t *)malloc(n); k->np = lgf_planes(h);
        if (!k->hi || !k->lo) { lgf_codec_destroy(k); return NULL; }
        size_t off = 0;
        for (int p = 0; p < k->np; p++) {
            lgf_plane_dims(h, p, &k->pw[p], &k->ph[p]); k->poff[p] = off; off += (size_t)k->pw[p] * k->ph[p];
            k->v4 = h->version != 3;
            if (k->v4 ? !(k->l4[p] = lowpair4_create(k->pw[p], k->ph[p])) : !(k->lp[p] = lowpair_create(k->pw[p], k->ph[p]))) { lgf_codec_destroy(k); return NULL; }
        }
    }
    return k;
}
void lgf_codec_destroy(lgf_codec *k) {
    if (!k) return;
    for (int i = 0; i < 2; i++) { if (k->c[i]) lp_destroy(k->c[i]); free(k->buf[i]); }
    pipe_free(k); free(k->pic1);
    for (int p = 0; p < 3; p++) { lowpair_destroy(k->lp[p]); lowpair4_destroy(k->l4[p]); free(k->pout[p]); }
    free(k->hi); free(k->lo); free(k);
}
size_t lgf_codec_frame_cap(const lgf_codec *k) { return record_cap(&k->h); }
void lgf_codec_reset(lgf_codec *k) {
    pipe_reset(k); for (int i = 0; i < k->ns; i++) lp_reset(k->c[i]); for (int p = 0; p < k->np; p++) { if (k->lp[p]) lowpair_reset(k->lp[p]); if (k->l4[p]) lowpair4_restart(k->l4[p]); } }
int lgf_codec_error(const lgf_codec *k) { return k->err; }
size_t lgf_codec_mem(const lgf_codec *k) {
    size_t n = 0;
    for (int i = 0; i < k->ns; i++) n += lp_mem_used(k->c[i]);
    for (int p = 0; p < k->np; p++) n += k->v4 ? lowpair4_mem(k->l4[p]) : lowpair_mem(k->lp[p]);
    return n;
}

/* luma: Y in the middle channel, the outer two constant 128 (they cost almost nothing; spec §70: three horizontal
   bands of Y in the three channels cost 5-40% more, because one tile decision must serve three regions) */
static void inter3(const uint8_t *a, const uint8_t *b, const uint8_t *c, size_t n, uint8_t *o) { /* NULL plane = 128 */
    for (size_t i = 0; i < n; i++) { o[3 * i] = a ? a[i] : 128; o[3 * i + 1] = b[i]; o[3 * i + 2] = c ? c[i] : 128; }
}
static void deinter3(const uint8_t *s, size_t n, uint8_t *a, uint8_t *b, uint8_t *c) { /* channel 0, 1, 2 of s; NULL = skip */
    for (size_t i = 0; i < n; i++) { a[i] = s[3 * i]; if (b) b[i] = s[3 * i + 1]; if (c) c[i] = s[3 * i + 2]; }
}
static void w32le(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> 8 * i); }

static size_t encode8(lgf_codec *k, const uint8_t *pic, uint8_t *out) {
    const lgf_header *h = &k->h; const size_t np = (size_t)h->width * h->height;
    switch (h->layout) {
    case LGF_RGB: return lp_encode(k->c[0], pic, out, NULL);
    case LGF_YUV444: inter3(pic + np, pic, pic + 2 * np, np, k->buf[0]); return lp_encode(k->c[0], k->buf[0], out, NULL); /* U,Y,V */
    case LGF_GRAY: inter3(NULL, pic, NULL, np, k->buf[0]); return lp_encode(k->c[0], k->buf[0], out, NULL);
    default: {
        const size_t nc = (size_t)k->w[1] * k->ht[1];
        inter3(NULL, pic, NULL, np, k->buf[0]);
        inter3(pic + np, pic + np + nc, NULL, nc, k->buf[1]);
        const size_t a = lp_encode(k->c[0], k->buf[0], out + 4, NULL);
        if (!a) return 0;
        const size_t b = lp_encode(k->c[1], k->buf[1], out + 4 + a, NULL);
        if (!b) return 0;
        w32le(out, (uint32_t)a);
        return 4 + a + b;
    }
    }
}
static int decode8(lgf_codec *k, const uint8_t *in, size_t len, uint8_t *pic) {
    const lgf_header *h = &k->h; const size_t np = (size_t)h->width * h->height;
    switch (h->layout) {
    case LGF_RGB:
        if (lp_decode(k->c[0], in, len, pic) != len) { k->err = lp_error(k->c[0]); return 0; }
        return 1;
    case LGF_YUV444:
        if (lp_decode(k->c[0], in, len, k->buf[0]) != len) { k->err = lp_error(k->c[0]); return 0; }
        deinter3(k->buf[0], np, pic + np, pic, pic + 2 * np); return 1;
    case LGF_GRAY:
        if (lp_decode(k->c[0], in, len, k->buf[0]) != len) { k->err = lp_error(k->c[0]); return 0; }
        deinter3(k->buf[0] + 1, np, pic, NULL, NULL); return 1;
    default: {
        if (len < 4) { k->err = -1; return 0; }
        const size_t a = g32(in);
        if (a == 0 || a > len - 4) { k->err = -1; return 0; }
        if (lp_decode(k->c[0], in + 4, a, k->buf[0]) != a) { k->err = lp_error(k->c[0]); return 0; }
        if (lp_decode(k->c[1], in + 4 + a, len - 4 - a, k->buf[1]) != len - 4 - a) { k->err = lp_error(k->c[1]); return 0; }
        const size_t nc = (size_t)k->w[1] * k->ht[1];
        deinter3(k->buf[0] + 1, np, pic, NULL, NULL);
        deinter3(k->buf[1], nc, pic + np, pic + np + nc, NULL);
        return 1;
    }
    }
}

/* 10-bit: record = u32 base length | base (the 8-bit record of the top 8 bits) | u8 flags | per plane a low-pair
   record. Pictures: 16-bit little-endian samples, 0..1023. Version 4 (lowpair4): flags bit 0 = restart; planes are
   encoded in parallel, and decoded as (plane, band) jobs in parallel after each plane's head. Version 3 (lowpair, decode
   only): flags bit 0 = key; planes in parallel. Output identical with any thread count. */

/* Jobs 0..n-1 are claimed, never waited for unstarted: the caller runs every job no thread has claimed yet and waits
   only for jobs a running thread claimed. A thread that starts late (WASM: threads beyond the preallocated pool start
   when the worker yields) finds nothing left and exits. Shared state is reference counted; threads are detached. */
typedef void (*jobfn)(void *arg, int j);
#ifdef LP_THREADS
typedef struct jrun { pthread_mutex_t m; pthread_cond_t c; int refs, next, n, done; jobfn fn; void *arg; } jrun;
static void jrun_drop(jrun *r) {
    pthread_mutex_lock(&r->m); const int last = --r->refs == 0; pthread_mutex_unlock(&r->m);
    if (last) { pthread_mutex_destroy(&r->m); pthread_cond_destroy(&r->c); free(r); }
}
static int jrun_claim(jrun *r) {   /* next job, -1 none */
    pthread_mutex_lock(&r->m); const int j = r->next < r->n ? r->next++ : -1; pthread_mutex_unlock(&r->m);
    return j;
}
static void *jworker(void *v) {
    jrun *r = (jrun *)v;
    for (int j; (j = jrun_claim(r)) >= 0; ) { r->fn(r->arg, j); pthread_mutex_lock(&r->m); r->done++; pthread_cond_signal(&r->c); pthread_mutex_unlock(&r->m); }
    jrun_drop(r);
    return NULL;
}
#endif
/* jobs_start spawns workers (helper: the caller joins in jobs_wait, so one fewer); jobs_wait runs what no worker has
   claimed and waits for the rest. Without threads every job runs in jobs_wait. */
typedef struct { jobfn fn; void *arg; int n; void *r; } jobs;
static void jobs_start(const lgf_codec *k, jobs *J, int n, jobfn fn, void *arg, int helper) {
    J->fn = fn; J->arg = arg; J->n = n; J->r = NULL;
#ifdef LP_THREADS
    const int want = helper ? k->threads - 1 : k->threads, cap = helper ? n - 1 : n, nt = want < cap ? want : cap;
    if (k->threads <= 1 || nt <= 0) return;
    jrun *r = (jrun *)calloc(1, sizeof *r);
    if (!r) return;
    if (pthread_mutex_init(&r->m, NULL)) { free(r); return; }
    if (pthread_cond_init(&r->c, NULL)) { pthread_mutex_destroy(&r->m); free(r); return; }
    r->refs = 1; r->n = n; r->fn = fn; r->arg = arg;
    for (int t = 0; t < nt; t++) {
        pthread_t th; pthread_attr_t at;
        pthread_mutex_lock(&r->m); r->refs++; pthread_mutex_unlock(&r->m);
        int ok = !pthread_attr_init(&at);
        if (ok) { pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED); ok = !pthread_create(&th, &at, jworker, r); pthread_attr_destroy(&at); }
        if (!ok) { pthread_mutex_lock(&r->m); r->refs--; pthread_mutex_unlock(&r->m); }
    }
    J->r = r;
#else
    (void)k; (void)helper;
#endif
}
static void jobs_wait(jobs *J) {
#ifdef LP_THREADS
    jrun *r = (jrun *)J->r;
    if (r) {
        int own = 0;
        for (int j; (j = jrun_claim(r)) >= 0; own++) J->fn(J->arg, j);
        pthread_mutex_lock(&r->m);
        while (r->done + own < J->n) pthread_cond_wait(&r->c, &r->m);
        pthread_mutex_unlock(&r->m);
        jrun_drop(r); J->r = NULL;
        return;
    }
#endif
    for (int j = 0; j < J->n; j++) J->fn(J->arg, j);
}
static void run_jobs(const lgf_codec *k, int n, jobfn fn, void *arg) { jobs J; jobs_start(k, &J, n, fn, arg, 1); jobs_wait(&J); }

typedef struct { lgf_codec *k; int key; const uint8_t *in[3]; size_t len[3], res[3]; } pjobs;
static void enc_plane(void *a, int p) {   /* version 4 */
    pjobs *j = (pjobs *)a; lgf_codec *k = j->k;
    j->res[p] = lowpair4_encode(k->l4[p], k->hi + k->poff[p], k->lo + k->poff[p], j->key, k->pout[p]);
}
static void dec_plane3(void *a, int p) {   /* version 3 */
    pjobs *j = (pjobs *)a; lgf_codec *k = j->k;
    j->res[p] = lowpair_decode(k->lp[p], k->hi + k->poff[p], j->in[p], j->len[p], j->key, k->lo + k->poff[p]);
}
static void join10(const uint8_t *hi, const uint8_t *lo, size_t n, uint8_t *pic) {   /* 16-bit little-endian samples */
    for (size_t i = 0; i < n; i++) { const uint32_t v = (uint32_t)hi[i] << 2 | lo[i]; pic[2 * i] = (uint8_t)v; pic[2 * i + 1] = (uint8_t)(v >> 8); }
}
typedef struct { lgf_codec *k; int first[4]; uint8_t *ok, *pic, *hi, *lo; } bjobs;   /* job j: plane p with first[p] <= j < first[p + 1] */
static void dec_band(void *a, int j) {   /* one band, then its rows of the picture */
    bjobs *b = (bjobs *)a; lgf_codec *k = b->k; int p = 0;
    while (j >= b->first[p + 1]) p++;
    const int ok = lowpair4_band(k->l4[p], b->hi + k->poff[p], j - b->first[p], b->lo + k->poff[p]);
    b->ok[j] = (uint8_t)ok;
    if (ok) { uint32_t y0, y1; lowpair4_band_rows(k->l4[p], j - b->first[p], &y0, &y1);
              const size_t o = k->poff[p] + (size_t)y0 * k->pw[p]; join10(b->hi + o, b->lo + o, (size_t)(y1 - y0) * k->pw[p], b->pic + 2 * o); }
}
/* version 4 low pairs of one record (rec: its plane records), after its base is in hi: begin every plane, then the
   (plane, band) jobs; returns the job count, -1 damaged. b->ok must hold the jobs. */
static int v4_begin(lgf_codec *k, bjobs *b, const uint8_t *in, size_t len, size_t o, uint8_t *pic, size_t plen[3]) {
    const int fl = in[o++];
    if (fl & ~1) return -1;
    const uint8_t *pr[3];
    for (int p = 0; p < k->np; p++) { /* each plane record: u8 mode, u32 payload bytes, payload */
        if (len - o < 5 || g32(in + o + 1) > len - o - 5) return -1;
        pr[p] = in + o; plen[p] = 5 + (size_t)g32(in + o + 1); o += plen[p];
    }
    if (o != len) return -1;
    b->k = k; b->pic = pic; b->first[0] = 0;
    for (int p = 0; p < k->np; p++) {
        const int nb = lowpair4_begin(k->l4[p], b->hi + k->poff[p], pr[p], plen[p], fl & 1, b->lo + k->poff[p]);
        if (nb < 0) return -1;
        b->first[p + 1] = b->first[p] + nb;
    }
    for (int p = k->np; p < 3; p++) b->first[p + 1] = b->first[p];
    return b->first[k->np];
}
static int v4_end(lgf_codec *k, bjobs *b, const size_t plen[3]) {   /* 1 ok */
    int ok = 1;
    for (int j = 0; j < b->first[k->np]; j++) ok &= b->ok[j];
    for (int p = 0; ok && p < k->np; p++) {
        if (lowpair4_end(k->l4[p], b->lo + k->poff[p]) != plen[p]) ok = 0;
        else if (b->first[p + 1] == b->first[p]) join10(b->hi + k->poff[p], b->lo + k->poff[p], (size_t)k->pw[p] * k->ph[p], b->pic + 2 * k->poff[p]);   /* raw plane */
    }
    return ok;
}
static int max_jobs(const lgf_codec *k) { int n = 0; for (int p = 0; p < k->np; p++) n += (int)((k->ph[p] + 15) / 16); return n; }

size_t lgf_codec_encode(lgf_codec *k, const uint8_t *pic, int key, uint8_t *out) {
    if (key) lgf_codec_reset(k);
    if (k->h.depth <= 8) return encode8(k, pic, out);
    if (!k->v4) return 0;   /* version 3 is read only */
    const size_t n = k->poff[k->np - 1] + (size_t)k->pw[k->np - 1] * k->ph[k->np - 1];
    for (size_t i = 0; i < n; i++) {
        const uint32_t v = (uint32_t)pic[2 * i] | (uint32_t)pic[2 * i + 1] << 8;
        if (v > 1023) return 0;
        k->hi[i] = (uint8_t)(v >> 2); k->lo[i] = (uint8_t)(v & 3);
    }
    for (int p = 0; p < k->np; p++)
        if (!k->pout[p] && !(k->pout[p] = (uint8_t *)malloc(lowpair4_cap(k->pw[p], k->ph[p])))) return 0;
    const size_t a = encode8(k, k->hi, out + 4);
    if (!a) return 0;
    w32le(out, (uint32_t)a);
    pjobs jb; memset(&jb, 0, sizeof jb); jb.k = k; jb.key = key;   /* restart at every keyframe */
    run_jobs(k, k->np, enc_plane, &jb);
    size_t o = 4 + a;
    out[o++] = (uint8_t)(key ? 1 : 0);
    for (int p = 0; p < k->np; p++) {
        if (!jb.res[p]) return 0;
        memcpy(out + o, k->pout[p], jb.res[p]); o += jb.res[p];
    }
    return o;
}
int lgf_codec_decode(lgf_codec *k, const uint8_t *in, size_t len, uint8_t *pic) {
    k->err = 0;
    if (k->h.depth <= 8) return decode8(k, in, len, pic);
    if (len < 5) { k->err = -1; return 0; }
    const size_t a = g32(in);
    if (a == 0 || a > len - 5) { k->err = -1; return 0; }
    if (!decode8(k, in + 4, a, k->hi)) return 0;
    if (!k->v4) {
        size_t o = 4 + a;
        const int fl = in[o++];
        if (fl & ~1) { k->err = -1; return 0; }
        pjobs jb; memset(&jb, 0, sizeof jb); jb.k = k; jb.key = fl & 1;
        for (int p = 0; p < k->np; p++) {
            if (len - o < 5 || g32(in + o + 1) > len - o - 5) { k->err = -1; return 0; }
            jb.in[p] = in + o; jb.len[p] = 5 + (size_t)g32(in + o + 1); o += jb.len[p];
        }
        if (o != len) { k->err = -1; return 0; }
        run_jobs(k, k->np, dec_plane3, &jb);
        for (int p = 0; p < k->np; p++) if (jb.res[p] != jb.len[p]) { k->err = -1; return 0; }
        join10(k->hi, k->lo, k->poff[k->np - 1] + (size_t)k->pw[k->np - 1] * k->ph[k->np - 1], pic);
        return 1;
    }
    bjobs bj; size_t plen[3]; uint8_t okb[512];
    const int mj = max_jobs(k); bj.ok = mj <= 512 ? okb : (uint8_t *)malloc((size_t)mj); bj.hi = k->hi; bj.lo = k->lo;
    if (!bj.ok) { k->err = -1; return 0; }
    const int nj = v4_begin(k, &bj, in, len, 4 + a, pic, plen);
    int ok = nj >= 0;
    if (ok) { run_jobs(k, nj, dec_band, &bj); ok = v4_end(k, &bj, plen); }
    if (bj.ok != okb) free(bj.ok);
    if (!ok) { k->err = -1; return 0; }
    return 1;
}

/* pipelined decode: two slots; the low pairs of the frame in flight decode on worker threads while the next record's
   base decodes on the caller's thread (and its slice threads) */
struct lgf_pipe {
    uint8_t *rec[2], *hi[2], *lo[2], *pic[2], *ok; size_t cap;
    long n; int pending, err;
    jobs J; bjobs bj; size_t plen[3];
};
static void pipe_drain(lgf_codec *k) { if (k->pipe && k->pipe->pending) { jobs_wait(&k->pipe->J); k->pipe->pending = 0; } }
static void pipe_free(lgf_codec *k) {
    struct lgf_pipe *P = k->pipe; if (!P) return;
    pipe_drain(k);
    for (int i = 0; i < 2; i++) { free(P->rec[i]); free(P->hi[i]); free(P->lo[i]); free(P->pic[i]); }
    free(P->ok); free(P); k->pipe = NULL;
}
const uint8_t *lgf_codec_push(lgf_codec *k, const uint8_t *in, size_t len, int *ok) {
    *ok = 1; k->err = 0;
    if (k->h.depth <= 8 || !k->v4) {   /* no pipeline: the picture of this record */
        if (!in) return NULL;
        if (!k->pic1 && !(k->pic1 = (uint8_t *)malloc(lgf_picture_bytes(&k->h)))) { *ok = 0; k->err = -1; return NULL; }
        if (!lgf_codec_decode(k, in, len, k->pic1)) { *ok = 0; return NULL; }
        return k->pic1;
    }
    struct lgf_pipe *P = k->pipe;
    if (!P) {
        if (!(P = k->pipe = (struct lgf_pipe *)calloc(1, sizeof *P))) { *ok = 0; k->err = -1; return NULL; }
        const size_t n = k->poff[k->np - 1] + (size_t)k->pw[k->np - 1] * k->ph[k->np - 1];
        P->cap = record_cap(&k->h); P->ok = (uint8_t *)malloc((size_t)max_jobs(k) + 1);
        int good = P->ok != NULL;
        for (int i = 0; i < 2; i++) {
            P->rec[i] = (uint8_t *)malloc(P->cap); P->hi[i] = (uint8_t *)malloc(n); P->lo[i] = (uint8_t *)malloc(n); P->pic[i] = (uint8_t *)malloc(2 * n);
            good &= P->rec[i] && P->hi[i] && P->lo[i] && P->pic[i];
        }
        if (!good) { pipe_free(k); *ok = 0; k->err = -1; return NULL; }
    }
    if (P->err) { *ok = 0; k->err = -1; return NULL; }   /* a damaged record stops the pipeline until a reset */
    const int s = (int)(P->n & 1);
    int bad = 0; size_t a = 0;
    if (in) {   /* base of this record, while the frame in flight finishes its low pairs */
        if (len < 5 || len > P->cap) bad = 1;
        else {
            memcpy(P->rec[s], in, len); a = g32(P->rec[s]);
            if (a == 0 || a > len - 5 || !decode8(k, P->rec[s] + 4, a, P->hi[s])) bad = 1;
        }
    }
    const uint8_t *ret = NULL;
    if (P->pending) {
        jobs_wait(&P->J); P->pending = 0;
        if (v4_end(k, &P->bj, P->plen)) ret = P->pic[s ^ 1];
        else { P->err = 1; *ok = 0; k->err = -1; return NULL; }
    }
    if (in && !bad) {
        P->bj.ok = P->ok; P->bj.hi = P->hi[s]; P->bj.lo = P->lo[s];
        const int nj = v4_begin(k, &P->bj, P->rec[s], len, 4 + a, P->pic[s], P->plen);
        if (nj < 0) bad = 1;
        else { jobs_start(k, &P->J, nj, dec_band, &P->bj, 0); P->pending = 1; }
    }
    if (bad) {   /* the picture before it is still good: return it, report the damage on the next push */
        P->err = 1;
        if (!ret) { *ok = 0; k->err = -1; }
        return ret;
    }
    if (in) P->n++;
    return ret;
}
static void pipe_reset(lgf_codec *k) { if (k->pipe) { pipe_drain(k); k->pipe->n = 0; k->pipe->err = 0; } }
