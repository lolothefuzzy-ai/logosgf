#define _CRT_SECURE_NO_WARNINGS
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <time.h>

/* ============================================================================
 * C11 Exact Lossless Probe:
 *   - 3-bit (GF8) & 5-bit (GF32) Bit-Grid Grouping vs 2-bit / 4-bit / R1-BP
 *   - Group Quotient / Orbit Bucketing:
 *       * GF(8)  -> 3-Orbit ({000,111}, {010,101}, {edge}) + Polarity/Dir Fiber
 *       * GF(8)  -> Can4 (w<=1) + 1b Majority
 *       * GF(32) -> Can16 (w<=2, 16 states) + 1b Majority
 *       * GF(32) -> Can10 (D2 = <invert, rev>, 10 orbits) + Fiber
 *       * GF(32) -> CanW3 ({w=0/5, w=1/4, w=2/3} -> 3 Hamming-weight buckets!)
 *   - Exact Bit-Packed Lossless Round-Trip Verification (memcmp == 0) + Speed!
 *   - Tested on BOTH Raw bitplanes, Gray-coded bitplanes, MED residual bitplanes,
 *     and Hybrid LOGOS-style per-tile minimum selection!
 * ============================================================================ */

static uint8_t CAN4_ID[8], CAN4_MAJ[8], CAN4_REP[4];
static uint8_t ORB3_ID[8], ORB3_POL[8], ORB3_DIR[8], ORB3_REC[3][2][2];

static uint8_t CAN16_ID[32], CAN16_MAJ[32], CAN16_REP[16];
static uint8_t CAN10_ID[32], CAN10_MAJ[32], CAN10_REV[32], CAN10_REP[10];
static uint8_t CANW3_ID[32]; /* min(w, 5-w) in {0, 1, 2} */

static uint8_t GF4_M[4][4] = { {0,0,0,0},{0,1,2,3},{0,2,3,1},{0,3,1,2} };
static uint8_t GF4_I[4] = { 0,1,3,2 };
static uint8_t GF16_M[16][16], GF16_I[16];

static uint8_t rev5(uint8_t x) {
    return (uint8_t)(((x & 1u) << 4) | ((x & 2u) << 2) | (x & 4u) | ((x & 8u) >> 2) | ((x & 16u) >> 4));
}

static int popcnt8(uint8_t x) {
    int c = 0; for (int i = 0; i < 8; i++) c += (x >> i) & 1; return c;
}

static void init_tables(void) {
    /* GF(16) */
    for (int a = 0; a < 16; a++) {
        for (int b = 0; b < 16; b++) {
            uint8_t x = (uint8_t)a, y = (uint8_t)b, r = 0;
            for (int i = 0; i < 4; i++) {
                if (y & 1u) r ^= x;
                uint8_t hi = x & 8u;
                x = (uint8_t)((x << 1) & 15u);
                if (hi) x ^= 3u;
                y >>= 1;
            }
            GF16_M[a][b] = r;
            if (r == 1u) GF16_I[a] = (uint8_t)b;
        }
    }

    /* 3-bit Can4 & 3-Orbit */
    uint8_t rep4_map[8]; memset(rep4_map, 255, sizeof(rep4_map));
    int n4 = 0;
    for (int x = 0; x < 8; x++) {
        int w = popcnt8((uint8_t)x);
        uint8_t maj = (w >= 2) ? 1u : 0u;
        uint8_t c = maj ? (uint8_t)(x ^ 7u) : (uint8_t)x;
        if (rep4_map[c] == 255) { rep4_map[c] = (uint8_t)n4; CAN4_REP[n4++] = c; }
        CAN4_ID[x] = rep4_map[c];
        CAN4_MAJ[x] = maj;

        uint8_t t = (uint8_t)((x ^ (x >> 1)) & 3u);
        uint8_t o = (t == 0u) ? 0u : ((t == 3u) ? 1u : 2u);
        uint8_t pol = (uint8_t)((x >> 2) & 1u);
        uint8_t dir = (o == 2u) ? (uint8_t)(((x >> 2) ^ (x >> 1)) & 1u) : 0u;
        ORB3_ID[x] = o;
        ORB3_POL[x] = pol;
        ORB3_DIR[x] = dir;
        ORB3_REC[o][pol][dir] = (uint8_t)x;
    }

    /* 5-bit Can16 (w <= 2) & Can10 (D2 = <invert, rev>) & Weight-3 */
    uint8_t rep16_map[32], rep10_map[32];
    memset(rep16_map, 255, sizeof(rep16_map));
    memset(rep10_map, 255, sizeof(rep10_map));
    int n16 = 0, n10 = 0;
    for (int x = 0; x < 32; x++) {
        int w = popcnt8((uint8_t)x);
        uint8_t maj = (w >= 3) ? 1u : 0u;
        uint8_t c = maj ? (uint8_t)(x ^ 31u) : (uint8_t)x;
        if (rep16_map[c] == 255) { rep16_map[c] = (uint8_t)n16; CAN16_REP[n16++] = c; }
        CAN16_ID[x] = rep16_map[c];
        CAN16_MAJ[x] = maj;
        int mw = popcnt8(c);
        CANW3_ID[x] = (uint8_t)mw; /* 0, 1, or 2 */

        uint8_t rc = rev5(c);
        uint8_t r = (c < rc) ? c : rc;
        if (rep10_map[r] == 255) { rep10_map[r] = (uint8_t)n10; CAN10_REP[n10++] = r; }
        CAN10_ID[x] = rep10_map[r];
        CAN10_MAJ[x] = maj;
        CAN10_REV[x] = (c == r) ? 0u : 1u;
    }

    /* Self-test all table bijections */
    for (int x = 0; x < 8; x++) {
        if ((CAN4_REP[CAN4_ID[x]] ^ (CAN4_MAJ[x] ? 7u : 0u)) != (uint8_t)x) abort();
        if (ORB3_REC[ORB3_ID[x]][ORB3_POL[x]][ORB3_DIR[x]] != (uint8_t)x) abort();
    }
    for (int x = 0; x < 32; x++) {
        if ((CAN16_REP[CAN16_ID[x]] ^ (CAN16_MAJ[x] ? 31u : 0u)) != (uint8_t)x) abort();
        uint8_t base = CAN10_REV[x] ? rev5(CAN10_REP[CAN10_ID[x]]) : CAN10_REP[CAN10_ID[x]];
        if ((base ^ (CAN10_MAJ[x] ? 31u : 0u)) != (uint8_t)x) abort();
    }
}

/* ============================================================================
 * Bit-Exact Helpers: Rank-1 BP, GF4/GF16 Rank-1, and Actual Bitstream Packing
 * ============================================================================ */

static int ceil_log2_u(int k) {
    int b = 0, p = 1;
    while (p < k) { b++; p <<= 1; }
    return b;
}

static size_t bp_rank1_bytes(const uint8_t *bp, int R, int C) {
    int n = R * C;
    bool all0 = true, all1 = true;
    for (int i = 0; i < n; i++) { if (bp[i]) all0 = false; else all1 = false; }
    if (all0 || all1) return 0;

    bool xor_ok = true;
    for (int r = 1; r < R && xor_ok; r++) {
        uint8_t d = (uint8_t)(bp[r * C] ^ bp[0]);
        for (int c = 1; c < C; c++) {
            if ((uint8_t)(bp[r * C + c] ^ bp[c]) != d) { xor_ok = false; break; }
        }
    }
    if (xor_ok) return (size_t)((R + 7) / 8 + (C + 7) / 8);

    int first_nz = -1;
    for (int r = 0; r < R && first_nz < 0; r++)
        for (int c = 0; c < C; c++) if (bp[r * C + c]) { first_nz = r; break; }
    bool and_ok = true;
    for (int r = 0; r < R && and_ok; r++) {
        bool r0 = true;
        for (int c = 0; c < C; c++) if (bp[r * C + c]) { r0 = false; break; }
        if (!r0) {
            for (int c = 0; c < C; c++) {
                if (bp[r * C + c] != bp[first_nz * C + c]) { and_ok = false; break; }
            }
        }
    }
    if (and_ok) return (size_t)((R + 7) / 8 + (C + 7) / 8);

    return (size_t)((n + 7) / 8);
}

/* Exact encode + decode verification of active-subset bucket coder for 2..5 bit alphabets!
 * Modes encoded:
 *   if K == 1: [tag=1B] [sym=1B] -> total 2B (or 1B if folded into parent mode byte; we count 1B+sym? Use exact bytes!)
 *   else: bitmask header (1B if A<=8, 2B if A<=16, 4B if A<=32) OR list header (1B + ceil(K*A_bits/8)),
 *         whichever is smaller! Then n * ceil_log2(K) bits packed LSB-first.
 */
static size_t active_bucket_roundtrip(
    const uint8_t *vals, int n, int alpha_bits, bool verify,
    uint8_t *scratch_buf, uint8_t *dec_out
) {
    uint32_t mask = 0;
    for (int i = 0; i < n; i++) mask |= (1u << vals[i]);
    uint8_t sym[32];
    int K = 0;
    uint8_t inv_lut[32];
    for (int s = 0; s < (1 << alpha_bits); s++) {
        if ((mask >> s) & 1u) {
            inv_lut[s] = (uint8_t)K;
            sym[K++] = (uint8_t)s;
        }
    }
    size_t raw_bytes = (size_t)((n * alpha_bits + 7) / 8);
    if (K == 1) {
        if (verify) {
            for (int i = 0; i < n; i++) dec_out[i] = sym[0];
            if (memcmp(vals, dec_out, (size_t)n) != 0) abort();
        }
        return 1; /* 1 constant symbol fits inside tile's 1B sub-header */
    }
    int mask_bytes = (alpha_bits <= 3) ? 1 : ((alpha_bits <= 4) ? 2 : 4);
    int list_bytes = 1 + (K * alpha_bits + 7) / 8;
    int hdr = (mask_bytes <= list_bytes) ? mask_bytes : list_bytes;
    int ibits = ceil_log2_u(K);
    size_t pay = (size_t)((n * ibits + 7) / 8);
    size_t total = (size_t)hdr + pay;

    if (total >= raw_bytes) {
        if (verify) memcpy(dec_out, vals, (size_t)n);
        return raw_bytes;
    }

    if (verify && scratch_buf && dec_out) {
        /* Pack indices bit-exact into scratch_buf, then unpack via sym[] and memcmp! */
        memset(scratch_buf, 0, pay + 8);
        size_t bitpos = 0;
        for (int i = 0; i < n; i++) {
            uint32_t idx = inv_lut[vals[i]];
            size_t by = bitpos >> 3;
            int sh = (int)(bitpos & 7u);
            scratch_buf[by] |= (uint8_t)((idx << sh) & 0xFFu);
            if (sh + ibits > 8) scratch_buf[by + 1] |= (uint8_t)(idx >> (8 - sh));
            bitpos += (size_t)ibits;
        }
        uint32_t imask = (1u << ibits) - 1u;
        bitpos = 0;
        for (int i = 0; i < n; i++) {
            size_t by = bitpos >> 3;
            int sh = (int)(bitpos & 7u);
            uint32_t idx = ((uint32_t)scratch_buf[by] >> sh);
            if (sh + ibits > 8) idx |= ((uint32_t)scratch_buf[by + 1] << (8 - sh));
            idx &= imask;
            dec_out[i] = sym[idx];
            bitpos += (size_t)ibits;
        }
        if (memcmp(vals, dec_out, (size_t)n) != 0) {
            fprintf(stderr, "BUCKET ROUNDTRIP FAIL alpha=%d K=%d\n", alpha_bits, K);
            abort();
        }
    }
    return total;
}

/* Rank-1 GF(16) check for canonical 16-state 5-bit quotient (e.g. 16x3 or reshaped 8x6 / 8x8)! */
static size_t rank1_gf16_bytes(const uint8_t *mat, int R, int C) {
    int n = R * C;
    bool same = true;
    for (int i = 1; i < n; i++) if (mat[i] != mat[0]) { same = false; break; }
    if (same) return 1;
    bool xor_ok = true;
    for (int r = 1; r < R && xor_ok; r++) {
        uint8_t d = (uint8_t)(mat[r * C] ^ mat[0]);
        for (int c = 1; c < C; c++) {
            if ((uint8_t)(mat[r * C + c] ^ mat[c]) != d) { xor_ok = false; break; }
        }
    }
    if (xor_ok) return (size_t)(1 + ((R + C) * 4 + 7) / 8);

    int piv = -1;
    for (int i = 0; i < n; i++) if (mat[i]) { piv = i; break; }
    if (piv >= 0) {
        int pr = piv / C, pc = piv % C;
        uint8_t inv = GF16_I[mat[piv]];
        uint8_t Rv[32];
        for (int r = 0; r < R; r++) Rv[r] = GF16_M[mat[r * C + pc]][inv];
        bool mul_ok = true;
        for (int r = 0; r < R && mul_ok; r++) {
            for (int c = 0; c < C; c++) {
                if (GF16_M[Rv[r]][mat[pr * C + c]] != mat[r * C + c]) { mul_ok = false; break; }
            }
        }
        if (mul_ok) return (size_t)(1 + ((R + C) * 4 + 7) / 8);
    }
    return (size_t)((n * 4 + 7) / 8);
}

/* Rank-1 GF(4) check on Can4 (from 3-bit GF8) */
static size_t rank1_gf4_bytes(const uint8_t *mat, int R, int C) {
    int n = R * C;
    bool same = true;
    for (int i = 1; i < n; i++) if (mat[i] != mat[0]) { same = false; break; }
    if (same) return 1;
    bool xor_ok = true;
    for (int r = 1; r < R && xor_ok; r++) {
        uint8_t d = (uint8_t)(mat[r * C] ^ mat[0]);
        for (int c = 1; c < C; c++) if ((uint8_t)(mat[r * C + c] ^ mat[c]) != d) { xor_ok = false; break; }
    }
    if (xor_ok) return (size_t)(1 + ((R + C) * 2 + 7) / 8);
    int piv = -1;
    for (int i = 0; i < n; i++) if (mat[i]) { piv = i; break; }
    if (piv >= 0) {
        int pr = piv / C, pc = piv % C;
        uint8_t inv = GF4_I[mat[piv]], Rv[32];
        for (int r = 0; r < R; r++) Rv[r] = GF4_M[mat[r * C + pc]][inv];
        bool ok = true;
        for (int r = 0; r < R && ok; r++)
            for (int c = 0; c < C; c++)
                if (GF4_M[Rv[r]][mat[pr * C + c]] != mat[r * C + c]) { ok = false; break; }
        if (ok) return (size_t)(1 + ((R + C) * 2 + 7) / 8);
    }
    return (size_t)((n * 2 + 7) / 8);
}

/* CLZ Rice + RLE-Rice for N-byte tile (e.g. 240 or 256) */
static size_t rice_tile_bytes(const uint8_t *zz, int n) {
    size_t best = (size_t)n + 1;
    for (int k = 0; k <= 5; k++) {
        size_t bits = 8 + (size_t)(n - 1) * (size_t)k;
        for (int i = 1; i < n; i++) {
            uint8_t q = (uint8_t)(zz[i] >> k);
            bits += (q < 15u) ? (size_t)(q + 1u) : 23u;
        }
        size_t b = 1u + (bits + 7u) / 8u;
        if (b < best) best = b;
    }
    for (int k = 0; k <= 4; k++) {
        size_t bits = 8;
        int i = 1;
        while (i < n) {
            if (zz[i] == 0u) {
                int r = 1;
                while (i + r < n && zz[i + r] == 0u && r < 64) r++;
                bits += 7;
                i += r;
            } else {
                uint8_t z = (uint8_t)(zz[i] - 1u);
                uint8_t q = (uint8_t)(z >> k);
                bits += 1u + ((q < 15u) ? (size_t)(q + 1u + k) : 23u);
                i++;
            }
        }
        size_t b = 1u + (bits + 7u) / 8u;
        if (b < best) best = b;
    }
    return best < (size_t)n ? best : (size_t)n;
}

static uint8_t *load_y4m_first_y(const char *path, int *W_out, int *H_out) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "Cannot open %s\n", path); exit(1); }
    char line[512];
    if (!fgets(line, sizeof(line), f)) exit(1);
    int W = 0, H = 0;
    char *tok = strtok(line, " \t\r\n");
    while (tok) {
        if (tok[0] == 'W') W = atoi(tok + 1);
        else if (tok[0] == 'H') H = atoi(tok + 1);
        tok = strtok(NULL, " \t\r\n");
    }
    if (!fgets(line, sizeof(line), f)) exit(1);
    size_t n = (size_t)W * (size_t)H;
    uint8_t *buf = (uint8_t *)malloc(n);
    if (!buf || fread(buf, 1, n, f) != n) exit(1);
    fclose(f);
    *W_out = W; *H_out = H;
    return buf;
}

static void compute_med(const uint8_t *in, int W, int H, uint8_t *out) {
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            uint8_t v = in[y * W + x], p = 0;
            if (y == 0 && x > 0) p = in[x - 1];
            else if (y > 0 && x == 0) p = in[(y - 1) * W];
            else if (y > 0 && x > 0) {
                uint8_t L = in[y * W + x - 1], T = in[(y - 1) * W + x], TL = in[(y - 1) * W + x - 1];
                uint8_t mx = (L > T) ? L : T, mn = (L < T) ? L : T;
                p = (TL >= mx) ? mn : ((TL <= mn) ? mx : (uint8_t)(L + T - TL));
            }
            int8_t s = (int8_t)(v - p);
            out[y * W + x] = (uint8_t)(((uint8_t)s << 1) ^ (uint8_t)(s >> 7));
        }
    }
}

/* Fair width benchmark on 8x30 = 240 px tiles (30 = 15*2 = 10*3 = 6*5 = 5*6!)
 * AND 12x20 = 240 px tiles (20 = 10*2 = 5*4 = 4*5)
 * Compare 1x2 (GF4), 1x3 (GF8), 1x4 (GF16), 1x5 (GF32), 1x6 (GF64? bucket), 1x5->Can16+Maj, 1x3->Can4+Maj/3Orb,
 * AND Rank-1 BP, on RAW vs GRAY(x^(x>>1)) vs MED residuals!
 */
typedef struct {
    size_t raw;
    size_t r1_bp;
    size_t g2_buck;
    size_t g3_buck;
    size_t g3_can4_maj;
    size_t g3_orb3;
    size_t g4_buck;
    size_t g5_buck;
    size_t g5_can16_maj;
    size_t g5_can16_r1_maj;
    size_t g5_can10_fib;
    size_t hyb_best_no5;   /* R1-BP + g4 + g3 */
    size_t hyb_best_with5; /* R1-BP + g4 + g3 + g5 Can16+Maj */
} bench_tot_t;

static void eval_clip_12x20_and_8x30(const char *name, const uint8_t *plane, int W, int H, int mode_kind) {
    /* mode_kind: 0=Raw, 1=Gray(x^(x>>1)), 2=MED(ZigZag) */
    size_t npix = (size_t)W * (size_t)H;
    uint8_t *proc = (uint8_t *)malloc(npix);
    if (mode_kind == 0) memcpy(proc, plane, npix);
    else if (mode_kind == 1) { for (size_t i = 0; i < npix; i++) proc[i] = (uint8_t)(plane[i] ^ (plane[i] >> 1)); }
    else compute_med(plane, W, H, proc);

    /* Tile size 8 rows x 30 cols = 240 px -> exact multiple of 2, 3, 5, 6 horizontally;
     * And 12 rows x 20 cols = 240 px -> exact multiple of 2, 4, 5 horizontally! */
    const int tw = 30, th = 8; /* 240 px, 30B/plane; test 1x2, 1x3, 1x5 here */
    const int tw4 = 20, th4 = 12; /* 240 px, 30B/plane; test 1x4 vs 1x5 on exact same frame crop */

    bench_tot_t tot = {0};
    size_t g4_on_12x20 = 0, g5_on_12x20 = 0, r1_on_12x20 = 0, g5c_on_12x20 = 0;
    size_t rice_med_240 = 0, rice_plus_g5_240 = 0;

    uint8_t bp[240], gvals[120], subA[120], subB[120], sc[256], dec[256], pbuf[240];
    int nx = W / tw, ny = H / th;
    bool verify_flag = true;

    for (int ty = 0; ty < ny; ty++) {
        int y0 = ty * th;
        for (int tx = 0; tx < nx; tx++) {
            int x0 = tx * tw;
            for (int r = 0; r < th; r++) memcpy(pbuf + r * tw, proc + (y0 + r) * W + x0, (size_t)tw);
            if (mode_kind == 2) {
                size_t rc = rice_tile_bytes(pbuf, 240);
                rice_med_240 += rc;
            }
            size_t tile_bp_with5_sum = 0;
            for (int b = 0; b < 8; b++) {
                for (int i = 0; i < 240; i++) bp[i] = (uint8_t)((pbuf[i] >> b) & 1u);
                tot.raw += 30;
                size_t cr1 = bp_rank1_bytes(bp, th, tw);
                tot.r1_bp += cr1;

                /* 1x2 -> 120 cells of 2b */
                for (int i = 0; i < 120; i++) gvals[i] = (uint8_t)((bp[2*i] << 1) | bp[2*i+1]);
                size_t cg2 = active_bucket_roundtrip(gvals, 120, 2, verify_flag, sc, dec);
                tot.g2_buck += cg2;

                /* 1x3 -> 80 cells of 3b (GF8) */
                for (int i = 0; i < 80; i++) gvals[i] = (uint8_t)((bp[3*i] << 2) | (bp[3*i+1] << 1) | bp[3*i+2]);
                size_t cg3 = active_bucket_roundtrip(gvals, 80, 3, verify_flag, sc, dec);
                tot.g3_buck += cg3;

                /* 1x3 -> Can4 + Maj */
                for (int i = 0; i < 80; i++) { subA[i] = CAN4_ID[gvals[i]]; subB[i] = CAN4_MAJ[gvals[i]]; }
                size_t c_c4 = active_bucket_roundtrip(subA, 80, 2, verify_flag, sc, dec);
                size_t c_c4_r1 = rank1_gf4_bytes(subA, th, tw / 3);
                size_t c_m4 = bp_rank1_bytes(subB, th, tw / 3);
                size_t tot_c4 = 1 + (c_c4 < c_c4_r1 ? c_c4 : c_c4_r1) + c_m4;
                if (tot_c4 > cg3) tot_c4 = cg3;
                tot.g3_can4_maj += tot_c4;

                /* 1x3 -> 3-Orbit */
                int uniq3 = 0, n_orb2 = 0;
                for (int i = 0; i < 80; i++) {
                    subA[i] = ORB3_ID[gvals[i]];
                    uniq3 |= (1 << subA[i]);
                    if (subA[i] == 2) n_orb2++;
                    subB[i] = ORB3_POL[gvals[i]];
                }
                int k3 = popcnt8((uint8_t)uniq3);
                size_t co3 = (k3 == 1) ? 1u : ((k3 == 2) ? 11u : 16u); /* 5 trits/B = 16B for 80 cells! */
                size_t cp3 = bp_rank1_bytes(subB, th, tw / 3);
                size_t cd3 = (size_t)((n_orb2 + 7) / 8);
                size_t tot_o3 = 1 + co3 + cp3 + cd3;
                if (tot_o3 > cg3) tot_o3 = cg3;
                tot.g3_orb3 += tot_o3;

                /* 1x5 -> 48 cells of 5b (GF32) */
                for (int i = 0; i < 48; i++) {
                    int base = 5 * i;
                    gvals[i] = (uint8_t)((bp[base]<<4)|(bp[base+1]<<3)|(bp[base+2]<<2)|(bp[base+3]<<1)|bp[base+4]);
                }
                size_t cg5 = active_bucket_roundtrip(gvals, 48, 5, verify_flag, sc, dec);
                tot.g5_buck += cg5;

                /* 1x5 -> Can16 + Maj (16 states w<=2 + 1b Maj) */
                for (int i = 0; i < 48; i++) { subA[i] = CAN16_ID[gvals[i]]; subB[i] = CAN16_MAJ[gvals[i]]; }
                size_t c_c16 = active_bucket_roundtrip(subA, 48, 4, verify_flag, sc, dec);
                size_t c_c16_r1 = rank1_gf16_bytes(subA, th, tw / 5); /* 8x6 */
                size_t c_m16 = bp_rank1_bytes(subB, th, tw / 5);
                size_t tot_c16_b = 1 + c_c16 + c_m16;
                size_t best_c16_with_r1 = 1 + (c_c16 < c_c16_r1 ? c_c16 : c_c16_r1) + c_m16;
                if (tot_c16_b > cg5) tot_c16_b = cg5;
                if (best_c16_with_r1 > cg5) best_c16_with_r1 = cg5;
                tot.g5_can16_maj += tot_c16_b;
                tot.g5_can16_r1_maj += best_c16_with_r1;

                /* 1x5 -> Can10 (D2 <invert, rev>) + Maj(1b) + Rev(1b, ONLY where non-palindromic!) */
                int n_asym = 0;
                for (int i = 0; i < 48; i++) {
                    subA[i] = CAN10_ID[gvals[i]];
                    uint8_t rep = CAN10_REP[subA[i]];
                    if (rev5(rep) != rep) n_asym++;
                }
                size_t c_c10 = active_bucket_roundtrip(subA, 48, 4, false, NULL, NULL);
                size_t c_rev = (size_t)((n_asym + 7) / 8);
                size_t tot_c10 = 1 + c_c10 + c_m16 + c_rev;
                if (tot_c10 > cg5) tot_c10 = cg5;
                tot.g5_can10_fib += tot_c10;

                size_t b_no5 = cr1;
                if (tot_o3 + 1 < b_no5) b_no5 = tot_o3 + 1;
                size_t b_with5 = b_no5;
                if (best_c16_with_r1 + 1 < b_with5) b_with5 = best_c16_with_r1 + 1;
                tot.hyb_best_no5 += b_no5;
                tot.hyb_best_with5 += b_with5;
                tile_bp_with5_sum += b_with5;
            }
            if (mode_kind == 2) {
                size_t rc = rice_tile_bytes(pbuf, 240);
                rice_plus_g5_240 += (rc < tile_bp_with5_sum + 1 ? rc : tile_bp_with5_sum + 1);
            }
        }
    }

    /* Separate 12x20 grid (same 240px!) for direct 1x4 (GF16) vs 1x5 (GF32) comparison */
    int nx4 = W / tw4, ny4 = H / th4;
    for (int ty = 0; ty < ny4; ty++) {
        int y0 = ty * th4;
        for (int tx = 0; tx < nx4; tx++) {
            int x0 = tx * tw4;
            for (int r = 0; r < th4; r++) memcpy(pbuf + r * tw4, proc + (y0 + r) * W + x0, (size_t)tw4);
            for (int b = 0; b < 8; b++) {
                for (int i = 0; i < 240; i++) bp[i] = (uint8_t)((pbuf[i] >> b) & 1u);
                r1_on_12x20 += bp_rank1_bytes(bp, th4, tw4);
                for (int i = 0; i < 60; i++) {
                    int base = 4 * i;
                    gvals[i] = (uint8_t)((bp[base]<<3)|(bp[base+1]<<2)|(bp[base+2]<<1)|bp[base+3]);
                }
                g4_on_12x20 += active_bucket_roundtrip(gvals, 60, 4, false, NULL, NULL);
                for (int i = 0; i < 48; i++) {
                    int base = 5 * i;
                    gvals[i] = (uint8_t)((bp[base]<<4)|(bp[base+1]<<3)|(bp[base+2]<<2)|(bp[base+3]<<1)|bp[base+4]);
                }
                size_t cg5 = active_bucket_roundtrip(gvals, 48, 5, false, NULL, NULL);
                g5_on_12x20 += cg5;
                for (int i = 0; i < 48; i++) { subA[i] = CAN16_ID[gvals[i]]; subB[i] = CAN16_MAJ[gvals[i]]; }
                size_t c16 = active_bucket_roundtrip(subA, 48, 4, false, NULL, NULL);
                size_t cm = bp_rank1_bytes(subB, th4, tw4 / 5);
                size_t tc = 1 + c16 + cm;
                if (tc > cg5) tc = cg5;
                g5c_on_12x20 += tc;
            }
        }
    }

    const char *mname = (mode_kind == 0) ? "RAW" : ((mode_kind == 1) ? "GRAY(x^(x>>1))" : "MED(ZZ)");
    double raw_f = (double)tot.raw;
    printf("[%s | %s] Raw=%zu\n", name, mname, tot.raw);
    printf("  8x30 (3 vs 5): R1-BP=%5.2f%% (%zu) | 1x2_GF4=%5.2f%% | 1x3_GF8=%5.2f%% | GF8->3Orb=%5.2f%% | GF8->Can4+M=%5.2f%%\n",
           100.0*(1.0-tot.r1_bp/raw_f), tot.r1_bp,
           100.0*(1.0-tot.g2_buck/raw_f),
           100.0*(1.0-tot.g3_buck/raw_f),
           100.0*(1.0-tot.g3_orb3/raw_f),
           100.0*(1.0-tot.g3_can4_maj/raw_f));
    printf("                 1x5_GF32=%5.2f%% (%zu) | Can16+Maj=%5.2f%% (%zu) | Can16+R1+Maj=%5.2f%% (%zu) | Can10+Fib=%5.2f%%\n",
           100.0*(1.0-tot.g5_buck/raw_f), tot.g5_buck,
           100.0*(1.0-tot.g5_can16_maj/raw_f), tot.g5_can16_maj,
           100.0*(1.0-tot.g5_can16_r1_maj/raw_f), tot.g5_can16_r1_maj,
           100.0*(1.0-tot.g5_can10_fib/raw_f));
    printf("                 Hybrid(No5)=%5.2f%% | Hybrid(+GF32_Can16)=%5.2f%% (delta=%+zd B)\n",
           100.0*(1.0-tot.hyb_best_no5/raw_f),
           100.0*(1.0-tot.hyb_best_with5/raw_f),
           (ptrdiff_t)tot.hyb_best_no5 - (ptrdiff_t)tot.hyb_best_with5);
    double r12 = (double)(nx4 * ny4 * 240);
    printf("  12x20 (4 vs 5): R1-BP=%5.2f%% | 1x4_GF16=%5.2f%% | 1x5_GF32=%5.2f%% | GF32_Can16+Maj=%5.2f%%\n",
           100.0*(1.0-r1_on_12x20/r12), 100.0*(1.0-g4_on_12x20/r12),
           100.0*(1.0-g5_on_12x20/r12), 100.0*(1.0-g5c_on_12x20/r12));
    if (mode_kind == 2) {
        printf("  MED Rice_240 = %zu (%5.2f%%) | Rice + Per-Plane GF32_Can16/3Orb = %zu (%5.2f%%, saved %zd B)\n",
               rice_med_240, 100.0*(1.0-rice_med_240/raw_f),
               rice_plus_g5_240, 100.0*(1.0-rice_plus_g5_240/raw_f),
               (ptrdiff_t)rice_med_240 - (ptrdiff_t)rice_plus_g5_240);
    }
    free(proc);
}

/* Also test bit-grid RGB 3-bit GF(8) cross-channel (4:4:4 DucksTakeOff YUV / synthetic RGB)
 * AND subsampled 5-pixel Cross Pentomino vs 1x5 / 5x1 on 15x15 = 225 px tiles! */
static void eval_pentomino_and_crossplane(const char *name, const uint8_t *plane, int W, int H) {
    /* On 15x15 = 225 px = 45 cells of 5 bits (or 75 cells of 3 bits) */
    const int tw = 15, th = 15;
    int nx = W / tw, ny = H / th;
    size_t raw = 0, r1 = 0, h3 = 0, v3 = 0, h5 = 0, v5 = 0, h5c = 0, v5c = 0, min5hv = 0;
    uint8_t bp[225], g[75], sA[75], sB[75];
    for (int ty = 0; ty < ny; ty++) {
        int y0 = ty * th;
        for (int tx = 0; tx < nx; tx++) {
            int x0 = tx * tw;
            for (int b = 0; b < 8; b++) {
                for (int r = 0; r < th; r++)
                    for (int c = 0; c < tw; c++)
                        bp[r * tw + c] = (uint8_t)((plane[(y0 + r) * W + (x0 + c)] >> b) & 1u);
                raw += 29; /* ceil(225/8) = 29B raw bitplane */
                r1 += bp_rank1_bytes(bp, th, tw);
                /* 1x3 horizontal (75 cells) */
                for (int r = 0; r < th; r++)
                    for (int cg = 0; cg < 5; cg++) {
                        int k = r * 5 + cg;
                        g[k] = (uint8_t)((bp[r*tw + 3*cg]<<2)|(bp[r*tw + 3*cg+1]<<1)|bp[r*tw + 3*cg+2]);
                    }
                h3 += active_bucket_roundtrip(g, 75, 3, false, NULL, NULL);
                /* 3x1 vertical (75 cells) */
                for (int rg = 0; rg < 5; rg++)
                    for (int c = 0; c < tw; c++) {
                        int k = rg * tw + c;
                        g[k] = (uint8_t)((bp[(3*rg)*tw+c]<<2)|(bp[(3*rg+1)*tw+c]<<1)|bp[(3*rg+2)*tw+c]);
                    }
                v3 += active_bucket_roundtrip(g, 75, 3, false, NULL, NULL);

                /* 1x5 horizontal (45 cells) + Can16 */
                for (int r = 0; r < th; r++)
                    for (int cg = 0; cg < 3; cg++) {
                        int k = r * 3 + cg, p = r * tw + 5 * cg;
                        g[k] = (uint8_t)((bp[p]<<4)|(bp[p+1]<<3)|(bp[p+2]<<2)|(bp[p+3]<<1)|bp[p+4]);
                    }
                size_t ch5 = active_bucket_roundtrip(g, 45, 5, false, NULL, NULL);
                h5 += ch5;
                for (int i = 0; i < 45; i++) { sA[i] = CAN16_ID[g[i]]; sB[i] = CAN16_MAJ[g[i]]; }
                size_t ch5c = 1 + active_bucket_roundtrip(sA, 45, 4, false, NULL, NULL) + bp_rank1_bytes(sB, 15, 3);
                if (ch5c > ch5) ch5c = ch5;
                h5c += ch5c;

                /* 5x1 vertical (45 cells) + Can16 */
                for (int rg = 0; rg < 3; rg++)
                    for (int c = 0; c < tw; c++) {
                        int k = rg * tw + c, r0 = 5 * rg;
                        g[k] = (uint8_t)((bp[r0*tw+c]<<4)|(bp[(r0+1)*tw+c]<<3)|(bp[(r0+2)*tw+c]<<2)|(bp[(r0+3)*tw+c]<<1)|bp[(r0+4)*tw+c]);
                    }
                size_t cv5 = active_bucket_roundtrip(g, 45, 5, false, NULL, NULL);
                v5 += cv5;
                for (int i = 0; i < 45; i++) { sA[i] = CAN16_ID[g[i]]; sB[i] = CAN16_MAJ[g[i]]; }
                size_t cv5c = 1 + active_bucket_roundtrip(sA, 45, 4, false, NULL, NULL) + bp_rank1_bytes(sB, 3, 15);
                if (cv5c > cv5) cv5c = cv5;
                v5c += cv5c;

                size_t m5 = (ch5c < cv5c) ? ch5c : cv5c;
                min5hv += (m5 + 1 < ch5c + 1 ? m5 + 1 : m5 + 1);
            }
        }
    }
    double rf = (double)raw;
    printf("  [%s] 15x15 (H vs V bitplanes): R1=%5.2f%% | 1x3=%5.2f%% 3x1=%5.2f%% | 1x5=%5.2f%% 5x1=%5.2f%% | Can16_H=%5.2f%% Can16_V=%5.2f%% min(H,V)=%5.2f%%\n",
           name, 100.0*(1.0-r1/rf), 100.0*(1.0-h3/rf), 100.0*(1.0-v3/rf),
           100.0*(1.0-h5/rf), 100.0*(1.0-v5/rf), 100.0*(1.0-h5c/rf), 100.0*(1.0-v5c/rf),
           100.0*(1.0-min5hv/rf));
}

int main(int argc, char **argv) {
    init_tables();
    const char *base = (argc > 1 && argv[1][0]) ? argv[1] : ".";
    struct { const char *name; const char *file; } clips[] = {
        { "Debugging_Y",    "Debugging_1920x1080_420.y4m" },
        { "MobileScreen_Y", "MobileScreen_1078x2220_420.y4m" },
        { "Wikipedia_Y",    "Wikipedia_1920x1080_420.y4m" },
        { "NoiseOcean_Y",   "NoiseOcean_1920x1080_420.y4m" },
        { "DucksTakeOff_Y", "DucksTakeOff_1280x720_444.y4m" },
    };
    clock_t t0 = clock();
    for (int i = 0; i < 5; i++) {
        char path[512];
        snprintf(path, sizeof(path), "%s/%s", base, clips[i].file);
        int W = 0, H = 0;
        uint8_t *y = load_y4m_first_y(path, &W, &H);
        eval_clip_12x20_and_8x30(clips[i].name, y, W, H, 0); /* RAW */
        eval_clip_12x20_and_8x30(clips[i].name, y, W, H, 1); /* GRAY */
        eval_clip_12x20_and_8x30(clips[i].name, y, W, H, 2); /* MED */
        eval_pentomino_and_crossplane(clips[i].name, y, W, H);
        free(y);
    }
    printf("\nCompleted 5-clip exhaustive C11 bit-exact bucket probe in %.3f s\n",
           (double)(clock() - t0) / CLOCKS_PER_SEC);
    return 0;
}
