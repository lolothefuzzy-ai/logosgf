/* Browser decoder: one .lgf frame record in, the picture out in the file's own pixel format (lgf_picture_bytes:
 * rgb24, or Y / U / V planes), for WebGL upload; or RGBA for the 2D-canvas fallback. 10-bit files are decoded in full
 * (every frame verifies its low pairs) and shown at 8 bits: each sample rounded, min(255, (v + 2) >> 2). Built with web/wasm/build.sh in
 * two variants: lgfdec (one thread) and lgfdec_mt (pthreads: slice threads, needs a cross-origin isolated page).
 * Output is identical in both. */
#include "lgf.h"
#include "logos_pack.h"
#include <stdlib.h>
#include <string.h>
#include <emscripten.h>

typedef struct { lgf_codec *k; lgf_header h; uint8_t *pic; size_t pb; uint8_t *wide; const uint8_t *last; int ok; } wdec;  /* wide: 10-bit picture; last: the picture wd_rgba converts */

/* hdr: the file's 64-byte header. Returns NULL if it is not a valid header or the decoder cannot be created. */
EMSCRIPTEN_KEEPALIVE wdec *wd_open(const uint8_t *hdr, int threads) {
    wdec *d = (wdec *)calloc(1, sizeof *d);
    if (!d) return NULL;
    if (!lgf_get_header(hdr, &d->h)) { free(d); return NULL; }
    lp_config cfg; memset(&cfg, 0, sizeof cfg);
    cfg.mem_limit = (size_t)1 << 30;
#ifdef LP_THREADS
    cfg.threads = threads < 1 ? 1 : threads > 16 ? 16 : threads;
#else
    (void)threads;
#endif
    d->k = lgf_codec_create(&d->h, &cfg);
    lgf_header h8 = d->h; h8.depth = 8; d->pb = lgf_picture_bytes(&h8); d->pic = (uint8_t *)malloc(d->pb);
    if (d->h.depth > 8) d->wide = (uint8_t *)malloc(2 * d->pb);
    if (!d->k || !d->pic || (d->h.depth > 8 && !d->wide)) { lgf_codec_destroy(d->k); free(d->pic); free(d->wide); free(d); return NULL; }
    return d;
}
EMSCRIPTEN_KEEPALIVE int wd_picture_bytes(wdec *d) { return (int)d->pb; }
/* the picture (lgf_picture_bytes, the file's pixel format), or NULL if the frame is damaged */
static const uint8_t *narrow(wdec *d, const uint8_t *w) {   /* 10-bit picture shown at 8 bits */
    for (size_t i = 0; i < d->pb; i++) { const unsigned v = ((unsigned)w[2 * i] | (unsigned)w[2 * i + 1] << 8) + 2; d->pic[i] = (uint8_t)(v > 1023 ? 255 : v >> 2); }
    return d->last = d->pic;
}
EMSCRIPTEN_KEEPALIVE const uint8_t *wd_decode(wdec *d, const uint8_t *in, int len) {
    if (!d->wide) return lgf_codec_decode(d->k, in, (size_t)len, d->pic) ? (d->last = d->pic) : NULL;
    if (!lgf_codec_decode(d->k, in, (size_t)len, d->wide)) return NULL;
    return narrow(d, d->wide);
}
/* pipelined (lgf_codec_push): the next picture in order, or NULL (none ready yet, or damaged: wd_ok). len < 0 flushes. */
EMSCRIPTEN_KEEPALIVE const uint8_t *wd_push(wdec *d, const uint8_t *in, int len) {
    const uint8_t *p = lgf_codec_push(d->k, len >= 0 ? in : NULL, len >= 0 ? (size_t)len : 0, &d->ok);
    if (!p) return NULL;
    return d->wide ? narrow(d, p) : (d->last = p);
}
EMSCRIPTEN_KEEPALIVE int wd_ok(wdec *d) { return d->ok; }

/* 2D-canvas fallback: the last picture as RGBA. YUV uses the file's matrix and range (unknown: BT.709 from 720 lines,
 * else BT.601; limited range, but full for gray as ffmpeg), chroma by nearest sample. The WebGL path interpolates chroma bilinearly instead. */
static void coefs(const lgf_header *h, double *kr, double *kb) {
    int m = h->matrix;
    if (m == 2 || m == 0 || m == 3 || m > 10 || m == 8) m = h->height >= 720 ? 1 : 6;
    switch (m) {
    case 1: *kr = 0.2126; *kb = 0.0722; break;
    case 4: *kr = 0.30; *kb = 0.11; break;
    case 7: *kr = 0.212; *kb = 0.087; break;
    case 9: case 10: *kr = 0.2627; *kb = 0.0593; break;
    default: *kr = 0.299; *kb = 0.114; break;
    }
}
static inline uint8_t clamp8(double v) { return v <= 0 ? 0 : v >= 255 ? 255 : (uint8_t)(v + 0.5); }
EMSCRIPTEN_KEEPALIVE void wd_rgba(wdec *d, uint8_t *o) {
    const lgf_header *h = &d->h; const uint32_t W = h->width, H = h->height; const uint8_t *p = d->last ? d->last : d->pic;
    if (h->layout == LGF_RGB) {
        for (size_t i = 0, n = (size_t)W * H; i < n; i++) { o[4 * i] = p[3 * i]; o[4 * i + 1] = p[3 * i + 1]; o[4 * i + 2] = p[3 * i + 2]; o[4 * i + 3] = 255; }
        return;
    }
    const int full = h->range == 1 || (h->range == 2 && h->layout == LGF_GRAY);
    const double ys = full ? 1.0 : 255.0 / 219, yo = full ? 0 : 16, cs = full ? 1.0 : 255.0 / 224;
    double kr, kb; coefs(h, &kr, &kb); const double kg = 1 - kr - kb;
    uint32_t cw, ch; lgf_plane_dims(h, 1, &cw, &ch);
    const uint8_t *Y = p, *U = p + (size_t)W * H, *V = U + (size_t)cw * ch;
    for (uint32_t y = 0; y < H; y++)
        for (uint32_t x = 0; x < W; x++) {
            const double yy = (Y[(size_t)y * W + x] - yo) * ys;
            double u = 0, v = 0;
            if (h->layout != LGF_GRAY) {
                const size_t ci = (size_t)(y >> h->csy) * cw + (x >> h->csx);
                u = (U[ci] - 128.0) * cs; v = (V[ci] - 128.0) * cs;
            }
            uint8_t *q = o + 4 * ((size_t)y * W + x);
            q[0] = clamp8(yy + 2 * (1 - kr) * v);
            q[1] = clamp8(yy - (2 * kb * (1 - kb) / kg) * u - (2 * kr * (1 - kr) / kg) * v);
            q[2] = clamp8(yy + 2 * (1 - kb) * u);
            q[3] = 255;
        }
}
EMSCRIPTEN_KEEPALIVE int wd_error(wdec *d) { return lgf_codec_error(d->k); }
EMSCRIPTEN_KEEPALIVE void wd_reset(wdec *d) { lgf_codec_reset(d->k); }
EMSCRIPTEN_KEEPALIVE void wd_destroy(wdec *d) { if (d) { lgf_codec_destroy(d->k); free(d->pic); free(d->wide); free(d); } }
EMSCRIPTEN_KEEPALIVE int wd_threads(void) {
#ifdef LP_THREADS
    return 1;
#else
    return 0;
#endif
}
EMSCRIPTEN_KEEPALIVE void *wd_malloc(int n) { return malloc((size_t)n); }
EMSCRIPTEN_KEEPALIVE void wd_free(void *p) { free(p); }
