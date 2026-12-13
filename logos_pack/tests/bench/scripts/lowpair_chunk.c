/* Spec §74 probe: chunking frames for the low pair.
   A: adaptive coder (real lowpair_encode) with the low pair reset ("low key") every N frames.
   S: static two-pass tables per chunk of N frames (counts of the chunk, 12-bit quantised, table sent: 1 bit per
      context + 36 bits per used context, an upper bound); chunk start keeps the previous pair (Skeep) or is a low key (Skey).
   L: lagged scene tables: frame t uses the counts of the chunk's frames before t (nothing sent); the first frame of a
      chunk uses its own sent table. Fine table used when its count >= 64, else the coarse table built from those samples.
   Usage: chunk W H FRAMES SCENES y4m... (each y4m: W x H 444p10; SCENES frames taken from each file in turn) */
#include "lowpair.c"   /* build with -I logos_pack/src -I logos_pack/include */
#include <stdio.h>
#include <math.h>
#define MAXF 64
typedef struct { uint32_t f[NF][4]; uint32_t fl[3][2]; } cnt;
static void collect(lowpair *s, const uint8_t *hi, const uint8_t *lo, int key, cnt *C) {
    memset(C, 0, sizeof *C);
    activity(s, hi); const int flags = eligible(s, hi, key);
    const uint32_t w = s->w, h = s->h, tw = s->tw;
    if (flags) for (uint32_t ty = 0; ty < s->th; ty++) for (uint32_t tx = 0; tx < tw; tx++) {
        uint8_t *f = &s->tf[ty * tw + tx]; if (!*f) continue;
        const int b = tile_lo_same(s, lo, tx, ty); C->fl[tx ? s->tf[ty * tw + tx - 1] : 0][b]++; *f = (uint8_t)(1 + b); }
    const int usep = !key && s->has_prev;
    for (uint32_t y = 0; y < h; y++) {
        const size_t o = (size_t)y * w; const uint8_t *hr = hi + o, *hu = y ? hr - w : NULL, *pl = usep ? s->prev_lo + o : NULL;
        const uint8_t *lr = lo + o, *lu = y ? lr - w : NULL; const uint8_t *tk = s->tk + (size_t)(y / TS) * tw, *tf = s->tf + (size_t)(y / TS) * tw;
        for (uint32_t x = 0; x < w; x++) {
            if (flags && tf[x / TS] == 2) continue;
            int p; if (!y) p = x ? (hr[x - 1] << 2 | lr[x - 1]) : 0; else if (!x) p = hu[0] << 2 | lu[0];
            else p = med(hr[x - 1] << 2 | lr[x - 1], hu[x] << 2 | lu[x], hu[x - 1] << 2 | lu[x - 1]);
            int r = p - (hr[x] << 2) + 2; r = r < 0 ? 0 : r > 7 ? 7 : r;
            C->f[(tk[x / TS] * 4 + (pl ? pl[x] : 0)) * 8 + r][lr[x]]++;
        }
    }
    remember(s, hi, lo);
}
static void quant(const double *c, double *q) { /* 12-bit frequencies, each >= 1 */
    double n = c[0] + c[1] + c[2] + c[3]; int f[4], sum = 0, mx = 0;
    for (int i = 0; i < 4; i++) { f[i] = n > 0 ? (int)floor(c[i] * 4096.0 / n + 0.5) : 1024; if (f[i] < 1) f[i] = 1; sum += f[i]; if (f[i] > f[mx]) mx = i; }
    f[mx] += 4096 - sum; for (int i = 0; i < 4; i++) q[i] = f[i] / 4096.0;
}
/* cost in bits of coding counts X with tables built from counts T (T == X: two-pass); tab: add table cost */
static double cost(const cnt *X, const cnt *T, int tab) {
    static double cc[NC][4]; memset(cc, 0, sizeof cc); double bits = 0; int used = 0;
    for (int i = 0; i < NF; i++) { uint32_t n = T->f[i][0] + T->f[i][1] + T->f[i][2] + T->f[i][3];
        if (n < 64) { const int k = i / 32, pp = (i / 8) & 3, r = i & 7, c = ((k >> 3) * 4 + pp) * 8 + r; for (int s = 0; s < 4; s++) cc[c][s] += T->f[i][s]; } }
    for (int c = 0; c < NC; c++) if (cc[c][0] + cc[c][1] + cc[c][2] + cc[c][3] > 0) used++;
    for (int i = 0; i < NF; i++) {
        const uint32_t *x = X->f[i]; if (!(x[0] | x[1] | x[2] | x[3])) { if (T->f[i][0] + T->f[i][1] + T->f[i][2] + T->f[i][3] >= 64) used++; continue; }
        uint32_t n = T->f[i][0] + T->f[i][1] + T->f[i][2] + T->f[i][3]; double q[4], t[4];
        if (n >= 64) { for (int s = 0; s < 4; s++) t[s] = T->f[i][s]; used++; }
        else { const int k = i / 32, pp = (i / 8) & 3, r = i & 7, c = ((k >> 3) * 4 + pp) * 8 + r; for (int s = 0; s < 4; s++) t[s] = cc[c][s]; }
        quant(t, q); for (int s = 0; s < 4; s++) bits += x[s] * -log2(q[s]);
    }
    for (int c = 0; c < 3; c++) { const double a = T->fl[c][0] + .5, b = T->fl[c][1] + .5; bits += X->fl[c][0] * -log2(a / (a + b)) + X->fl[c][1] * -log2(b / (a + b)); }
    if (tab) bits += (NF + NC) + 36.0 * used + 3 * 12;
    return bits;
}
static void add(cnt *a, const cnt *b) { for (int i = 0; i < NF; i++) for (int s = 0; s < 4; s++) a->f[i][s] += b->f[i][s]; for (int c = 0; c < 3; c++) for (int s = 0; s < 2; s++) a->fl[c][s] += b->fl[c][s]; }
int main(int argc, char **argv) {
    const int W = atoi(argv[1]), H = atoi(argv[2]), NFR = atoi(argv[3]), SC = atoi(argv[4]); const int nfile = argc - 5;
    const size_t n = (size_t)W * H; uint8_t *hi[MAXF][3], *lo[MAXF][3]; int scene[MAXF]; uint16_t *buf = malloc(n * 6);
    FILE *fs[16]; char line[256];
    for (int i = 0; i < nfile; i++) { fs[i] = fopen(argv[5 + i], "rb"); if (!fgets(line, sizeof line, fs[i])) return 1; }
    for (int t = 0; t < NFR; t++) {
        const int fi = (t / SC) % nfile; scene[t] = t / SC;
        if (!fgets(line, sizeof line, fs[fi]) || fread(buf, 2, n * 3, fs[fi]) != n * 3) { fprintf(stderr, "short read\n"); return 1; }
        for (int p = 0; p < 3; p++) { hi[t][p] = malloc(n); lo[t][p] = malloc(n); for (size_t i = 0; i < n; i++) { const uint16_t v = buf[p * n + i]; hi[t][p][i] = (uint8_t)(v >> 2); lo[t][p][i] = v & 3; } }
    }
    const double tot = (double)n * 3 * NFR; const int Ns[] = {1, 2, 4, 8, 1000}; cnt *C = malloc(sizeof(cnt) * MAXF * 3), acc, acc2;
    printf("{\"frames\":%d,\"scene_len\":%d", NFR, SC);
    /* A: real adaptive coder, low key every N; and at scene cuts only */
    for (int ni = 0; ni <= 5; ni++) { size_t bytes = 0; lowpair *L[3]; uint8_t *out = malloc(lowpair_cap(W, H));
        for (int p = 0; p < 3; p++) L[p] = lowpair_create(W, H);
        for (int t = 0; t < NFR; t++) { const int key = ni < 5 ? t % Ns[ni] == 0 : (t == 0 || scene[t] != scene[t - 1]); for (int p = 0; p < 3; p++) bytes += lowpair_encode(L[p], hi[t][p], lo[t][p], key, out); }
        for (int p = 0; p < 3; p++) lowpair_destroy(L[p]); free(out);
        if (ni < 5) printf(",\"A%d\":%.4f", Ns[ni] > 100 ? 0 : Ns[ni], 8.0 * bytes / tot); else printf(",\"Acut\":%.4f", 8.0 * bytes / tot); }
    /* S and L: counts collected under each key pattern (mode 0: low key only at t = 0; 1: low key at chunk starts; 2: at scene cuts) */
    for (int mode = 0; mode < 3; mode++) for (int ni = 0; ni < 5; ni++) {
        if (mode == 2 && ni) break;
        lowpair *L[3]; for (int p = 0; p < 3; p++) L[p] = lowpair_create(W, H);
        const int N = mode == 2 ? 1000 : Ns[ni];
        for (int t = 0; t < NFR; t++) { const int key = mode == 1 ? t % N == 0 : mode == 2 ? (t == 0 || scene[t] != scene[t - 1]) : t == 0; for (int p = 0; p < 3; p++) collect(L[p], hi[t][p], lo[t][p], key, &C[t * 3 + p]); }
        double bs = 0, bl = 0;
        for (int p = 0; p < 3; p++) {
            int t0 = 0;
            while (t0 < NFR) {
                int t1 = t0 + 1; while (t1 < NFR && (mode == 2 ? scene[t1] == scene[t0] : t1 % N != 0)) t1++;
                memset(&acc, 0, sizeof acc); for (int t = t0; t < t1; t++) add(&acc, &C[t * 3 + p]);
                for (int t = t0; t < t1; t++) bs += cost(&C[t * 3 + p], &acc, t == t0);
                memset(&acc2, 0, sizeof acc2);
                for (int t = t0; t < t1; t++) { if (t == t0) bl += cost(&C[t * 3 + p], &C[t * 3 + p], 1); else bl += cost(&C[t * 3 + p], &acc2, 0); add(&acc2, &C[t * 3 + p]); }
                t0 = t1;
            }
        }
        const char *nm = mode == 0 ? "Skeep" : mode == 1 ? "Skey" : "Scut";
        if (mode == 2) printf(",\"Scut\":%.4f,\"Lcut\":%.4f", bs / tot, bl / tot);
        else printf(",\"%s%d\":%.4f,\"%c%s%d\":%.4f", nm, N > 100 ? 0 : N, bs / tot, 'L', nm + 1, N > 100 ? 0 : N, bl / tot);
        for (int p = 0; p < 3; p++) lowpair_destroy(L[p]);
    }
    printf("}\n"); return 0;
}
