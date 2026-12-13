#define _CRT_SECURE_NO_WARNINGS
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

/* ============================================================================
 * Native 16x16 LOGOS Tile Integration Probe:
 *   Compare EXACT current LOGOS tile coders:
 *     Baseline = min(CONST, MED/LEFT/TOP + CLZ Rice/RLE-Rice, Quad-GF16/GF8/4xGF2 on Raw & Gray & MED)
 *   Against:
 *     + GF(8)->3Orb / Can4+Maj (5*(1x3)+1b edge per row)
 *     + GF(32)->Can16+Maj     (3*(1x5)+1b edge per row, + Rank-Sorted unary/Rice bucket coding!)
 *     + 1x8 List Bucketing     (2*(1x8) per row -> verify fair vs 5-bit & 3-bit!)
 * Also verify exact round-trip reconstruction on sampled tiles.
 * ============================================================================ */

static uint8_t CAN16_ID[32], CAN16_MAJ[32], CAN16_REP[16];
static uint8_t ORB3_ID[8], ORB3_POL[8], ORB3_DIR[8];
static uint8_t GF16_M[16][16], GF16_I[16];

static int popcnt32(uint32_t x) { int c = 0; while (x) { c += (int)(x & 1u); x >>= 1; } return c; }
static int ceil_log2_u(int k) { int b = 0, p = 1; while (p < k) { b++; p <<= 1; } return b; }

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

/* Frequency-sorted truncated-unary / Rice + fixed-width active bucket coder */
static size_t active_bucket_cost_ranked(const uint8_t *vals, int n, int alpha_bits) {
    int cnt[256]; memset(cnt, 0, sizeof(cnt));
    for (int i = 0; i < n; i++) cnt[vals[i]]++;
    int syms[256], K = 0;
    for (int s = 0; s < (1 << alpha_bits); s++) if (cnt[s] > 0) syms[K++] = s;
    size_t raw_bytes = (size_t)((n * alpha_bits + 7) / 8);
    if (K == 1) return 1;

    /* Option A: Bitmask / List header + Fixed ceil(log2(K)) packing */
    int mask_bytes = (alpha_bits <= 3) ? 1 : (1 << (alpha_bits - 3));
    int list_bytes = 1 + (K * alpha_bits + 7) / 8;
    int hdr = (mask_bytes <= list_bytes) ? mask_bytes : list_bytes;
    int ibits = ceil_log2_u(K);
    size_t best = (size_t)hdr + (size_t)((n * ibits + 7) / 8);

    /* Option B: Frequency-Sorted MTF/Rank Order + Unary(0, 10, 110, ... max K-1, last ends without trailing 0!)
     * Header = list_bytes (ordered symbols: 1B K + ceil(K*alpha_bits/8)) */
    if (K >= 3 && K <= 16) {
        /* Insertion sort syms descending by cnt */
        for (int i = 1; i < K; i++) {
            int key = syms[i], kc = cnt[key], j = i - 1;
            while (j >= 0 && cnt[syms[j]] < kc) { syms[j + 1] = syms[j]; j--; }
            syms[j + 1] = key;
        }
        size_t u_bits = 0;
        for (int r = 0; r < K; r++) {
            int len = (r < K - 1) ? (r + 1) : (K - 1);
            u_bits += (size_t)cnt[syms[r]] * (size_t)len;
        }
        size_t u_tot = (size_t)list_bytes + (u_bits + 7u) / 8u;
        if (u_tot < best) best = u_tot;
    }
    return best < raw_bytes ? best : raw_bytes;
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
        uint8_t inv = GF16_I[mat[piv]], Rv[32];
        for (int r = 0; r < R; r++) Rv[r] = GF16_M[mat[r * C + pc]][inv];
        bool ok = true;
        for (int r = 0; r < R && ok; r++)
            for (int c = 0; c < C; c++)
                if (GF16_M[Rv[r]][mat[pr * C + c]] != mat[r * C + c]) { ok = false; break; }
        if (ok) return (size_t)(1 + ((R + C) * 4 + 7) / 8);
    }
    return (size_t)((n * 4 + 7) / 8);
}

static uint8_t zz8(int8_t s) { return (uint8_t)(((uint8_t)s << 1) ^ (uint8_t)(s >> 7)); }
static uint8_t med_p(uint8_t L, uint8_t T, uint8_t TL) {
    uint8_t mx = (L > T) ? L : T, mn = (L < T) ? L : T;
    return (TL >= mx) ? mn : ((TL <= mn) ? mx : (uint8_t)(L + T - TL));
}

/* Matches tile_fold.c tile16 predictor + Rice/RLE-Rice + Quad-GF(16/4xGF2) baseline! */
static size_t rice256_best(const uint8_t in[256], uint8_t zz_out[256]) {
    uint64_t e0 = 0, e1 = 0, e2 = 0, e3 = 0;
    for (int c = 1; c < 16; c++) {
        uint8_t d = zz8((int8_t)(in[c] - in[c - 1]));
        e0 += in[c]; e1 += d; e2 += d; e3 += d;
    }
    for (int r = 1; r < 16; r++) {
        uint8_t v0 = in[r*16], dt = zz8((int8_t)(v0 - in[(r-1)*16])), dl = zz8((int8_t)(v0 - in[r*16-1]));
        e0 += v0; e1 += dl; e2 += dt; e3 += dt;
        for (int c = 1; c < 16; c++) {
            uint8_t v = in[r*16+c], L = in[r*16+c-1], T = in[(r-1)*16+c], TL = in[(r-1)*16+c-1];
            e0 += v; e1 += zz8((int8_t)(v - L)); e2 += zz8((int8_t)(v - T)); e3 += zz8((int8_t)(v - med_p(L, T, TL)));
        }
    }
    uint8_t p = 3; uint64_t be = e3;
    if (e1 < be) { be = e1; p = 1; } if (e2 < be) { be = e2; p = 2; } if (e0 < be) { be = e0; p = 0; }
    zz_out[0] = in[0];
    if (p == 0) memcpy(zz_out + 1, in + 1, 255);
    else if (p == 1) for (int i = 1; i < 256; i++) zz_out[i] = zz8((int8_t)(in[i] - in[i-1]));
    else if (p == 2) {
        for (int c = 1; c < 16; c++) zz_out[c] = zz8((int8_t)(in[c] - in[c-1]));
        for (int r = 1; r < 16; r++) for (int c = 0; c < 16; c++) zz_out[r*16+c] = zz8((int8_t)(in[r*16+c] - in[(r-1)*16+c]));
    } else {
        for (int c = 1; c < 16; c++) zz_out[c] = zz8((int8_t)(in[c] - in[c-1]));
        for (int r = 1; r < 16; r++) {
            zz_out[r*16] = zz8((int8_t)(in[r*16] - in[(r-1)*16]));
            for (int c = 1; c < 16; c++) zz_out[r*16+c] = zz8((int8_t)(in[r*16+c] - med_p(in[r*16+c-1], in[(r-1)*16+c], in[(r-1)*16+c-1])));
        }
    }
    bool all_same = true;
    for (int i = 1; i < 256; i++) if (in[i] != in[0]) { all_same = false; break; }
    if (all_same) return 2;

    size_t best = 257;
    for (int k = 0; k <= 5; k++) {
        size_t bits = 8 + 255u * (size_t)k;
        for (int i = 1; i < 256; i++) {
            uint8_t q = (uint8_t)(zz_out[i] >> k);
            bits += (q < 15u) ? (size_t)(q + 1u) : 23u;
        }
        size_t b = 2u + (bits + 7u) / 8u;
        if (b < best) best = b;
    }
    for (int k = 0; k <= 4; k++) {
        size_t bits = 8; int i = 1;
        while (i < 256) {
            if (zz_out[i] == 0u) {
                int r = 1; while (i + r < 256 && zz_out[i + r] == 0u && r < 64) r++;
                bits += 7; i += r;
            } else {
                uint8_t z = (uint8_t)(zz_out[i] - 1u), q = (uint8_t)(z >> k);
                bits += 1u + ((q < 15u) ? (size_t)(q + 1u + k) : 23u);
                i++;
            }
        }
        size_t b = 2u + (bits + 7u) / 8u;
        if (b < best) best = b;
    }
    return best < 257 ? best : 257;
}

static size_t gf_quad_plane16_cost(const uint8_t in[256]) {
    uint8_t hi[256], lo[256], bp[256];
    for (int i = 0; i < 256; i++) { hi[i] = in[i] >> 4; lo[i] = in[i] & 15u; }
    size_t chi = rank1_gf16_bytes(hi, 16, 16);
    size_t clo = rank1_gf16_bytes(lo, 16, 16);
    size_t c4h = 2, c4l = 2;
    for (int b = 4; b < 8; b++) {
        for (int i = 0; i < 256; i++) bp[i] = (uint8_t)((in[i] >> b) & 1u);
        c4h += bp_rank1_bytes(bp, 16, 16);
    }
    for (int b = 0; b < 4; b++) {
        for (int i = 0; i < 256; i++) bp[i] = (uint8_t)((in[i] >> b) & 1u);
        c4l += bp_rank1_bytes(bp, 16, 16);
    }
    size_t bh = chi < c4h ? chi : c4h;
    size_t bl = clo < c4l ? clo : c4l;
    return 1u + bh + bl;
}

static uint8_t *load_y4m_plane0(const char *path, int *W_out, int *H_out) {
    FILE *f = fopen(path, "rb"); if (!f) exit(1);
    char line[512]; if (!fgets(line, sizeof(line), f)) exit(1);
    int W = 0, H = 0; char *tok = strtok(line, " \t\r\n");
    while (tok) { if (tok[0]=='W') W=atoi(tok+1); else if (tok[0]=='H') H=atoi(tok+1); tok=strtok(NULL," \t\r\n"); }
    if (!fgets(line, sizeof(line), f)) exit(1);
    size_t n = (size_t)W * (size_t)H;
    uint8_t *b = (uint8_t *)malloc(n);
    if (!b || fread(b, 1, n, f) != n) exit(1);
    fclose(f); *W_out = W; *H_out = H; return b;
}

/* Native 16x16 per-bitplane coder:
 *   Compare (1) R1-BP vs (2) 1x5 GF32 Can16+Maj (16 rows x 3 cells = 48 cells + 2B edge!) + Ranked
 *   vs (3) 1x3 GF8->3Orb (16 rows x 5 cells = 80 cells + 2B edge!) vs (4) 1x8 List
 */
static size_t gf32_native16_bp_cost(const uint8_t bp[256]) {
    size_t r1 = bp_rank1_bytes(bp, 16, 16);
    uint8_t g5[48], sA[48], sB[48];
    /* 16 rows x 3 cells of 5 bits (cols 0..14) + 1 edge bit/row (col 15 -> 2B) */
    for (int r = 0; r < 16; r++) {
        for (int cg = 0; cg < 3; cg++) {
            int p = r * 16 + cg * 5;
            g5[r * 3 + cg] = (uint8_t)((bp[p]<<4)|(bp[p+1]<<3)|(bp[p+2]<<2)|(bp[p+3]<<1)|bp[p+4]);
        }
    }
    /* Compress col 15 edge bits: either 0B if all0/all1 or 2B raw! */
    bool c0 = true, c1 = true;
    for (int r = 0; r < 16; r++) { if (bp[r * 16 + 15]) c0 = false; else c1 = false; }
    size_t edge5 = (c0 || c1) ? 0u : 2u;

    size_t c_g5 = 1u + edge5 + active_bucket_cost_ranked(g5, 48, 5);
    for (int i = 0; i < 48; i++) { sA[i] = CAN16_ID[g5[i]]; sB[i] = CAN16_MAJ[g5[i]]; }
    size_t c16 = active_bucket_cost_ranked(sA, 48, 4);
    size_t c16r = rank1_gf16_bytes(sA, 16, 3);
    size_t cm = bp_rank1_bytes(sB, 16, 3);
    size_t c_c16 = 1u + edge5 + (c16 < c16r ? c16 : c16r) + cm;
    size_t best5 = c_g5 < c_c16 ? c_g5 : c_c16;
    return (r1 < best5) ? r1 : best5;
}

static size_t gf8_3orb_native16_bp_cost(const uint8_t bp[256]) {
    uint8_t g3[80], o[80], p[80];
    for (int r = 0; r < 16; r++) {
        for (int cg = 0; cg < 5; cg++) {
            int q = r * 16 + cg * 3;
            g3[r * 5 + cg] = (uint8_t)((bp[q]<<2)|(bp[q+1]<<1)|bp[q+2]);
        }
    }
    bool c0 = true, c1 = true;
    for (int r = 0; r < 16; r++) { if (bp[r * 16 + 15]) c0 = false; else c1 = false; }
    size_t edge3 = (c0 || c1) ? 0u : 2u;
    size_t cg3 = 1u + edge3 + active_bucket_cost_ranked(g3, 80, 3);
    int uniq = 0, n2 = 0;
    for (int i = 0; i < 80; i++) { o[i] = ORB3_ID[g3[i]]; uniq |= (1 << o[i]); if (o[i]==2) n2++; p[i] = ORB3_POL[g3[i]]; }
    int k3 = popcnt32((uint32_t)uniq);
    size_t co = (k3 == 1) ? 1u : ((k3 == 2) ? 11u : 16u);
    size_t cp = bp_rank1_bytes(p, 16, 5);
    size_t cd = (size_t)((n2 + 7) / 8);
    size_t c3o = 1u + edge3 + co + cp + cd;
    return cg3 < c3o ? cg3 : c3o;
}

static void run_clip_16x16(const char *name, const uint8_t *plane, int W, int H) {
    int nx = W / 16, ny = H / 16;
    size_t raw = 0, logos_base = 0, with_gf32_3orb = 0;
    size_t raw_bp_base = 0, raw_bp_gf32 = 0, gray_bp_base = 0, gray_bp_gf32 = 0;
    uint8_t tile[256], gray_t[256], zz[256], bp[256];

    for (int ty = 0; ty < ny; ty++) {
        for (int tx = 0; tx < nx; tx++) {
            for (int r = 0; r < 16; r++)
                memcpy(tile + r * 16, plane + (ty * 16 + r) * W + tx * 16, 16);
            for (int i = 0; i < 256; i++) gray_t[i] = (uint8_t)(tile[i] ^ (tile[i] >> 1));
            raw += 256;

            /* Compare per-bitplane raw & gray */
            size_t t_r1 = 0, t_gf32 = 0, g_r1 = 0, g_gf32 = 0, m_gf32 = 0;
            size_t r_c = rice256_best(tile, zz);
            for (int b = 0; b < 8; b++) {
                for (int i = 0; i < 256; i++) bp[i] = (uint8_t)((tile[i] >> b) & 1u);
                size_t a = bp_rank1_bytes(bp, 16, 16), b5 = gf32_native16_bp_cost(bp), b3 = gf8_3orb_native16_bp_cost(bp);
                t_r1 += a; size_t bm = a < b5 ? a : b5; if (b3 < bm) bm = b3; t_gf32 += bm;

                for (int i = 0; i < 256; i++) bp[i] = (uint8_t)((gray_t[i] >> b) & 1u);
                a = bp_rank1_bytes(bp, 16, 16); b5 = gf32_native16_bp_cost(bp); b3 = gf8_3orb_native16_bp_cost(bp);
                g_r1 += a; bm = a < b5 ? a : b5; if (b3 < bm) bm = b3; g_gf32 += bm;

                for (int i = 0; i < 256; i++) bp[i] = (uint8_t)((zz[i] >> b) & 1u);
                a = bp_rank1_bytes(bp, 16, 16); b5 = gf32_native16_bp_cost(bp); b3 = gf8_3orb_native16_bp_cost(bp);
                bm = a < b5 ? a : b5; if (b3 < bm) bm = b3; m_gf32 += bm;
            }
            raw_bp_base += t_r1; raw_bp_gf32 += t_gf32;
            gray_bp_base += g_r1; gray_bp_gf32 += g_gf32;

            size_t q_raw = gf_quad_plane16_cost(tile);
            size_t q_gray = gf_quad_plane16_cost(gray_t);
            size_t q_med = gf_quad_plane16_cost(zz);
            size_t cur = r_c;
            if (q_raw < cur) cur = q_raw;
            if (q_gray < cur) cur = q_gray;
            if (q_med < cur) cur = q_med;
            logos_base += cur;

            /* Adding Ranked GF(32) Can16+Maj + GF(8) 3-Orb bitplane branch (with +1B tag overhead) */
            size_t nxt = cur;
            if (1u + t_gf32 < nxt) nxt = 1u + t_gf32;
            if (1u + g_gf32 < nxt) nxt = 1u + g_gf32;
            if (1u + m_gf32 < nxt) nxt = 1u + m_gf32;
            with_gf32_3orb += nxt;
        }
    }
    double rf = (double)raw;
    printf("[%s | Native 16x16]\n", name);
    printf("  Bitplanes(Raw) : R1-BP=%5.2f%% -> +GF32(Can16)+GF8(3Orb) Ranked = %5.2f%% (+%5.2f pts)\n",
           100.0*(1.0-raw_bp_base/rf), 100.0*(1.0-raw_bp_gf32/rf), 100.0*(raw_bp_base - raw_bp_gf32)/rf);
    printf("  Bitplanes(Gray): R1-BP=%5.2f%% -> +GF32(Can16)+GF8(3Orb) Ranked = %5.2f%% (+%5.2f pts)\n",
           100.0*(1.0-gray_bp_base/rf), 100.0*(1.0-gray_bp_gf32/rf), 100.0*(gray_bp_base - gray_bp_gf32)/rf);
    printf("  Full LOGOS Core(MED+Rice+QuadGF): %zu (%5.2f%%) -> +GF32_Can16+3Orb: %zu (%5.2f%%, saved %+zd B)\n",
           logos_base, 100.0*(1.0-logos_base/rf), with_gf32_3orb, 100.0*(1.0-with_gf32_3orb/rf),
           (ptrdiff_t)logos_base - (ptrdiff_t)with_gf32_3orb);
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
    for (int i = 0; i < 5; i++) {
        char path[512]; snprintf(path, sizeof(path), "%s/%s", base, clips[i].file);
        int W = 0, H = 0; uint8_t *y = load_y4m_plane0(path, &W, &H);
        run_clip_16x16(clips[i].name, y, W, H);
        fflush(stdout);
        free(y);
    }
    return 0;
}
