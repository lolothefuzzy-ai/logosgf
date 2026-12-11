/* lgf: .lgf container reader / writer (format in include/lgf.h) */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#if !defined(_WIN32) && !defined(_FILE_OFFSET_BITS)
#define _FILE_OFFSET_BITS 64
#endif
#include "lgf.h"
#include "logos_pack.h"
#include <stdlib.h>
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
    memcpy(o, MAGIC, 8); p16(o + 8, LGF_VERSION); p16(o + 10, LGF_HDR);
    p32(o + 12, h->width); p32(o + 16, h->height); p32(o + 20, h->fps_num); p32(o + 24, h->fps_den);
    p32(o + 28, h->frames); p64(o + 32, h->index_offset); p32(o + 40, h->flags); p32(o + 44, h->max_frame);
    p32(o + 60, lgf_crc32(o, 60));
}
int lgf_get_header(const uint8_t in[LGF_HDR], lgf_header *h) {
    if (memcmp(in, MAGIC, 8) || g16(in + 8) != LGF_VERSION || g16(in + 10) != LGF_HDR || g32(in + 60) != lgf_crc32(in, 60)) return 0;
    h->width = g32(in + 12); h->height = g32(in + 16); h->fps_num = g32(in + 20); h->fps_den = g32(in + 24);
    h->frames = g32(in + 28); h->index_offset = g64(in + 32); h->flags = g32(in + 40); h->max_frame = g32(in + 44);
    if (!h->width || !h->height || h->width > LGF_MAX_DIM || h->height > LGF_MAX_DIM || !h->fps_num || !h->fps_den) return 0;
    return 1;
}

struct lgf_writer {
    FILE *f; lgf_header h; uint64_t pos; int ok;
    lgf_key *keys; uint32_t nk, ck;
};
lgf_writer *lgf_open_write(FILE *f, uint32_t w, uint32_t h, uint32_t fps_num, uint32_t fps_den) {
    lgf_writer *wr = (lgf_writer *)calloc(1, sizeof *wr);
    if (!wr) return NULL;
    wr->f = f; wr->h.width = w; wr->h.height = h; wr->h.fps_num = fps_num ? fps_num : 30; wr->h.fps_den = fps_den ? fps_den : 1;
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
            if (ok) { wr->h.index_offset = at; wr->h.flags |= 1; }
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
    rd->maxf = lp_max_frame_bytes((int)rd->h.width, (int)rd->h.height);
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
