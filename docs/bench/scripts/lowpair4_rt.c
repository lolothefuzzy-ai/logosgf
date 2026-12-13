#define _POSIX_C_SOURCE 200809L
/* P5d harness (spec §77): lowpair4 round trip + bits + encode / decode time per sample against lowpair (P5c), on the
   planes of a 10-bit 4:4:4 y4m. Usage: lowpair4_rt CLIP.y4m FRAMES RESTART_EVERY NAME [BAND_ROWS]
   Build (from logos_pack): cc -O2 -march=native -Iinclude tests/bench/scripts/lowpair4_rt.c src/lowpair.c src/lowpair4.c -lm */
#include "lowpair.h"
#include "lowpair4.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
int main(int argc, char **argv) { if (argc < 5) return 9;
    FILE *f = fopen(argv[1], "rb"); char line[512]; if (!f || !fgets(line, sizeof line, f)) return 1;
    int W = 0, H = 0; for (char *p = line; *p; p++) { if (p[0] == ' ' && p[1] == 'W') W = atoi(p + 2); if (p[0] == ' ' && p[1] == 'H') H = atoi(p + 2); }
    const int NFR = atoi(argv[2]), N = atoi(argv[3]); const size_t n = (size_t)W * H; uint16_t *b = malloc(n * 6);
    uint8_t *hi = malloc(n), *lo = malloc(n), *dl = malloc(n), *o3 = malloc(lowpair_cap(W, H)), *o4 = malloc(lowpair4_cap(W, H));
    size_t b3 = 0, b3r = 0, b4 = 0; uint64_t hsh = 1469598103934665603ull; double t3 = 0, t4 = 0, te4 = 0; int tabs = 0, kers = 0; uint64_t tb = 0;
    lowpair *E3[3], *D3[3], *E3r[3]; lowpair4 *E4[3], *D4[3];
    for (int p = 0; p < 3; p++) { E3[p] = lowpair_create(W, H); D3[p] = lowpair_create(W, H); E3r[p] = lowpair_create(W, H); E4[p] = lowpair4_create(W, H); if (argc > 5) lowpair4_set_band_rows(E4[p], (uint32_t)atoi(argv[5])); D4[p] = lowpair4_create(W, H); }
    for (int t = 0; t < NFR; t++) {
        if (!fgets(line, sizeof line, f) || fread(b, 2, n * 3, f) != n * 3) return 1;
        for (int p = 0; p < 3; p++) {
            for (size_t i = 0; i < n; i++) { hi[i] = (uint8_t)(b[p * n + i] >> 2); lo[i] = b[p * n + i] & 3; }
            size_t L = lowpair_encode(E3[p], hi, lo, t == 0, o3); b3 += L;
            double t0 = now(); if (lowpair_decode(D3[p], hi, o3, L, t == 0, dl) != L || memcmp(dl, lo, n)) { fprintf(stderr, "v3 mismatch\n"); return 2; } t3 += now() - t0;
            b3r += lowpair_encode(E3r[p], hi, lo, t % N == 0, o3);
            t0 = now(); L = lowpair4_encode(E4[p], hi, lo, t % N == 0, o4); te4 += now() - t0; b4 += L; for (size_t i = 0; i < L; i++) hsh = (hsh ^ o4[i]) * 1099511628211ull;
            lowpair4_stats st; lowpair4_last(E4[p], &st); tabs += st.table != 0; kers += st.kernels; tb += st.table_bytes_est;
            memset(dl, 0xEE, n);
            t0 = now(); const size_t L2 = lowpair4_decode(D4[p], hi, o4, L, t % N == 0, dl); t4 += now() - t0;
            if (L2 != L || memcmp(dl, lo, n)) { size_t i = 0; while (i < n && dl[i] == lo[i]) i++; fprintf(stderr, "v4 mismatch frame %d plane %d L %zu L2 %zu first diff %zu (y %zu x %zu) mode %d\n", t, p, L, L2, i, i / W, i % W, o4[0]); return 3; }
        }
    }
    const double tot = (double)n * 3 * NFR;
    printf("{\"clip\":\"%s\",\"frames\":%d,\"restart\":%d,\"p5c_bits\":%.4f,\"p5c_restart_bits\":%.4f,\"p5d_bits\":%.4f,\"vs_p5c\":%.4f,\"vs_p5c_restart\":%.4f,\"p5c_dec_ns\":%.2f,\"p5d_dec_ns\":%.2f,\"p5d_enc_ns\":%.2f,\"tables\":%d,\"table_bits\":%.5f,\"kernel_planes\":%d,\"hash\":\"%016llx\"}\n",
           argv[4], NFR, N, 8.0 * b3 / tot, 8.0 * b3r / tot, 8.0 * b4 / tot, (double)b4 / b3 - 1, (double)b4 / b3r - 1, 1e9 * t3 / tot, 1e9 * t4 / tot, 1e9 * te4 / tot, tabs, 8.0 * tb / tot, kers, (unsigned long long)hsh);
    return 0;
}
