/* Spec §75 probe: flashable low-pair kernels. Per block (B x B, all 3 planes, frames 0..N-1), is the whole low pair
   given by a prediction computable in parallel (no per-sample decode)? Z: all 0; R: lo == hi >> 6 (8-bit source scaled
   by bit replication); T: lo == previous frame's lo (frames >= 1); any: Z or R or T. Fractions of samples covered.
   Usage: kern FILE.y4m FRAMES */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
int main(int argc, char **argv) {
    FILE *f = fopen(argv[1], "rb"); char line[512]; if (!fgets(line, sizeof line, f)) return 1;
    int W = 0, H = 0; for (char *p = line; *p; p++) { if (p[0] == ' ' && p[1] == 'W') W = atoi(p + 2); if (p[0] == ' ' && p[1] == 'H') H = atoi(p + 2); }
    const int NFR = atoi(argv[2]); const size_t n = (size_t)W * H; uint16_t *b = malloc(n * 6), *pb = malloc(n * 6);
    const int BS[3] = {4, 8, 16}; double cov[3][4] = {{0}}, tot[3] = {0}, tott[3] = {0}; double sz = 0, sr = 0, st = 0, ns = 0, nst = 0;
    for (int t = 0; t < NFR; t++) {
        if (!fgets(line, sizeof line, f) || fread(b, 2, n * 3, f) != n * 3) { fprintf(stderr, "short\n"); return 1; }
        for (size_t i = 0; i < n * 3; i++) { const int lo = b[i] & 3, hi = b[i] >> 2; sz += lo == 0; sr += lo == (hi >> 6); ns++; if (t) { st += lo == (pb[i] & 3); nst++; } }
        for (int bi = 0; bi < 3; bi++) { const int B = BS[bi];
            for (int p = 0; p < 3; p++) for (int by = 0; by + B <= H; by += B) for (int bx = 0; bx + B <= W; bx += B) {
                int z = 1, r = 1, tt = t > 0;
                for (int y = by; y < by + B; y++) for (int x = bx; x < bx + B; x++) { const size_t i = (size_t)p * n + (size_t)y * W + x; const int lo = b[i] & 3;
                    z &= lo == 0; r &= lo == ((b[i] >> 2) >> 6); if (t) tt &= lo == (pb[i] & 3); }
                const double s = (double)B * B; tot[bi] += s; if (t) tott[bi] += s;
                cov[bi][0] += z * s; cov[bi][1] += r * s; cov[bi][2] += tt * s; cov[bi][3] += (z | r | tt) * s; } }
        memcpy(pb, b, n * 6);
    }
    printf("{\"clip\":\"%s\",\"W\":%d,\"H\":%d,\"frames\":%d,\"sample_zero\":%.4f,\"sample_rep\":%.4f,\"sample_prev\":%.4f", argv[3], W, H, NFR, sz / ns, sr / ns, nst ? st / nst : 0);
    for (int bi = 0; bi < 3; bi++) printf(",\"B%d\":{\"zero\":%.4f,\"rep\":%.4f,\"prev\":%.4f,\"any\":%.4f}", BS[bi], cov[bi][0] / tot[bi], cov[bi][1] / tot[bi], tott[bi] ? cov[bi][2] / tott[bi] : 0, cov[bi][3] / tot[bi]);
    printf("}\n"); return 0;
}
