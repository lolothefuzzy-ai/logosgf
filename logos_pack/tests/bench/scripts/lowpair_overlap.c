/* Spec §74 overlap prototype driver (built by lowpair_overlap.sh): serial vs 2-stage pipeline (base of t+1 || low pair of t). Usage: ov FILE.lgf THREADS [reps] */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <semaphore.h>
#include <time.h>
#include "lgf.h"
int ov_base(lgf_codec *k, const uint8_t *in, size_t len, uint8_t *hi);
int ov_low(lgf_codec *k, const uint8_t *in, size_t len, const uint8_t *hi, uint8_t *pic);
size_t ov_hibytes(const lgf_codec *k);
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static uint8_t **rec; static size_t *rl; static int nf; static lgf_codec *K; static uint8_t *H[2]; static sem_t fre[2], ful[2];
static uint64_t hsh(const uint8_t *p, size_t n, uint64_t h) { for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 1099511628211ull; return h; }
static void *base_thr(void *v) { (void)v;
    for (int t = 0; t < nf; t++) { sem_wait(&fre[t & 1]); if (!ov_base(K, rec[t], rl[t], H[t & 1])) { fprintf(stderr, "base fail\n"); exit(1); } sem_post(&ful[t & 1]); }
    return NULL; }
int main(int argc, char **argv) {
    FILE *f = fopen(argv[1], "rb"); lgf_header h; lgf_reader *rd = lgf_open_read(f, &h); const int T = atoi(argv[2]); const int reps = argc > 3 ? atoi(argv[3]) : 3;
    rec = malloc(sizeof *rec * 4096); rl = malloc(sizeof *rl * 4096); uint8_t *fr; size_t len; int key;
    while (lgf_next(rd, &fr, &len, &key) == 1) { rec[nf] = malloc(len); memcpy(rec[nf], fr, len); rl[nf++] = len; }
    lp_config cfg; memset(&cfg, 0, sizeof cfg); cfg.threads = T;
    const size_t pb = lgf_picture_bytes(&h); uint8_t *pic = malloc(pb);
    double best_s = 1e9, best_p = 1e9, tb = 0, tl = 0; uint64_t hs = 0, hp = 0;
    for (int r = 0; r < reps; r++) {
        K = lgf_codec_create(&h, &cfg); H[0] = malloc(ov_hibytes(K)); H[1] = malloc(ov_hibytes(K));
        double t0 = now(), b = 0, l = 0; hs = 14695981039346656037ull;
        for (int t = 0; t < nf; t++) { double a = now(); if (!ov_base(K, rec[t], rl[t], H[0])) return 1; double m = now(); if (!ov_low(K, rec[t], rl[t], H[0], pic)) return 1; l += now() - m; b += m - a; hs = hsh(pic, pb, hs); }
        double ts = now() - t0; if (ts < best_s) { best_s = ts; tb = b; tl = l; }
        lgf_codec_destroy(K);
        K = lgf_codec_create(&h, &cfg); hp = 14695981039346656037ull;
        for (int i = 0; i < 2; i++) { sem_init(&fre[i], 0, 1); sem_init(&ful[i], 0, 0); }
        t0 = now(); pthread_t th; pthread_create(&th, NULL, base_thr, NULL);
        for (int t = 0; t < nf; t++) { sem_wait(&ful[t & 1]); if (!ov_low(K, rec[t], rl[t], H[t & 1], pic)) return 1; sem_post(&fre[t & 1]); hp = hsh(pic, pb, hp); }
        pthread_join(th, NULL); double tp = now() - t0; if (tp < best_p) best_p = tp;
        lgf_codec_destroy(K); free(H[0]); free(H[1]);
    }
    printf("{\"file\":\"%s\",\"threads\":%d,\"frames\":%d,\"serial_fps\":%.2f,\"base_ms\":%.1f,\"low_ms\":%.1f,\"pipe_fps\":%.2f,\"speedup\":%.2f,\"identical\":%s}\n",
           argv[1], T, nf, nf / best_s, 1e3 * tb / nf, 1e3 * tl / nf, nf / best_p, best_s / best_p, hs == hp ? "true" : "false");
    return 0;
}
