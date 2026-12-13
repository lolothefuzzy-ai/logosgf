#define _CRT_SECURE_NO_WARNINGS
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <time.h>

/* ============================================================================
 * Follow-Up Probe:
 *  1. Width Sweep on exact 8x40 (320px = 40B/bp) tiles:
 *     Rank1-BP vs 1x2(GF4) vs 1x4(GF16) vs 2x2(GF16) vs 1x5(GF32)
 *     vs GF32->Can16+Maj vs 1x6(GF64) vs 1x8(byte) vs Quad-GF(16)+4xGF(2)!
 *  2. 2D 5-Cross Pentomino Lattice ((x - 2y) % 5 == 0) vs 1x5 vs 5x1 on 20x20!
 *  3. Cross-Channel 3-Bit GF(8) = (Y_b, U_b, V_b) on DucksTakeOff 4:4:4!
 *  4. Structured 16B Telemetry (telemetry_16b.bin) under GF(32)/GF(8) Buckets!
 *  5. Single-Thread C11 Decode Throughput (MB/s) of 1x5 GF(32) Can16+Maj!
 * ============================================================================ */

static uint8_t CAN16_ID[32], CAN16_MAJ[32], CAN16_REP[16];
static uint8_t ORB3_ID[8], ORB3_POL[8], ORB3_DIR[8];
static uint8_t GF16_M[16][16], GF16_I[16];

static int popcnt32(uint32_t x) {
    int c = 0; while (x) { c += (int)(x & 1u); x >>= 1; } return c;
}

static void init_tables(void) {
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
    uint8_t rmap[32]; memset(rmap, 255, sizeof(rmap));
    int n16 = 0;
    for (int x = 0; x < 32; x++) {
        uint8_t maj = (popcnt32((uint32_t)x) >= 3) ? 1u : 0u;
        uint8_t c = maj ? (uint8_t)(x ^ 31u) : (uint8_t)x;
        if (rmap[c] == 255) { rmap[c] = (uint8_t)n16; CAN16_REP[n16++] = c; }
        CAN16_ID[x] = rmap[c];
        CAN16_MAJ[x] = maj;
    }
    for (int x = 0; x < 8; x++) {
        uint8_t t = (uint8_t)((x ^ (x >> 1)) & 3u);
        uint8_t o = (t == 0u) ? 0u : ((t == 3u) ? 1u : 2u);
        ORB3_ID[x] = o;
        ORB3_POL[x] = (uint8_t)((x >> 2) & 1u);
        ORB3_DIR[x] = (o == 2u) ? (uint8_t)(((x >> 2) ^ (x >> 1)) & 1u) : 0u;
    }
}

static int ceil_log2_u(int k) { int b = 0, p = 1; while (p < k) { b++; p <<= 1; } return b; }

static size_t bp_rank1_bytes(const uint8_t *bp, int R, int C) {
    int n = R * C;
    bool all0 = true, all1 = true;
    for (int i = 0; i < n; i++) { if (bp[i]) all0 = false; else all1 = false; }
    if (all0 || all1) return 0;
    bool xor_ok = true;
    for (int r = 1; r < R && xor_ok; r++) {
        uint8_t d = (uint8_t)(bp[r * C] ^ bp[0]);
        for (int c = 1; c < C; c++) if ((uint8_t)(bp[r * C + c] ^ bp[c]) != d) { xor_ok = false; break; }
    }
    if (xor_ok) return (size_t)((R + 7) / 8 + (C + 7) / 8);
    int first_nz = -1;
    for (int r = 0; r < R && first_nz < 0; r++)
        for (int c = 0; c < C; c++) if (bp[r * C + c]) { first_nz = r; break; }
    bool and_ok = true;
    for (int r = 0; r < R && and_ok; r++) {
        bool r0 = true;
        for (int c = 0; c < C; c++) if (bp[r * C + c]) { r0 = false; break; }
        if (!r0) for (int c = 0; c < C; c++) if (bp[r * C + c] != bp[first_nz * C + c]) { and_ok = false; break; }
    }
    if (and_ok) return (size_t)((R + 7) / 8 + (C + 7) / 8);
    return (size_t)((n + 7) / 8);
}

/* Active subset bucket byte cost (supports up to 8-bit alphabet!) */
static size_t active_bucket_cost_any(const uint8_t *vals, int n, int alpha_bits) {
    uint64_t seen[4] = {0, 0, 0, 0};
    int K = 0;
    for (int i = 0; i < n; i++) {
        uint8_t v = vals[i];
        uint64_t bit = 1ULL << (v & 63u);
        if (!(seen[v >> 6] & bit)) { seen[v >> 6] |= bit; K++; }
    }
    size_t raw_bytes = (size_t)((n * alpha_bits + 7) / 8);
    if (K == 1) return 1;
    int mask_bytes = (alpha_bits <= 3) ? 1 : (1 << (alpha_bits - 3));
    int list_bytes = 1 + (K * alpha_bits + 7) / 8;
    int hdr = (mask_bytes <= list_bytes) ? mask_bytes : list_bytes;
    int ibits = ceil_log2_u(K);
    size_t tot = (size_t)hdr + (size_t)((n * ibits + 7) / 8);
    return tot < raw_bytes ? tot : raw_bytes;
}

static size_t rank1_gf16_bytes(const uint8_t *mat, int R, int C) {
    int n = R * C;
    bool same = true;
    for (int i = 1; i < n; i++) if (mat[i] != mat[0]) { same = false; break; }
    if (same) return 1;
    bool xor_ok = true;
    for (int r = 1; r < R && xor_ok; r++) {
        uint8_t d = (uint8_t)(mat[r * C] ^ mat[0]);
        for (int c = 1; c < C; c++) if ((uint8_t)(mat[r * C + c] ^ mat[c]) != d) { xor_ok = false; break; }
    }
    if (xor_ok) return (size_t)(1 + ((R + C) * 4 + 7) / 8);
    int piv = -1;
    for (int i = 0; i < n; i++) if (mat[i]) { piv = i; break; }
    if (piv >= 0) {
        int pr = piv / C, pc = piv % C;
        uint8_t inv = GF16_I[mat[piv]], Rv[64];
        for (int r = 0; r < R; r++) Rv[r] = GF16_M[mat[r * C + pc]][inv];
        bool ok = true;
        for (int r = 0; r < R && ok; r++)
            for (int c = 0; c < C; c++)
                if (GF16_M[Rv[r]][mat[pr * C + c]] != mat[r * C + c]) { ok = false; break; }
        if (ok) return (size_t)(1 + ((R + C) * 4 + 7) / 8);
    }
    return (size_t)((n * 4 + 7) / 8);
}

static uint8_t *load_y4m_plane0(const char *path, int *W_out, int *H_out) {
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

static void width_sweep_8x40(const char *name, const uint8_t *plane, int W, int H, bool gray) {
    /* 8 rows x 40 cols = 320 px (40 B/bp) -> exact for 1x2, 1x4, 2x2, 1x5, 1x8! */
    const int tw = 40, th = 8;
    int nx = W / tw, ny = H / th;
    size_t raw = 0, r1 = 0, w2 = 0, w4 = 0, w2x2 = 0, w5 = 0, w5_c16 = 0, w8 = 0;
    size_t w4_r1gf16 = 0, sub2_2x10_gf16 = 0;
    uint8_t bp[320], g[160], sA[160], sB[160];

    for (int ty = 0; ty < ny; ty++) {
        int y0 = ty * th;
        for (int tx = 0; tx < nx; tx++) {
            int x0 = tx * tw;
            for (int b = 0; b < 8; b++) {
                for (int r = 0; r < th; r++)
                    for (int c = 0; c < tw; c++) {
                        uint8_t px = plane[(y0 + r) * W + (x0 + c)];
                        if (gray) px ^= (uint8_t)(px >> 1);
                        bp[r * tw + c] = (uint8_t)((px >> b) & 1u);
                    }
                raw += 40;
                r1 += bp_rank1_bytes(bp, th, tw);
                /* 1x2 */
                for (int i = 0; i < 160; i++) g[i] = (uint8_t)((bp[2*i]<<1)|bp[2*i+1]);
                w2 += active_bucket_cost_any(g, 160, 2);
                /* 1x4 (80 cells, 8x10) */
                for (int i = 0; i < 80; i++) {
                    int p = 4 * i;
                    g[i] = (uint8_t)((bp[p]<<3)|(bp[p+1]<<2)|(bp[p+2]<<1)|bp[p+3]);
                }
                w4 += active_bucket_cost_any(g, 80, 4);
                size_t cg4r = rank1_gf16_bytes(g, th, tw / 4);
                w4_r1gf16 += (cg4r < active_bucket_cost_any(g, 80, 4) ? cg4r : active_bucket_cost_any(g, 80, 4));
                /* 2x2 (4 rows of 20 = 80 cells) */
                for (int rg = 0; rg < 4; rg++)
                    for (int cg = 0; cg < 20; cg++) {
                        int k = rg * 20 + cg, r = 2 * rg, c = 2 * cg;
                        g[k] = (uint8_t)((bp[r*tw+c]<<3)|(bp[r*tw+c+1]<<2)|(bp[(r+1)*tw+c]<<1)|bp[(r+1)*tw+c+1]);
                    }
                w2x2 += active_bucket_cost_any(g, 80, 4);
                /* 1x5 (64 cells, 8x8!) */
                for (int i = 0; i < 64; i++) {
                    int p = 5 * i;
                    g[i] = (uint8_t)((bp[p]<<4)|(bp[p+1]<<3)|(bp[p+2]<<2)|(bp[p+3]<<1)|bp[p+4]);
                }
                size_t cg5 = active_bucket_cost_any(g, 64, 5);
                w5 += cg5;
                for (int i = 0; i < 64; i++) { sA[i] = CAN16_ID[g[i]]; sB[i] = CAN16_MAJ[g[i]]; }
                size_t c16 = active_bucket_cost_any(sA, 64, 4);
                size_t c16r = rank1_gf16_bytes(sA, 8, 8);
                size_t cm = bp_rank1_bytes(sB, 8, 8);
                size_t c5c = 1 + (c16 < c16r ? c16 : c16r) + cm;
                w5_c16 += (c5c < cg5 ? c5c : cg5);
                /* 1x8 (40 cells of 8-bit) */
                for (int i = 0; i < 40; i++) {
                    int p = 8 * i;
                    uint8_t v = 0;
                    for (int j = 0; j < 8; j++) v = (uint8_t)((v << 1) | bp[p + j]);
                    g[i] = v;
                }
                w8 += active_bucket_cost_any(g, 40, 8);
                /* Compare R1-BP on 1x8 vs 1x6? Sub 1x4 8x10 + 1x5 */
                (void)sub2_2x10_gf16;
            }
        }
    }
    double rf = (double)raw;
    printf("[%s | 8x40 | %s] R1-BP=%5.2f%% | 1x2=%5.2f%% | 1x4=%5.2f%% | 2x2=%5.2f%% | 1x5(GF32)=%5.2f%% | Can16+R1+M=%5.2f%% | 1x8=%5.2f%%\n",
           name, gray ? "GRAY" : "RAW ",
           100.0*(1.0-r1/rf), 100.0*(1.0-w2/rf), 100.0*(1.0-w4/rf), 100.0*(1.0-w2x2/rf),
           100.0*(1.0-w5/rf), 100.0*(1.0-w5_c16/rf), 100.0*(1.0-w8/rf));
}

/* Test 1x6 on 8x24 = 192px (24 = 8*3 = 6*4 = 4*6 = 3*8) vs 1x3, 1x4, 1x6, 1x8 */
static void width_sweep_8x24(const char *name, const uint8_t *plane, int W, int H) {
    const int tw = 24, th = 8;
    int nx = W / tw, ny = H / th;
    size_t raw = 0, w3 = 0, w4 = 0, w6 = 0, w8 = 0;
    uint8_t bp[192], g[64];
    for (int ty = 0; ty < ny; ty++) {
        int y0 = ty * th;
        for (int tx = 0; tx < nx; tx++) {
            int x0 = tx * tw;
            for (int b = 0; b < 8; b++) {
                for (int r = 0; r < th; r++)
                    for (int c = 0; c < tw; c++) {
                        uint8_t px = plane[(y0 + r) * W + (x0 + c)];
                        px ^= (uint8_t)(px >> 1);
                        bp[r * tw + c] = (uint8_t)((px >> b) & 1u);
                    }
                raw += 24;
                for (int i = 0; i < 64; i++) g[i] = (uint8_t)((bp[3*i]<<2)|(bp[3*i+1]<<1)|bp[3*i+2]);
                w3 += active_bucket_cost_any(g, 64, 3);
                for (int i = 0; i < 48; i++) g[i] = (uint8_t)((bp[4*i]<<3)|(bp[4*i+1]<<2)|(bp[4*i+2]<<1)|bp[4*i+3]);
                w4 += active_bucket_cost_any(g, 48, 4);
                for (int i = 0; i < 32; i++) {
                    int p = 6 * i;
                    g[i] = (uint8_t)((bp[p]<<5)|(bp[p+1]<<4)|(bp[p+2]<<3)|(bp[p+3]<<2)|(bp[p+4]<<1)|bp[p+5]);
                }
                w6 += active_bucket_cost_any(g, 32, 6);
                for (int i = 0; i < 24; i++) {
                    int p = 8 * i; uint8_t v = 0;
                    for (int j = 0; j < 8; j++) v = (uint8_t)((v << 1) | bp[p + j]);
                    g[i] = v;
                }
                w8 += active_bucket_cost_any(g, 24, 8);
            }
        }
    }
    double rf = (double)raw;
    printf("[%s | 8x24 | GRAY] 1x3(GF8)=%5.2f%% | 1x4(GF16)=%5.2f%% | 1x6(GF64)=%5.2f%% | 1x8=%5.2f%%\n",
           name, 100.0*(1.0-w3/rf), 100.0*(1.0-w4/rf), 100.0*(1.0-w6/rf), 100.0*(1.0-w8/rf));
}

/* 5-Cross Pentomino Lattice vs 1x5 vs 5x1 on 20x20 tiles (toroidal cross inside 20x20: 80 crosses of 5 bits!) */
static void test_5cross_lattice(const char *name, const uint8_t *plane, int W, int H) {
    const int T = 20; /* 20x20 = 400px -> 80 crosses, 80 1x5, 80 5x1 */
    int nx = W / T, ny = H / T;
    int cross_centers[80][2], nc = 0;
    uint8_t hit[400]; memset(hit, 0, sizeof(hit));
    for (int y = 0; y < T; y++) {
        for (int x = 0; x < T; x++) {
            if (((x - 2 * y) % 5 + 5) % 5 == 0) {
                cross_centers[nc][0] = y; cross_centers[nc][1] = x; nc++;
                int coords[5][2] = {{y,x},{y,(x+T-1)%T},{y,(x+1)%T},{(y+T-1)%T,x},{(y+1)%T,x}};
                for (int k = 0; k < 5; k++) hit[coords[k][0]*T + coords[k][1]]++;
            }
        }
    }
    if (nc != 80) abort();
    for (int i = 0; i < 400; i++) if (hit[i] != 1) abort(); /* verified exact disjoint 100% tiling! */

    size_t raw = 0, c_1x5 = 0, c_5x1 = 0, c_cross = 0, c_cross_c16 = 0, c_1x5_c16 = 0;
    uint8_t bp[400], g[80], sA[80], sB[80];
    for (int ty = 0; ty < ny; ty++) {
        int y0 = ty * T;
        for (int tx = 0; tx < nx; tx++) {
            int x0 = tx * T;
            for (int b = 0; b < 8; b++) {
                for (int r = 0; r < T; r++)
                    for (int c = 0; c < T; c++) {
                        uint8_t px = plane[(y0+r)*W + (x0+c)];
                        px ^= (uint8_t)(px >> 1);
                        bp[r*T + c] = (uint8_t)((px >> b) & 1u);
                    }
                raw += 50;
                /* 1x5 */
                for (int r = 0; r < T; r++)
                    for (int cg = 0; cg < 4; cg++) {
                        int p = r*T + 5*cg;
                        g[r*4+cg] = (uint8_t)((bp[p]<<4)|(bp[p+1]<<3)|(bp[p+2]<<2)|(bp[p+3]<<1)|bp[p+4]);
                    }
                size_t b1 = active_bucket_cost_any(g, 80, 5); c_1x5 += b1;
                for (int i = 0; i < 80; i++) { sA[i] = CAN16_ID[g[i]]; sB[i] = CAN16_MAJ[g[i]]; }
                size_t b1c = 1 + active_bucket_cost_any(sA, 80, 4) + bp_rank1_bytes(sB, 20, 4);
                c_1x5_c16 += (b1c < b1 ? b1c : b1);

                /* 5x1 */
                for (int rg = 0; rg < 4; rg++)
                    for (int c = 0; c < T; c++) {
                        int r = 5 * rg;
                        g[rg*T+c] = (uint8_t)((bp[r*T+c]<<4)|(bp[(r+1)*T+c]<<3)|(bp[(r+2)*T+c]<<2)|(bp[(r+3)*T+c]<<1)|bp[(r+4)*T+c]);
                    }
                c_5x1 += active_bucket_cost_any(g, 80, 5);

                /* 5-Cross */
                for (int i = 0; i < 80; i++) {
                    int y = cross_centers[i][0], x = cross_centers[i][1];
                    g[i] = (uint8_t)((bp[y*T+x]<<4)|(bp[y*T+(x+T-1)%T]<<3)|(bp[y*T+(x+1)%T]<<2)|(bp[((y+T-1)%T)*T+x]<<1)|bp[((y+1)%T)*T+x]);
                }
                size_t bc = active_bucket_cost_any(g, 80, 5); c_cross += bc;
                for (int i = 0; i < 80; i++) { sA[i] = CAN16_ID[g[i]]; sB[i] = CAN16_MAJ[g[i]]; }
                size_t bcc = 1 + active_bucket_cost_any(sA, 80, 4) + bp_rank1_bytes(sB, 20, 4);
                c_cross_c16 += (bcc < bc ? bcc : bc);
            }
        }
    }
    double rf = (double)raw;
    printf("  [%s | 20x20 GRAY] 1x5=%5.2f%% (Can16=%5.2f%%) | 5x1=%5.2f%% | 5-Cross=%5.2f%% (Can16=%5.2f%%)\n",
           name, 100.0*(1.0-c_1x5/rf), 100.0*(1.0-c_1x5_c16/rf), 100.0*(1.0-c_5x1/rf),
           100.0*(1.0-c_cross/rf), 100.0*(1.0-c_cross_c16/rf));
}

/* Benchmark 1T C11 Decode Speed of 1x5 GF(32) Can16+Maj (4-bit unpack + MAJ flip -> 16x15 tile) */
static void bench_decode_speed(void) {
    const int N_CELLS = 48; /* 16x15 -> 48 5-bit cells = 240 bits = 30 B */
    uint8_t c16_packed[24];
    uint8_t maj_bytes[6];
    for (int i = 0; i < 24; i++) c16_packed[i] = (uint8_t)((i * 7 + 3) & 0xFFu);
    for (int i = 0; i < 6; i++)  maj_bytes[i]  = (uint8_t)(0xA5u ^ i);

    const int REPS = 2000000; /* 2M blocks * 30 B = 60 MB */
    volatile uint32_t sink = 0;
    uint8_t out_cells[48];
    clock_t t0 = clock();
    for (int rep = 0; rep < REPS; rep++) {
        for (int i = 0; i < 24; i++) {
            uint8_t pb = c16_packed[i];
            uint8_t mb = maj_bytes[i >> 2];
            int sh = (i & 3) * 2;
            uint8_t m0 = ((mb >> sh) & 1u) ? 31u : 0u;
            uint8_t m1 = ((mb >> (sh + 1)) & 1u) ? 31u : 0u;
            out_cells[2*i]     = (uint8_t)(CAN16_REP[pb & 15u] ^ m0);
            out_cells[2*i + 1] = (uint8_t)(CAN16_REP[pb >> 4]  ^ m1);
        }
        sink += out_cells[rep & 47];
    }
    double sec = (double)(clock() - t0) / CLOCKS_PER_SEC;
    double mb = ((double)REPS * 30.0) / (1024.0 * 1024.0);
    printf("\n[1T Decode Speed] GF(32) Can16+Maj (2M x 48-cell 240b blocks = %.1f MB): %.1f MB/s (sink=%u, N=%d)\n",
           mb, mb / sec, sink, N_CELLS);
}

/* Test 16B Telemetry binary framed as width=16 rows! */
static void test_telemetry_16b(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "Cannot open %s\n", path); return; }
    uint8_t *buf = (uint8_t *)malloc(65536);
    if (fread(buf, 1, 65536, f) != 65536) { fclose(f); free(buf); return; }
    fclose(f);
    /* Frame as width=16 x height=4096, compare 16x16 tiles vs width=15 (Wait: width=16! 1x4 & 1x8 & 16x16!)
     * Wait: try 1x4 vs 16-row x 15-col? No, 16-byte struct has column alignment 16 -> test vertical 5x1 (across rows!), 3x1, 4x1! */
    const int W = 16;
    int ny = 4096 / 15; /* 15 rows x 16 cols = 240 B/tile -> tests VERTICAL 5x1 (GF32) & 3x1 (GF8) down each struct column! */
    size_t raw = 0, r1 = 0, v3 = 0, v5 = 0, v5c = 0, v4 = 0;
    uint8_t bp[256], g[80], sA[80], sB[80];
    for (int ty = 0; ty < ny; ty++) {
        int y0 = ty * 15;
        for (int b = 0; b < 8; b++) {
            for (int r = 0; r < 15; r++)
                for (int c = 0; c < 16; c++)
                    bp[r * W + c] = (uint8_t)((buf[(y0 + r) * W + c] >> b) & 1u);
            raw += 30;
            r1 += bp_rank1_bytes(bp, 15, 16);
            for (int rg = 0; rg < 5; rg++)
                for (int c = 0; c < 16; c++) {
                    int r = 3 * rg;
                    g[rg*16+c] = (uint8_t)((bp[r*16+c]<<2)|(bp[(r+1)*16+c]<<1)|bp[(r+2)*16+c]);
                }
            v3 += active_bucket_cost_any(g, 80, 3);
            for (int rg = 0; rg < 3; rg++)
                for (int c = 0; c < 16; c++) {
                    int r = 5 * rg;
                    g[rg*16+c] = (uint8_t)((bp[r*16+c]<<4)|(bp[(r+1)*16+c]<<3)|(bp[(r+2)*16+c]<<2)|(bp[(r+3)*16+c]<<1)|bp[(r+4)*16+c]);
                }
            size_t cv5 = active_bucket_cost_any(g, 48, 5);
            v5 += cv5;
            for (int i = 0; i < 48; i++) { sA[i] = CAN16_ID[g[i]]; sB[i] = CAN16_MAJ[g[i]]; }
            size_t cv5c = 1 + active_bucket_cost_any(sA, 48, 4) + bp_rank1_bytes(sB, 3, 16);
            v5c += (cv5c < cv5 ? cv5c : cv5);
        }
    }
    /* Also 16x16 vertical 4x1 */
    size_t raw16 = 0;
    for (int ty = 0; ty < 4096 / 16; ty++) {
        int y0 = ty * 16;
        for (int b = 0; b < 8; b++) {
            for (int r = 0; r < 16; r++)
                for (int c = 0; c < 16; c++) bp[r*16+c] = (uint8_t)((buf[(y0+r)*16+c] >> b) & 1u);
            raw16 += 32;
            for (int rg = 0; rg < 4; rg++)
                for (int c = 0; c < 16; c++) {
                    int r = 4 * rg;
                    g[rg*16+c] = (uint8_t)((bp[r*16+c]<<3)|(bp[(r+1)*16+c]<<2)|(bp[(r+2)*16+c]<<1)|bp[(r+3)*16+c]);
                }
            v4 += active_bucket_cost_any(g, 64, 4);
        }
    }
    double rf = (double)raw, r16 = (double)raw16;
    printf("\n[telemetry_16b.bin | Vertical Field-Slice] R1-BP=%5.2f%% | 3x1_GF8=%5.2f%% | 4x1_GF16=%5.2f%% | 5x1_GF32=%5.2f%% | 5x1_Can16+Maj=%5.2f%%\n",
           100.0*(1.0-r1/rf), 100.0*(1.0-v3/rf), 100.0*(1.0-v4/r16), 100.0*(1.0-v5/rf), 100.0*(1.0-v5c/rf));
    free(buf);
}

/* Cross-Channel 3-Bit GF(8) = (Y_b, U_b, V_b) on DucksTakeOff 4:4:4! */
static void test_yuv444_cross3(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return;
    char line[512];
    if (!fgets(line, sizeof(line), f)) { fclose(f); return; }
    if (!fgets(line, sizeof(line), f)) { fclose(f); return; }
    int W = 1280, H = 720;
    size_t n = (size_t)W * (size_t)H;
    uint8_t *Y = (uint8_t *)malloc(n), *U = (uint8_t *)malloc(n), *V = (uint8_t *)malloc(n);
    if (fread(Y, 1, n, f) != n || fread(U, 1, n, f) != n || fread(V, 1, n, f) != n) {
        fclose(f); free(Y); free(U); free(V); return;
    }
    fclose(f);
    size_t raw = 0, sep_r1 = 0, cross_gf8 = 0, cross_3orb = 0;
    uint8_t bpY[256], bpU[256], bpV[256], g[256], o[256], p[256];
    int nx = W / 16, ny = H / 16;
    for (int ty = 0; ty < ny; ty++) {
        for (int tx = 0; tx < nx; tx++) {
            for (int b = 0; b < 8; b++) {
                int k = 0;
                for (int r = 0; r < 16; r++)
                    for (int c = 0; c < 16; c++) {
                        size_t idx = (size_t)(ty*16+r)*W + (tx*16+c);
                        bpY[k] = (uint8_t)((Y[idx] >> b) & 1u);
                        bpU[k] = (uint8_t)((U[idx] >> b) & 1u);
                        bpV[k] = (uint8_t)((V[idx] >> b) & 1u);
                        g[k] = (uint8_t)((bpY[k] << 2) | (bpU[k] << 1) | bpV[k]);
                        k++;
                    }
                raw += 96; /* 3 * 32B */
                sep_r1 += bp_rank1_bytes(bpY, 16, 16) + bp_rank1_bytes(bpU, 16, 16) + bp_rank1_bytes(bpV, 16, 16);
                size_t cg = active_bucket_cost_any(g, 256, 3);
                cross_gf8 += cg;

                int uniq = 0, n2 = 0;
                for (int i = 0; i < 256; i++) {
                    o[i] = ORB3_ID[g[i]]; uniq |= (1 << o[i]);
                    if (o[i] == 2) n2++;
                    p[i] = ORB3_POL[g[i]];
                }
                int ku = popcnt32((uint32_t)uniq);
                size_t co = (ku == 1) ? 1u : ((ku == 2) ? 33u : 52u); /* 5 trits/B for 256 -> 52B */
                size_t cp = bp_rank1_bytes(p, 16, 16);
                size_t cd = (size_t)((n2 + 7) / 8);
                size_t to = 1 + co + cp + cd;
                cross_3orb += (to < cg ? to : cg);
            }
        }
    }
    double rf = (double)raw;
    printf("[DucksTakeOff_444 Cross-Channel (Y,U,V)_b] Sep_R1-BP=%5.2f%% | Cross_GF8=%5.2f%% | Cross_3Orb=%5.2f%%\n",
           100.0*(1.0-sep_r1/rf), 100.0*(1.0-cross_gf8/rf), 100.0*(1.0-cross_3orb/rf));
    free(Y); free(U); free(V);
}

int main(int argc, char **argv) {
    init_tables();
    const char *base = (argc > 1 && argv[1][0]) ? argv[1] : ".";
    const char *tel_path = (argc > 2 && argv[2][0]) ? argv[2] : "logos_codec/test_inputs/telemetry_16b.bin";
    struct { const char *name; const char *file; } clips[] = {
        { "Debugging_Y",    "Debugging_1920x1080_420.y4m" },
        { "MobileScreen_Y", "MobileScreen_1078x2220_420.y4m" },
        { "Wikipedia_Y",    "Wikipedia_1920x1080_420.y4m" },
        { "NoiseOcean_Y",   "NoiseOcean_1920x1080_420.y4m" },
        { "DucksTakeOff_Y", "DucksTakeOff_1280x720_444.y4m" },
    };
    for (int i = 0; i < 5; i++) {
        char path[512];
        snprintf(path, sizeof(path), "%s/%s", base, clips[i].file);
        int W = 0, H = 0;
        uint8_t *y = load_y4m_plane0(path, &W, &H);
        width_sweep_8x40(clips[i].name, y, W, H, false);
        width_sweep_8x40(clips[i].name, y, W, H, true);
        width_sweep_8x24(clips[i].name, y, W, H);
        test_5cross_lattice(clips[i].name, y, W, H);
        fflush(stdout);
        free(y);
    }
    test_telemetry_16b(tel_path);
    char yuv_path[512];
    snprintf(yuv_path, sizeof(yuv_path), "%s/DucksTakeOff_1280x720_444.y4m", base);
    test_yuv444_cross3(yuv_path);
    bench_decode_speed();
    return 0;
}
