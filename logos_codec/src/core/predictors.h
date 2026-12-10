#ifndef LOGOS_CORE_PREDICTORS_H
#define LOGOS_CORE_PREDICTORS_H

#include <stdint.h>
#include <stddef.h>

/* ============================================================================
 * LOGOS Spatial Predictors, ZigZag Mapping & 2-Bit Adaptive Color Transforms
 * ============================================================================ */

static inline int logos_clampi(int v, int lo, int hi) {
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

static inline int logos_iabs(int v) {
    return (v < 0) ? -v : v;
}

/* Reversible signed-diff -> unsigned ZigZag byte (0, -1->1, +1->2, -2->3, ..., -128->255) */
static inline uint8_t logos_zz8_enc(uint8_t diff) {
    int8_t d = (int8_t)diff;
    return (uint8_t)(((uint8_t)d << 1) ^ (uint8_t)(d >> 7));
}

static inline uint8_t logos_zz8_dec(uint8_t z) {
    return (uint8_t)((z >> 1) ^ (uint8_t)(-(int8_t)(z & 1u)));
}

/* LOCO-I Median Edge Detector (MED) */
static inline uint8_t logos_med_p(uint8_t L, uint8_t T, uint8_t TL) {
    uint8_t mx = (L > T) ? L : T;
    uint8_t mn = (L < T) ? L : T;
    if (TL >= mx) return mn;
    if (TL <= mn) return mx;
    return (uint8_t)(L + T - TL);
}

/* Encode/Decode an N x N 2D tile into/from ZigZag MED residuals */
static inline void logos_med_encode_tile(const uint8_t *src, uint8_t *res_out, int N) {
    for (int r = 0; r < N; r++) {
        const uint8_t *row = src + r * N;
        uint8_t *out = res_out + r * N;
        for (int c = 0; c < N; c++) {
            uint8_t pred;
            if (r == 0 && c == 0) pred = 0u;
            else if (r == 0)      pred = row[c - 1];
            else if (c == 0)      pred = src[(r - 1) * N];
            else                  pred = logos_med_p(row[c - 1], src[(r - 1) * N + c], src[(r - 1) * N + c - 1]);
            out[c] = logos_zz8_enc((uint8_t)(row[c] - pred));
        }
    }
}

static inline void logos_med_decode_tile(const uint8_t *res_in, uint8_t *dst, int N) {
    for (int r = 0; r < N; r++) {
        const uint8_t *in = res_in + r * N;
        uint8_t *row = dst + r * N;
        for (int c = 0; c < N; c++) {
            uint8_t pred;
            if (r == 0 && c == 0) pred = 0u;
            else if (r == 0)      pred = row[c - 1];
            else if (c == 0)      pred = dst[(r - 1) * N];
            else                  pred = logos_med_p(row[c - 1], dst[(r - 1) * N + c], dst[(r - 1) * N + c - 1]);
            row[c] = (uint8_t)(pred + logos_zz8_dec(in[c]));
        }
    }
}

/* ---- Reversible 2-Bit Per-Tile Best-CT Residual Decorrelation ----
 *   ct == 0 (G-anchor): (eR - eG, eG,      eB - eG)
 *   ct == 1 (R-anchor): (eR,      eG - eR, eB - eR)
 *   ct == 2 (B-anchor): (eR - eB, eG - eB, eB     )
 *   ct == 3 (None)    : (eR,      eG,      eB     ) */
typedef enum {
    LOGOS_CT_GREEN = 0,
    LOGOS_CT_RED   = 1,
    LOGOS_CT_BLUE  = 2,
    LOGOS_CT_NONE  = 3
} logos_ct_mode_t;

static inline void logos_ct_fwd(uint8_t ct, uint8_t r, uint8_t g, uint8_t b,
                                uint8_t *c0, uint8_t *c1, uint8_t *c2) {
    switch (ct & 3u) {
        case LOGOS_CT_GREEN: *c0 = (uint8_t)(r - g); *c1 = g; *c2 = (uint8_t)(b - g); break;
        case LOGOS_CT_RED:   *c0 = r; *c1 = (uint8_t)(g - r); *c2 = (uint8_t)(b - r); break;
        case LOGOS_CT_BLUE:  *c0 = (uint8_t)(r - b); *c1 = (uint8_t)(g - b); *c2 = b; break;
        default:             *c0 = r; *c1 = g; *c2 = b; break;
    }
}

static inline void logos_ct_inv(uint8_t ct, uint8_t c0, uint8_t c1, uint8_t c2,
                                uint8_t *r, uint8_t *g, uint8_t *b) {
    switch (ct & 3u) {
        case LOGOS_CT_GREEN: *g = c1; *r = (uint8_t)(c0 + c1); *b = (uint8_t)(c2 + c1); break;
        case LOGOS_CT_RED:   *r = c0; *g = (uint8_t)(c1 + c0); *b = (uint8_t)(c2 + c0); break;
        case LOGOS_CT_BLUE:  *b = c2; *r = (uint8_t)(c0 + c2); *g = (uint8_t)(c1 + c2); break;
        default:             *r = c0; *g = c1; *b = c2; break;
    }
}

/* ---- Raw-Branch Gray-Code Conditioning (0 B LUT, SWAR 8-Byte Parallel) ----
 * Strictly for raw bitplane / GF_RAW (0xD1) folding — NEVER apply before arithmetic MED! */
static inline uint8_t logos_gray8_enc(uint8_t x) {
    return (uint8_t)(x ^ (x >> 1));
}

static inline uint8_t logos_gray8_dec(uint8_t g) {
    g ^= (uint8_t)(g >> 4);
    g ^= (uint8_t)(g >> 2);
    return (uint8_t)(g ^ (g >> 1));
}

static inline uint64_t logos_gray8_swar64_enc(uint64_t x) {
    return x ^ ((x >> 1) & 0x7F7F7F7F7F7F7F7FULL);
}

static inline uint64_t logos_gray8_swar64_dec(uint64_t g) {
    g ^= (g >> 4) & 0x0F0F0F0F0F0F0F0FULL;
    g ^= (g >> 2) & 0x3F3F3F3F3F3F3F3FULL;
    return g ^ ((g >> 1) & 0x7F7F7F7F7F7F7F7FULL);
}

/* ---- Higher-Order 1D & Column Ramp Predictors (Delta2 / Delta3, 0 B LUT) ----
 *   ho_id == 0: 1D Delta2  (x[i] - 2*x[i-1] + x[i-2])
 *   ho_id == 1: 1D Delta3  (x[i] - 3*x[i-1] + 3*x[i-2] - x[i-3])
 *   ho_id == 2: Col Delta2 (x[r,c] - 2*x[r-1,c] + x[r-2,c], ideal for STRIDE16 counters)
 *   ho_id == 3: Col Delta3 (x[r,c] - 3*x[r-1,c] + 3*x[r-2,c] - x[r-3,c]) */
static inline void logos_ho_pred16_fwd(const uint8_t in[256], uint8_t ho_id, uint8_t out[256]) {
    out[0] = in[0];
    if ((ho_id & 3u) == 0u) {
        out[1] = logos_zz8_enc((uint8_t)(in[1] - in[0]));
        for (int i = 2; i < 256; i++) {
            uint8_t pred = (uint8_t)(2u * (uint32_t)in[i - 1] - (uint32_t)in[i - 2]);
            out[i] = logos_zz8_enc((uint8_t)(in[i] - pred));
        }
    } else if ((ho_id & 3u) == 1u) {
        out[1] = logos_zz8_enc((uint8_t)(in[1] - in[0]));
        out[2] = logos_zz8_enc((uint8_t)(in[2] - (uint8_t)(2u * (uint32_t)in[1] - (uint32_t)in[0])));
        for (int i = 3; i < 256; i++) {
            uint8_t pred = (uint8_t)(3u * (uint32_t)in[i - 1] - 3u * (uint32_t)in[i - 2] + (uint32_t)in[i - 3]);
            out[i] = logos_zz8_enc((uint8_t)(in[i] - pred));
        }
    } else if ((ho_id & 3u) == 2u) {
        for (int c = 1; c < 16; c++) out[c] = logos_zz8_enc((uint8_t)(in[c] - in[c - 1]));
        for (int c = 0; c < 16; c++) out[16 + c] = logos_zz8_enc((uint8_t)(in[16 + c] - in[c]));
        for (int r = 2; r < 16; r++) {
            for (int c = 0; c < 16; c++) {
                uint8_t pred = (uint8_t)(2u * (uint32_t)in[(r - 1) * 16 + c] - (uint32_t)in[(r - 2) * 16 + c]);
                out[r * 16 + c] = logos_zz8_enc((uint8_t)(in[r * 16 + c] - pred));
            }
        }
    } else {
        for (int c = 1; c < 16; c++) out[c] = logos_zz8_enc((uint8_t)(in[c] - in[c - 1]));
        for (int c = 0; c < 16; c++) out[16 + c] = logos_zz8_enc((uint8_t)(in[16 + c] - in[c]));
        for (int c = 0; c < 16; c++) {
            uint8_t pred = (uint8_t)(2u * (uint32_t)in[16 + c] - (uint32_t)in[c]);
            out[32 + c] = logos_zz8_enc((uint8_t)(in[32 + c] - pred));
        }
        for (int r = 3; r < 16; r++) {
            for (int c = 0; c < 16; c++) {
                uint8_t pred = (uint8_t)(3u * (uint32_t)in[(r - 1) * 16 + c]
                                       - 3u * (uint32_t)in[(r - 2) * 16 + c]
                                       +      (uint32_t)in[(r - 3) * 16 + c]);
                out[r * 16 + c] = logos_zz8_enc((uint8_t)(in[r * 16 + c] - pred));
            }
        }
    }
}

static inline void logos_ho_pred16_inv(const uint8_t in[256], uint8_t ho_id, uint8_t out[256]) {
    out[0] = in[0];
    if ((ho_id & 3u) == 0u) {
        out[1] = (uint8_t)(out[0] + logos_zz8_dec(in[1]));
        for (int i = 2; i < 256; i++) {
            uint8_t pred = (uint8_t)(2u * (uint32_t)out[i - 1] - (uint32_t)out[i - 2]);
            out[i] = (uint8_t)(pred + logos_zz8_dec(in[i]));
        }
    } else if ((ho_id & 3u) == 1u) {
        out[1] = (uint8_t)(out[0] + logos_zz8_dec(in[1]));
        out[2] = (uint8_t)((uint8_t)(2u * (uint32_t)out[1] - (uint32_t)out[0]) + logos_zz8_dec(in[2]));
        for (int i = 3; i < 256; i++) {
            uint8_t pred = (uint8_t)(3u * (uint32_t)out[i - 1] - 3u * (uint32_t)out[i - 2] + (uint32_t)out[i - 3]);
            out[i] = (uint8_t)(pred + logos_zz8_dec(in[i]));
        }
    } else if ((ho_id & 3u) == 2u) {
        for (int c = 1; c < 16; c++) out[c] = (uint8_t)(out[c - 1] + logos_zz8_dec(in[c]));
        for (int c = 0; c < 16; c++) out[16 + c] = (uint8_t)(out[c] + logos_zz8_dec(in[16 + c]));
        for (int r = 2; r < 16; r++) {
            for (int c = 0; c < 16; c++) {
                uint8_t pred = (uint8_t)(2u * (uint32_t)out[(r - 1) * 16 + c] - (uint32_t)out[(r - 2) * 16 + c]);
                out[r * 16 + c] = (uint8_t)(pred + logos_zz8_dec(in[r * 16 + c]));
            }
        }
    } else {
        for (int c = 1; c < 16; c++) out[c] = (uint8_t)(out[c - 1] + logos_zz8_dec(in[c]));
        for (int c = 0; c < 16; c++) out[16 + c] = (uint8_t)(out[c] + logos_zz8_dec(in[16 + c]));
        for (int c = 0; c < 16; c++) {
            uint8_t pred = (uint8_t)(2u * (uint32_t)out[16 + c] - (uint32_t)out[c]);
            out[32 + c] = (uint8_t)(pred + logos_zz8_dec(in[32 + c]));
        }
        for (int r = 3; r < 16; r++) {
            for (int c = 0; c < 16; c++) {
                uint8_t pred = (uint8_t)(3u * (uint32_t)out[(r - 1) * 16 + c]
                                       - 3u * (uint32_t)out[(r - 2) * 16 + c]
                                       +      (uint32_t)out[(r - 3) * 16 + c]);
                out[r * 16 + c] = (uint8_t)(pred + logos_zz8_dec(in[r * 16 + c]));
            }
        }
    }
}

#endif /* LOGOS_CORE_PREDICTORS_H */
