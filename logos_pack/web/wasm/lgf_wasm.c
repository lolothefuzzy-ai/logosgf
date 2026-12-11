/* Browser decoder: one logos_pack frame in, RGB or RGBA out. Built with web/wasm/build.sh in two variants:
 * lgfdec (one thread) and lgfdec_mt (pthreads: slice threads, needs a cross-origin isolated page). Same output. */
#include "logos_pack.h"
#include <stdlib.h>
#include <string.h>
#include <emscripten.h>

typedef struct { lp_ctx *c; int w, h; uint8_t *rgb; } wdec;

EMSCRIPTEN_KEEPALIVE wdec *wd_create(int w, int h, int threads) {
    wdec *d = (wdec *)calloc(1, sizeof *d);
    if (!d) return NULL;
    lp_config cfg; memset(&cfg, 0, sizeof cfg);
    cfg.mem_limit = (size_t)1 << 30;
#ifdef LP_THREADS
    cfg.threads = threads < 1 ? 1 : threads > 16 ? 16 : threads;
#else
    (void)threads;
#endif
    d->c = lp_create_cfg(w, h, &cfg); d->w = w; d->h = h; d->rgb = (uint8_t *)malloc((size_t)w * h * 3);
    if (!d->c || !d->rgb) { if (d->c) lp_destroy(d->c); free(d->rgb); free(d); return NULL; }
    return d;
}
/* returns 1 on success, 0 if the frame is damaged or out of order (lp_error tells why) */
EMSCRIPTEN_KEEPALIVE int wd_decode(wdec *d, const uint8_t *in, int len, uint8_t *rgba) {
    if (lp_decode(d->c, in, (size_t)len, d->rgb) != (size_t)len) return 0;
    const size_t n = (size_t)d->w * d->h;
    const uint8_t *s = d->rgb;
    for (size_t i = 0; i < n; i++, s += 3, rgba += 4) { rgba[0] = s[0]; rgba[1] = s[1]; rgba[2] = s[2]; rgba[3] = 255; }
    return 1;
}
/* RGB24 out (WebGL uploads it as is): returns a pointer to the decoder's frame buffer, NULL if the frame is damaged */
EMSCRIPTEN_KEEPALIVE const uint8_t *wd_decode_rgb(wdec *d, const uint8_t *in, int len) {
    return lp_decode(d->c, in, (size_t)len, d->rgb) == (size_t)len ? d->rgb : NULL;
}
EMSCRIPTEN_KEEPALIVE int wd_threads(void) {
#ifdef LP_THREADS
    return 1;
#else
    return 0;
#endif
}
EMSCRIPTEN_KEEPALIVE int wd_error(wdec *d) { return lp_error(d->c); }
EMSCRIPTEN_KEEPALIVE void wd_reset(wdec *d) { lp_reset(d->c); }
EMSCRIPTEN_KEEPALIVE void wd_destroy(wdec *d) { if (d) { lp_destroy(d->c); free(d->rgb); free(d); } }
EMSCRIPTEN_KEEPALIVE void *wd_malloc(int n) { return malloc((size_t)n); }
EMSCRIPTEN_KEEPALIVE void wd_free(void *p) { free(p); }
