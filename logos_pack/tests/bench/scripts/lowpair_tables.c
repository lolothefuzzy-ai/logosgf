/* Build: gcc -O2 -std=c11 -I logos_pack/src -I logos_pack/include lowpair_tables.c -lm. Usage: lowpair_tables y4m FRAMES RESTART(0 = none) name [TABLE_PERIOD] */
/* Spec §76 probe: compact coding of static low-pair tables (P5d). Per plane and chunk, the decoder needs one resolved
   table per fine context (2048 = 64 activity bins x previous pair x relative state). Bits per pair = data + tables + copy
   flags, against the adaptive coder as built (real lowpair_encode, same restart pattern).
   S0  raw: every context with samples gets its own 12-bit table if it holds >= 64 samples, else its coarse table;
       1 bit per context + 36 bits per sent table (the earlier upper bound).
   S1  per fine context the encoder picks (enumeration, smallest data + table bits): unused (no samples), coarse fallback,
       or its own table at precision 2^b, b = 3..12, sent raw (3b bits). Coarse tables (256) choose b the same way.
       Coarse sets rebuilt from the contexts that fall back, 3 rounds. Mode symbols cost their two-pass entropy +
       0.5 log2(2048) per used mode value (KT-style table cost).
   S2  S1 with each sent table coded as differences from a prior at the same precision (fine: its coarse table; coarse:
       its relative-state table, 8 x 36 bits), Elias-gamma of the zigzag difference, 3 values per table.
   S3  S2 where a fine context may instead use the previous chunk's table (same plane) as prior, or reuse it as is
       (mode "same as before", 0 table bits). Chunks after the first only.
   Chunking: one chunk (scene) with the previous pair kept, or chunks of N frames with a low-pair restart at each start.
   Usage: tabcode y4m FRAMES N(0 = one chunk) name */
#include "lowpair.c"
#include <stdio.h>
#include <math.h>
#define MAXF 16
typedef struct { uint32_t f[NF][4]; uint32_t fl[3][2]; } cnt;
static void collect(lowpair *s, const uint8_t *hi, const uint8_t *lo, int key, cnt *C) {
    memset(C, 0, sizeof *C); activity(s, hi); const int flags = eligible(s, hi, key); const uint32_t w = s->w, h = s->h, tw = s->tw;
    if (flags) for (uint32_t ty = 0; ty < s->th; ty++) for (uint32_t tx = 0; tx < tw; tx++) { uint8_t *f = &s->tf[ty * tw + tx]; if (!*f) continue;
        const int b = tile_lo_same(s, lo, tx, ty); C->fl[tx ? s->tf[ty * tw + tx - 1] : 0][b]++; *f = (uint8_t)(1 + b); }
    const int usep = !key && s->has_prev;
    for (uint32_t y = 0; y < h; y++) { const size_t o = (size_t)y * w; const uint8_t *hr = hi + o, *hu = y ? hr - w : NULL, *pl = usep ? s->prev_lo + o : NULL;
        const uint8_t *lr = lo + o, *lu = y ? lr - w : NULL; const uint8_t *tk = s->tk + (size_t)(y / TS) * tw, *tf = s->tf + (size_t)(y / TS) * tw;
        for (uint32_t x = 0; x < w; x++) { if (flags && tf[x / TS] == 2) continue;
            int p; if (!y) p = x ? (hr[x - 1] << 2 | lr[x - 1]) : 0; else if (!x) p = hu[0] << 2 | lu[0]; else p = med(hr[x - 1] << 2 | lr[x - 1], hu[x] << 2 | lu[x], hu[x - 1] << 2 | lu[x - 1]);
            int r = p - (hr[x] << 2) + 2; r = r < 0 ? 0 : r > 7 ? 7 : r; C->f[(tk[x / TS] * 4 + (pl ? pl[x] : 0)) * 8 + r][lr[x]]++; } }
    remember(s, hi, lo);
}
static int coarse_of(int i) { return ((i / 32 >> 3) * 4 + ((i / 8) & 3)) * 8 + (i & 7); }
static void quant(const double *c, int b, int *q) {   /* precision 2^b, every symbol >= 1, sum exactly 2^b */
    const int T = 1 << b; double n = c[0] + c[1] + c[2] + c[3]; int sum = 0, mx = 0;
    for (int s = 0; s < 4; s++) { q[s] = n > 0 ? (int)floor(c[s] * T / n + .5) : T / 4; if (q[s] < 1) q[s] = 1; sum += q[s]; if (q[s] > q[mx]) mx = s; }
    q[mx] += T - sum;
    if (q[mx] < 1) { for (int s = 0; s < 4; s++) q[s] = T / 4; }
}
static double dbits(const double *c, const int *q, int b) { double t = 0; for (int s = 0; s < 4; s++) if (c[s] > 0) t += c[s] * (b - log2((double)q[s])); return t; }
static double DH[4096], EGSUM; static int REC;
static void rec(int d) { if (!REC) return; const unsigned z = d >= 0 ? 2u * (unsigned)d : 2u * (unsigned)(-d) - 1; DH[z < 4095 ? z : 4095]++; }
static double eg(int d) { const unsigned z = d >= 0 ? 2u * (unsigned)d : 2u * (unsigned)(-d) - 1; return 2 * floor(log2(z + 1.0)) + 1; }
static double dcost(const int *q, const int *pr, int b) { double t = 0; for (int s = 0; s < 3; s++) t += eg(q[s] - pr[s]); (void)b; return t; }
static void dcommit(const int *q, const int *pr) { for (int s = 0; s < 3; s++) { rec(q[s] - pr[s]); EGSUM += eg(q[s] - pr[s]); } }
static void rescale(const int *q12, int b, int *o) { double c[4]; for (int s = 0; s < 4; s++) c[s] = q12[s]; quant(c, b, o); }
static double ent(const double *h, int k) { double n = 0, t = 0; int used = 0; for (int i = 0; i < k; i++) n += h[i]; for (int i = 0; i < k; i++) if (h[i] > 0) { t += h[i] * -log2(h[i] / n); used++; } return t + 0.5 * used * log2(2048.0) + 4 * k; }
/* resolved 12-bit tables of the previous chunk, per plane, for S3 */
static int PREV[3][NF][4]; static int HASPREV[3];
/* one plane, one chunk: returns bits for scheme S (0..3); C = summed counts; also writes the resolved 12-bit tables to res */
static double plane_chunk(const cnt *C, int S, int plane, int res[NF][4]) {
    memset(DH, 0, sizeof DH); EGSUM = 0; REC = 1;
    static double fc[NF][4], cc[NC][4]; double bits = 0; static int fmode[NF], fq[NF][4], fb[NF], cq[NC][4], cb[NC];
    for (int i = 0; i < NF; i++) for (int s = 0; s < 4; s++) fc[i][s] = C->f[i][s];
    /* flags: two-pass, KT-smoothed */
    for (int c = 0; c < 3; c++) { const double a = C->fl[c][0] + .5, b = C->fl[c][1] + .5; bits += C->fl[c][0] * -log2(a / (a + b)) + C->fl[c][1] * -log2(b / (a + b)); }
    if (S == 0) {   /* raw upper bound */
        memset(cc, 0, sizeof cc); int used = 0;
        for (int i = 0; i < NF; i++) { double n = fc[i][0] + fc[i][1] + fc[i][2] + fc[i][3]; if (n > 0 && n < 64) for (int s = 0; s < 4; s++) cc[coarse_of(i)][s] += fc[i][s]; }
        for (int c = 0; c < NC; c++) { if (cc[c][0] + cc[c][1] + cc[c][2] + cc[c][3] > 0) { quant(cc[c], 12, cq[c]); used++; } }
        for (int i = 0; i < NF; i++) { double n = fc[i][0] + fc[i][1] + fc[i][2] + fc[i][3]; if (n == 0) { for (int s = 0; s < 4; s++) res[i][s] = 1024; continue; }
            if (n >= 64) { quant(fc[i], 12, fq[i]); bits += dbits(fc[i], fq[i], 12); used++; memcpy(res[i], fq[i], sizeof fq[i]); }
            else { bits += dbits(fc[i], cq[coarse_of(i)], 12); memcpy(res[i], cq[coarse_of(i)], sizeof fq[i]); } }
        return bits + NF + NC + 36.0 * used;
    }
    /* relative-state prior for coarse tables: 8 tables, 12-bit, raw */
    double rr[8][4] = {{0}}; int rq[8][4];
    for (int i = 0; i < NF; i++) for (int s = 0; s < 4; s++) rr[i & 7][s] += fc[i][s];
    for (int r = 0; r < 8; r++) quant(rr[r], 12, rq[r]); bits += 8 * 36;
    for (int i = 0; i < NF; i++) { double n = fc[i][0] + fc[i][1] + fc[i][2] + fc[i][3]; fmode[i] = n == 0 ? 0 : n < 64 ? 1 : 2; }
    double cbits = 0, fbits = 0, mh[16];
    for (int round = 0; round < 3; round++) {
        /* coarse tables from the falling-back fine contexts */
        memset(cc, 0, sizeof cc); for (int i = 0; i < NF; i++) if (fmode[i] == 1) for (int s = 0; s < 4; s++) cc[coarse_of(i)][s] += fc[i][s];
        cbits = 0;
        for (int c = 0; c < NC; c++) { const double n = cc[c][0] + cc[c][1] + cc[c][2] + cc[c][3]; if (n == 0) { cb[c] = 0; continue; }
            double best = 1e300, btab = 0; int bb = 12, q[4];
            for (int b = 3; b <= 12; b++) { quant(cc[c], b, q); int pr[4]; rescale(rq[c & 7], b, pr); const double tb = (S == 1 ? 3.0 * b : dcost(q, pr, b)) + 4, t = dbits(cc[c], q, b) + tb;
                if (t < best) { best = t; bb = b; btab = tb; } }
            cb[c] = bb; quant(cc[c], bb, cq[c]); cbits += btab; if (round == 2 && S >= 2) { int pr[4]; rescale(rq[c & 7], bb, pr); dcommit(cq[c], pr); } }   /* table bits only: the samples' data bits are counted per fine context */
        /* fine choices */
        fbits = 0; memset(mh, 0, sizeof mh);
        for (int i = 0; i < NF; i++) { double n = fc[i][0] + fc[i][1] + fc[i][2] + fc[i][3]; if (n == 0) { fmode[i] = 0; mh[0]++; continue; }
            const int c = coarse_of(i); double best; int bm = 1, bb = 0; static int bpr[13][4];
            best = cb[c] ? dbits(fc[i], cq[c], cb[c]) : 1e300;   /* coarse fallback (if its coarse table exists) */
            int q[4];
            if (S >= 3 && HASPREV[plane]) { const double t = dbits(fc[i], PREV[plane][i], 12); if (t < best) { best = t; bm = 3; } }   /* reuse previous chunk's table */
            for (int b = 3; b <= 12; b++) { quant(fc[i], b, q); double tb;
                if (S == 1) tb = 3.0 * b;
                else { int pr[4]; if (cb[c]) { double cd[4]; for (int s = 0; s < 4; s++) cd[s] = cq[c][s]; quant(cd, b, pr); } else rescale(rq[i & 7], b, pr); tb = dcost(q, pr, b);
                    if (S >= 3 && HASPREV[plane]) { int pp[4]; rescale(PREV[plane][i], b, pp); const double t2 = dcost(q, pp, b); if (t2 < tb) { tb = t2; memcpy(pr, pp, sizeof pp); } tb += 1; }
                    if (b == 3 || 1) memcpy(bpr[b], pr, sizeof pr); }
                const double t = dbits(fc[i], q, b) + tb; if (t < best) { best = t; bm = 2; bb = b; } }
            if (round == 2 && S >= 2 && bm == 2) { quant(fc[i], bb, q); dcommit(q, bpr[bb]); }
            fmode[i] = bm; fb[i] = bb; fbits += best; mh[bm == 2 ? 3 + bb : bm]++;
            if (bm == 2) quant(fc[i], bb, fq[i]);
        }
        if (round == 2) break;
    }
    /* contexts that picked coarse but whose coarse table was empty cannot happen: a fallback context feeds its coarse set */
    bits += cbits + fbits + ent(mh, 16);
    if (S == 4) { double n = 0, e = 0; int used = 0; for (int z = 0; z < 4096; z++) n += DH[z]; for (int z = 0; z < 4096; z++) if (DH[z] > 0) { e += DH[z] * -log2(DH[z] / n); used++; }
        bits += e + 0.5 * used * log2(n + 2) - EGSUM; }   /* adaptive coder: no histogram sent; KT learning cost */
    for (int i = 0; i < NF; i++) { int q12[4]; if (fmode[i] == 2) { double cd[4]; for (int s = 0; s < 4; s++) cd[s] = fq[i][s]; quant(cd, 12, q12); }
        else if (fmode[i] == 1 && cb[coarse_of(i)]) { double cd[4]; for (int s = 0; s < 4; s++) cd[s] = cq[coarse_of(i)][s]; quant(cd, 12, q12); }
        else if (fmode[i] == 3) memcpy(q12, PREV[plane][i], sizeof q12); else if (HASPREV[plane]) memcpy(q12, PREV[plane][i], sizeof q12); else { for (int s = 0; s < 4; s++) q12[s] = 1024; }
        memcpy(res[i], q12, sizeof q12); }
    return bits;
}
static void add(cnt *a, const cnt *b) { for (int i = 0; i < NF; i++) for (int s = 0; s < 4; s++) a->f[i][s] += b->f[i][s]; for (int c = 0; c < 3; c++) for (int s = 0; s < 2; s++) a->fl[c][s] += b->fl[c][s]; }
static double ideal(const cnt *C) { double t = 0; for (int i = 0; i < NF; i++) { double n = 0; for (int s = 0; s < 4; s++) n += C->f[i][s]; for (int s = 0; s < 4; s++) if (C->f[i][s]) t += C->f[i][s] * -log2(C->f[i][s] / n); }
    for (int c = 0; c < 3; c++) { double n = C->fl[c][0] + C->fl[c][1]; for (int s = 0; s < 2; s++) if (C->fl[c][s]) t += C->fl[c][s] * -log2(C->fl[c][s] / n); } return t; }
int main(int argc, char **argv) {
    FILE *f = fopen(argv[1], "rb"); char line[512]; if (!fgets(line, sizeof line, f)) return 1;
    int W = 0, H = 0; for (char *p = line; *p; p++) { if (p[0] == ' ' && p[1] == 'W') W = atoi(p + 2); if (p[0] == ' ' && p[1] == 'H') H = atoi(p + 2); }
    const int NFR = atoi(argv[2]), N = atoi(argv[3]) ? atoi(argv[3]) : 1000, TP = argc > 5 ? atoi(argv[5]) : N;   /* TP: table period (frames per table) */ const size_t n = (size_t)W * H; uint16_t *b = malloc(n * 6);
    uint8_t *hi[MAXF][3], *lo[MAXF][3];
    for (int t = 0; t < NFR; t++) { if (!fgets(line, sizeof line, f) || fread(b, 2, n * 3, f) != n * 3) return 1;
        for (int p = 0; p < 3; p++) { hi[t][p] = malloc(n); lo[t][p] = malloc(n); for (size_t i = 0; i < n; i++) { hi[t][p][i] = (uint8_t)(b[p * n + i] >> 2); lo[t][p][i] = b[p * n + i] & 3; } } }
    const double tot = (double)n * 3 * NFR;
    /* adaptive as built, same restart pattern */
    size_t ab = 0; { uint8_t *out = malloc(lowpair_cap(W, H)); for (int p = 0; p < 3; p++) { lowpair *L = lowpair_create(W, H); for (int t = 0; t < NFR; t++) ab += lowpair_encode(L, hi[t][p], lo[t][p], t % N == 0, out); lowpair_destroy(L); } free(out); }
    cnt *C = malloc(sizeof(cnt) * MAXF * 3), acc; static int res[NF][4];
    for (int p = 0; p < 3; p++) { lowpair *L = lowpair_create(W, H); for (int t = 0; t < NFR; t++) collect(L, hi[t][p], lo[t][p], t % N == 0, &C[t * 3 + p]); lowpair_destroy(L); }
    double bs[5] = {0}, bid = 0;
    for (int S = 0; S < 5; S++) { memset(HASPREV, 0, sizeof HASPREV);
        for (int p = 0; p < 3; p++) for (int t0 = 0; t0 < NFR; ) { int t1 = t0 + TP < NFR ? t0 + TP : NFR; if ((t1 - 1) / N != t0 / N) t1 = (t0 / N + 1) * N;   /* a table never spans a restart */
            memset(&acc, 0, sizeof acc); for (int t = t0; t < t1; t++) add(&acc, &C[t * 3 + p]);
            if (S == 0) bid += ideal(&acc);
            if (t0 % N == 0) HASPREV[p] = 0;   /* restart: no previous table */
            bs[S] += plane_chunk(&acc, S, p, res); memcpy(PREV[p], res, sizeof res); HASPREV[p] = 1; t0 = t1; } }
    printf("{\"clip\":\"%s\",\"frames\":%d,\"table_period\":%d,\"chunk\":%d,\"adaptive\":%.4f,\"ideal_no_table\":%.4f,\"S0_raw\":%.4f,\"S1_mdl\":%.4f,\"S2_diff\":%.4f,\"S3_prev\":%.4f,\"S4_entropy\":%.4f}\n",
           argv[4], NFR, TP > 100 ? 0 : TP, N > 100 ? 0 : N, 8.0 * ab / tot, bid / tot, bs[0] / tot, bs[1] / tot, bs[2] / tot, bs[3] / tot, bs[4] / tot);
    return 0;
}
