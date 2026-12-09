/* sub-pel potential on real content: per changed 16x16 tile of frame t, residual cost of
 *   (a) best integer vector within +-R of 0 and of the frame's dominant vector, (b) best half-pel / (c) quarter-pel vector
 *   around it (bilinear, rounded: what an exact integer decoder filter would do), (d) MED intra.
 * cost proxy = sum over values of log2(1 + 2|r|) bits (tracks the codec's bit-length coding). The tile pays min over
 * the modes; reports total proxy bits for {intra, +integer MC, +half-pel, +quarter-pel}.
 * usage: subpel file.rgb W H frames R step */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
static int W, H; static float LG[512];
static float cost_res(const uint8_t *c, const int *p) { float s = 0; for (int i = 0; i < 768; i++) s += LG[abs((int)c[i] - p[i])]; return s; }
static void get_tile(const uint8_t *f, int x, int y, uint8_t *o) { for (int r = 0; r < 16; r++) memcpy(o + r * 48, f + ((size_t)(y + r) * W + x) * 3, 48); }
/* prediction at (x + fx/4, y + fy/4), fx, fy in 0..3, bilinear with rounding */
static void pred(const uint8_t *f, int x, int y, int fx, int fy, int *p) {
    for (int r = 0; r < 16; r++) for (int i = 0; i < 48; i++) {
        const int cx = i / 3, ch = i % 3;
        const uint8_t *a = f + ((size_t)(y + r) * W + x + cx) * 3 + ch;
        const int A = a[0], B = a[3], C = a[(size_t)W * 3], D = a[(size_t)W * 3 + 3];
        p[r * 48 + i] = ((4 - fx) * (4 - fy) * A + fx * (4 - fy) * B + (4 - fx) * fy * C + fx * fy * D + 8) >> 4;
    }
}
int main(int argc, char **argv) {
    W = atoi(argv[2]); H = atoi(argv[3]); int n = atoi(argv[4]), R = atoi(argv[5]), st = atoi(argv[6]);
    for (int i = 0; i < 512; i++) LG[i] = log2f(1 + 2 * i);
    size_t fb = (size_t)W * H * 3; uint8_t *f = malloc(fb * n); FILE *fp = fopen(argv[1], "rb"); n = (int)fread(f, fb, n, fp); fclose(fp);
    double ci = 0, cm = 0, ch_ = 0, cq = 0; long nt = 0; int dvx = 0, dvy = 0;
    uint8_t c[768]; int p[768];
    for (int t = 1; t < n; t += st) {
        const uint8_t *cur = f + fb * t, *ref = f + fb * (t - 1);
        int hist[64][64]; memset(hist, 0, sizeof hist);
        for (int ty = 16; ty + 32 <= H; ty += 16) for (int tx = 16; tx + 32 <= W; tx += 16) {
            get_tile(cur, tx, ty, c);
            { uint8_t r0[768]; get_tile(ref, tx, ty, r0); if (!memcmp(c, r0, 768)) continue; }
            nt++;
            /* intra MED */
            float cmed = 0;
            for (int r = 0; r < 16; r++) for (int i = 0; i < 48; i++) {
                const uint8_t *q = cur + ((size_t)(ty + r) * W + tx) * 3 + i;
                int a = q[-3], b = q[-(long)W * 3], cc = q[-(long)W * 3 - 3], mx = a > b ? a : b, mn = a < b ? a : b;
                int pr = cc >= mx ? mn : cc <= mn ? mx : a + b - cc; cmed += LG[abs((int)*q - pr)];
            }
            float best = 1e30f; int bx = 0, by = 0;
            for (int pass = 0; pass < 2; pass++) {
                const int ox = pass ? dvx : 0, oy = pass ? dvy : 0;
                if (pass && !ox && !oy) break;
                for (int dy = oy - R; dy <= oy + R; dy++) for (int dx = ox - R; dx <= ox + R; dx++) {
                    const int x = tx + dx, y = ty + dy; if (x < 0 || y < 0 || x + 17 > W || y + 17 > H) continue;
                    pred(ref, x, y, 0, 0, p); float s = cost_res(c, p); if (s < best) { best = s; bx = dx; by = dy; }
                }
            }
            if (bx - dvx + 32 >= 0 && bx - dvx + 32 < 64 && by + 32 >= 0 && by + 32 < 64) hist[by + 32][bx + 32]++;
            float bh = best, bq = best;
            for (int fy = -3; fy <= 3; fy++) for (int fx = -3; fx <= 3; fx++) {
                if (!fx && !fy) continue;
                int X = tx + bx, Y = ty + by, qx = fx, qy = fy;
                if (qx < 0) { X--; qx += 4; } if (qy < 0) { Y--; qy += 4; }
                if (X < 0 || Y < 0 || X + 17 > W || Y + 17 > H) continue;
                pred(ref, X, Y, qx, qy, p); float s = cost_res(c, p);
                if ((fx % 2 == 0) && (fy % 2 == 0) && s < bh) bh = s;
                if (s < bq) bq = s;
            }
            ci += cmed; cm += fminf(cmed, best); ch_ += fminf(cmed, bh); cq += fminf(cmed, bq);
        }
        int m = -1; for (int y = 0; y < 64; y++) for (int x = 0; x < 64; x++) if (m < 0 || hist[y][x] > hist[m / 64][m % 64]) m = y * 64 + x;
        dvy = m / 64 - 32; dvx = m % 64 - 32 + dvx; /* dominant integer vector of this frame -> search centre next frame */
    }
    printf("%-10s tiles %6ld | proxy bits: intra %.3g | +integer MC %.3g (%.1f%%) | +half-pel %.3g (%+.2f%% vs integer) | +quarter-pel %.3g (%+.2f%%)\n",
           strrchr(argv[1], '/') + 1, nt, ci, cm, 100 * (cm / ci - 1), ch_, 100 * (ch_ / cm - 1), cq, 100 * (cq / cm - 1));
    return 0;
}
