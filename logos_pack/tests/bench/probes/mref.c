/* multi-reference potential: for each changed 16x16 tile of frame t (not identical to the co-located tile of t-1),
 * is there an exact integer-offset match within +-R in t-1? if not, in t-2..t-K? (exhaustive, early reject)
 * usage: mref file.rgb W H frames R K [frame step] */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
static int W, H;
static uint64_t thash(const uint8_t *a) { uint64_t h = 1469598103934665603ull; for (int y = 0; y < 16; y++) for (int i = 0; i < 48; i++) h = (h ^ a[(size_t)y * W * 3 + i]) * 1099511628211ull; return h | 1; }
static uint64_t *HT; static size_t HM;
static int hfind(uint64_t h) { size_t i = h & HM; while (HT[i]) { if (HT[i] == h) return 1; i = (i + 1) & HM; } return 0; }
static void hadd(uint64_t h) { size_t i = h & HM; while (HT[i]) { if (HT[i] == h) return; i = (i + 1) & HM; } HT[i] = h; }
static int tile_eq(const uint8_t *a, const uint8_t *b) {
    for (int y = 0; y < 16; y++) if (memcmp(a + (size_t)y * W * 3, b + (size_t)y * W * 3, 48)) return 0;
    return 1;
}
int main(int argc, char **argv) {
    W = atoi(argv[2]); H = atoi(argv[3]); int n = atoi(argv[4]), R = atoi(argv[5]), K = atoi(argv[6]), st = argc > 7 ? atoi(argv[7]) : 1;
    size_t fb = (size_t)W * H * 3; uint8_t *f = malloc(fb * n); FILE *fp = fopen(argv[1], "rb"); n = (int)fread(f, fb, n, fp); fclose(fp);
    long ch = 0, e1 = 0, eK[16] = {0}, none = 0, e1zero = 0, inh = 0;
    HM = (1u << 24) - 1; HT = calloc(HM + 1, 8); int ins = 0;
    for (int t = K; t < n; t += st) {
        for (; ins < t; ins++) for (int ty = 0; ty + 16 <= H; ty += 16) for (int tx = 0; tx + 16 <= W; tx += 16) hadd(thash(f + fb * ins + ((size_t)ty * W + tx) * 3));
        const uint8_t *cur = f + fb * t;
        for (int ty = 0; ty + 16 <= H; ty += 16) for (int tx = 0; tx + 16 <= W; tx += 16) {
            const uint8_t *c = cur + ((size_t)ty * W + tx) * 3;
            if (tile_eq(c, f + fb * (t - 1) + ((size_t)ty * W + tx) * 3)) continue;
            ch++;
            int found = 0;
            for (int k = 1; k <= K && !found; k++) {
                const uint8_t *r = f + fb * (t - k);
                for (int dy = -R; dy <= R && !found; dy++) for (int dx = -R; dx <= R; dx++) {
                    int x = tx + dx, y = ty + dy; if (x < 0 || y < 0 || x + 16 > W || y + 16 > H) continue;
                    const uint8_t *q = r + ((size_t)y * W + x) * 3;
                    if (q[0] != c[0] || q[1] != c[1] || q[2] != c[2]) continue;
                    if (tile_eq(c, q)) { found = k; break; }
                }
            }
            if (found == 1) e1++; else if (hfind(thash(c))) inh++; else if (found) eK[found]++; else none++;
        }
    }
    long older = 0; for (int k = 2; k <= K; k++) older += eK[k];
    printf("%s R=%d K=%d: changed %ld | exact in t-1 %.1f%% | in tile store (grid tile of any past frame) %.1f%% | NEW: only in t-2..t-%d off-grid %.1f%% (", argv[1], R, K, ch, 100.0 * e1 / ch, 100.0 * inh / ch, K, 100.0 * older / ch);
    for (int k = 2; k <= K; k++) printf("%st-%d %.1f%%", k > 2 ? ", " : "", k, 100.0 * eK[k] / ch);
    printf(") | no exact match %.1f%%\n", 100.0 * none / ch);
    (void)e1zero; return 0;
}
