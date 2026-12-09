/* lp_multi <raw rgb24 file> <W> <H> <frames> <streams> <threads per stream>
 * Stream-level parallelism: <streams> independent encoder/decoder contexts run concurrently on their own
 * application threads (each stream starts at a different frame offset of the clip), every context using
 * <threads per stream> slice threads. Reports aggregate encode and decode throughput; verifies bit-exact. */
#include "logos_pack.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now(void) { struct timespec t; timespec_get(&t, TIME_UTC); return t.tv_sec + t.tv_nsec * 1e-9; }
typedef struct { const uint8_t *frames; int w, h, n, total, off, threads; uint8_t **enc; size_t *len; int bad; } stream;
static size_t fb_of(const stream *s) { return (size_t)s->w * s->h * 3; }
static void *enc_main(void *a) {
    stream *s = (stream *)a;
    lp_config cfg = {8, 64, 0, getenv("LP_SLICES") ? atoi(getenv("LP_SLICES")) : 0, s->threads, 0, 0, getenv("LP_VMAP") ? atoi(getenv("LP_VMAP")) : 0, 0, 0};
    lp_ctx *e = lp_create_cfg(s->w, s->h, &cfg);
    size_t cap = lp_max_frame_bytes(s->w, s->h);
    for (int i = 0; i < s->n; i++) {
        uint8_t *b = malloc(cap);
        s->len[i] = lp_encode(e, s->frames + fb_of(s) * ((s->off + i) % s->total), b, NULL);
        s->enc[i] = realloc(b, s->len[i]);
    }
    lp_destroy(e);
    return NULL;
}
static void *dec_main(void *a) {
    stream *s = (stream *)a;
    lp_config cfg = {8, 64, 0, getenv("LP_SLICES") ? atoi(getenv("LP_SLICES")) : 0, s->threads, 0, 0, getenv("LP_VMAP") ? atoi(getenv("LP_VMAP")) : 0, 0, 0};
    lp_ctx *d = lp_create_cfg(s->w, s->h, &cfg);
    uint8_t *out = malloc(fb_of(s));
    for (int i = 0; i < s->n; i++) {
        size_t m = lp_decode(d, s->enc[i], s->len[i], out);
        if (m != s->len[i] || memcmp(out, s->frames + fb_of(s) * ((s->off + i) % s->total), fb_of(s))) s->bad++;
    }
    free(out); lp_destroy(d);
    return NULL;
}
int main(int argc, char **argv) {
    if (argc < 7) { fprintf(stderr, "usage: %s file.rgb W H frames streams threads_per_stream\n", argv[0]); return 2; }
    int w = atoi(argv[2]), h = atoi(argv[3]), n = atoi(argv[4]), ns = atoi(argv[5]), tps = atoi(argv[6]);
    size_t fb = (size_t)w * h * 3;
    FILE *fp = fopen(argv[1], "rb");
    if (!fp) { perror("open"); return 1; }
    fseek(fp, 0, SEEK_END); long sz = ftell(fp); fseek(fp, 0, SEEK_SET);
    int total = (int)(sz / (long)fb);
    if (total > n) total = n;
    uint8_t *frames = malloc(fb * total);
    if (!frames || fread(frames, fb, total, fp) != (size_t)total) { fprintf(stderr, "read failed\n"); return 1; }
    fclose(fp);
    stream *s = calloc(ns, sizeof *s);
    pthread_t *th = malloc(ns * sizeof *th);
    for (int i = 0; i < ns; i++) {
        s[i] = (stream){frames, w, h, n, total, i * total / ns, tps, calloc(n, sizeof(uint8_t *)), malloc(n * sizeof(size_t)), 0};
        if (!s[i].enc || !s[i].len) { fprintf(stderr, "alloc failed\n"); return 1; }
    }
    double t0 = now();
    for (int i = 0; i < ns; i++) pthread_create(&th[i], NULL, enc_main, &s[i]);
    for (int i = 0; i < ns; i++) pthread_join(th[i], NULL);
    double te = now() - t0;
    t0 = now();
    for (int i = 0; i < ns; i++) pthread_create(&th[i], NULL, dec_main, &s[i]);
    for (int i = 0; i < ns; i++) pthread_join(th[i], NULL);
    double td = now() - t0;
    int bad = 0; size_t bytes = 0;
    for (int i = 0; i < ns; i++) { bad += s[i].bad; for (int k = 0; k < n; k++) bytes += s[i].len[k]; }
    double fr = (double)ns * n;
    printf("streams %d x threads %d: encode %.1f fps total (%.0f MB/s)  decode %.1f fps total (%.0f MB/s)  ratio %.1f  %s\n",
           ns, tps, fr / te, fr * fb / te / 1e6, fr / td, fr * fb / td / 1e6, fr * fb / bytes, bad ? "FAIL" : "PASS");
    return bad != 0;
}
