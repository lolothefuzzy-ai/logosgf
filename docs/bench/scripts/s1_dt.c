/* S1 decode timing harness (spec §78): all records of an .lgf in memory, decoded REPS times with THREADS threads
   (lgf_codec_decode), a new codec each rep. Rep 0 only hashes every decoded picture (FNV-1a over 8-byte words: the
   identity check) and is not timed. Prints ms per frame: the best whole rep, or with DT_FMIN set, the sum over frames
   of each frame's fastest time (interference on a shared VM only adds time, so the per-frame minimum filters it).
   Build: cc -O3 -march=native -DLP_THREADS -Iinclude s1_dt.c src/*.c -lm -lpthread. Usage: s1_dt FILE.lgf THREADS REPS */
#define _POSIX_C_SOURCE 200809L
#include "lgf.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
int main(int argc, char **argv) {
    if (argc < 4) return 9;
    FILE *f = fopen(argv[1], "rb"); lgf_header h; lgf_reader *rd = lgf_open_read(f, &h); if (!rd) return 1;
    uint8_t **rec = NULL; size_t *len = NULL; int n = 0, key, r; uint8_t *fr; size_t L;
    while ((r = lgf_next(rd, &fr, &L, &key)) == 1) { rec = realloc(rec, (n + 1) * sizeof *rec); len = realloc(len, (n + 1) * sizeof *len); rec[n] = malloc(L); memcpy(rec[n], fr, L); len[n] = L; n++; }
    lp_config cfg; memset(&cfg, 0, sizeof cfg); cfg.threads = atoi(argv[2]); cfg.mem_limit = (size_t)1 << 31;
    const size_t P = lgf_picture_bytes(&h); uint8_t *pic = malloc(P); double best = 1e9; unsigned long long hs = 0;
    double *fmin = malloc(n * sizeof *fmin); for (int i = 0; i < n; i++) fmin[i] = 1e9;
    for (int rep = 0; rep < atoi(argv[3]); rep++) {
        lgf_codec *c = lgf_codec_create(&h, &cfg); unsigned long long hh = 1469598103934665603ULL;
        double t0 = now();
        for (int i = 0; i < n; i++) { const double f0 = now();
            if (!lgf_codec_decode(c, rec[i], len[i], pic)) { printf("decode failed frame %d\n", i); return 2; }
            const double fd = now() - f0;
            if (rep > 0 && fd < fmin[i]) fmin[i] = fd;
            if (rep == 0) for (size_t k = 0; k < P; k += 8) { unsigned long long v; memcpy(&v, pic + k, P - k >= 8 ? 8 : P - k); hh = (hh ^ v) * 1099511628211ULL; } }
        double t = now() - t0; if (rep == 0) { hs = hh; t = 1e9; } /* rep 0 hashes (not timed) */
        if (t < best) best = t; lgf_codec_destroy(c);
    }
    if (getenv("DT_FMIN")) { best = 0; for (int i = 0; i < n; i++) best += fmin[i]; } /* sum of per-frame minima */
    printf("%s %ux%u frames %d threads %s: %.2f ms/frame (%.1f fps) hash %016llx\n", argv[1], h.width, h.height, n, argv[2], 1e3 * best / n, n / best, hs);
    return 0;
}
