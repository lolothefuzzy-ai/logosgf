#include "diff_fold.h"
#include "logos_codec.h"
#include "logos_simd.h"
#include "bitstream.h"
#include "predictors.h"
#include <stdlib.h>
#include <string.h>

#define DF_BLOCK_SAMPLES 256u

static inline uint32_t zz32_enc(int32_t v) {
    return ((uint32_t)v << 1) ^ (uint32_t)(v >> 31);
}

static inline int32_t zz32_dec(uint32_t z) {
    return (int32_t)((z >> 1) ^ (uint32_t)(-(int32_t)(z & 1u)));
}

static inline uint32_t u32_bitwidth(uint32_t v) {
    if (v == 0u) return 0u;
    uint32_t w = 0u;
    while (v) { w++; v >>= 1; }
    return w;
}

static inline int32_t load_sample_i32(const uint8_t *p, int sample_bytes) {
    if (sample_bytes == 2) return (int32_t)(int16_t)logos_get_u16le(p);
    return (int32_t)logos_get_u32le(p);
}

static inline void store_sample_i32(uint8_t *p, int sample_bytes, int32_t v) {
    if (sample_bytes == 2) logos_put_u16le(p, (uint16_t)(int16_t)v);
    else                   logos_put_u32le(p, (uint32_t)v);
}

size_t logos_diff1d_compress_bp(
    const uint8_t *src, size_t n_samples, int sample_bytes,
    uint8_t *dst, size_t dst_cap
) {
    if (!src || !dst || n_samples == 0 || (sample_bytes != 2 && sample_bytes != 4)) return 0;
    if (dst_cap < 10u) return 0;

    dst[0] = 'D';
    dst[1] = 'F';
    dst[2] = (uint8_t)sample_bytes;
    dst[3] = 1u; /* version 1 */
    logos_put_u32le(dst + 4, (uint32_t)n_samples);

    logos_bw_t bw;
    logos_bw_init(&bw, dst + 8, dst_cap - 8u);

    int32_t  s_buf[DF_BLOCK_SAMPLES];
    uint32_t cand[4][DF_BLOCK_SAMPLES];

    for (size_t off = 0; off < n_samples; off += DF_BLOCK_SAMPLES) {
        size_t cnt = n_samples - off;
        if (cnt > DF_BLOCK_SAMPLES) cnt = DF_BLOCK_SAMPLES;
        for (size_t i = 0; i < cnt; i++) {
            s_buf[i] = load_sample_i32(src + (off + i) * (size_t)sample_bytes, sample_bytes);
        }

        uint32_t best_order = 0u;
        uint32_t best_bits  = 0xFFFFFFFFu;
        uint32_t best_bw    = 32u;

        for (uint32_t ord = 0u; ord <= 3u; ord++) {
            if (cnt <= (size_t)ord) continue;
            uint32_t max_z = 0u;
            for (size_t i = ord; i < cnt; i++) {
                int32_t d = 0;
                if (ord == 0u)      d = s_buf[i];
                else if (ord == 1u) d = (int32_t)((uint32_t)s_buf[i] - (uint32_t)s_buf[i - 1]);
                else if (ord == 2u) d = (int32_t)((uint32_t)s_buf[i] - 2u * (uint32_t)s_buf[i - 1] + (uint32_t)s_buf[i - 2]);
                else                d = (int32_t)((uint32_t)s_buf[i] - 3u * (uint32_t)s_buf[i - 1] + 3u * (uint32_t)s_buf[i - 2] - (uint32_t)s_buf[i - 3]);
                if (sample_bytes == 2) d = (int32_t)(int16_t)d;
                uint32_t z = zz32_enc(d);
                cand[ord][i] = z;
                if (z > max_z) max_z = z;
            }
            uint32_t bwidth = u32_bitwidth(max_z);
            uint32_t total_bits = 8u + ord * (uint32_t)(sample_bytes * 8) + (uint32_t)(cnt - ord) * bwidth;
            if (total_bits < best_bits) {
                best_bits  = total_bits;
                best_order = ord;
                best_bw    = bwidth;
            }
        }

        /* Block header: [order:2][bw:6] (max bw=32 fits in 6 bits: 0..32) */
        logos_bw_put(&bw, (best_order << 6) | (best_bw & 0x3Fu), 8);
        for (uint32_t i = 0; i < best_order; i++) {
            uint32_t raw_seed = (sample_bytes == 2) ? (uint32_t)(uint16_t)s_buf[i] : (uint32_t)s_buf[i];
            logos_bw_put(&bw, raw_seed, sample_bytes * 8);
        }
        if (best_bw > 0u) {
            for (size_t i = best_order; i < cnt; i++) {
                logos_bw_put(&bw, cand[best_order][i], (int)best_bw);
            }
        }
        if (bw.overflow) return 0;
    }

    size_t body_len = logos_bw_flush(&bw);
    return bw.overflow ? 0u : (8u + body_len);
}

size_t logos_diff1d_decompress_bp(
    const uint8_t *src, size_t src_len,
    uint8_t *dst, size_t dst_cap, int *sample_bytes_out
) {
    if (!src || !dst || src_len < 8u) return 0;
    if (src[0] != 'D' || src[1] != 'F' || src[3] != 1u) return 0;
    int sample_bytes = (int)src[2];
    if (sample_bytes != 2 && sample_bytes != 4) return 0;
    uint32_t n_samples = logos_get_u32le(src + 4);
    size_t raw_bytes = (size_t)n_samples * (size_t)sample_bytes;
    if (n_samples == 0 || raw_bytes > dst_cap) return 0;
    if (sample_bytes_out) *sample_bytes_out = sample_bytes;

    logos_br_t br;
    logos_br_init(&br, src + 8, src_len - 8u);

    int32_t s_buf[DF_BLOCK_SAMPLES];
    for (size_t off = 0; off < n_samples; off += DF_BLOCK_SAMPLES) {
        size_t cnt = n_samples - off;
        if (cnt > DF_BLOCK_SAMPLES) cnt = DF_BLOCK_SAMPLES;

        uint32_t hdr = logos_br_get(&br, 8);
        if (br.underflow) return 0;
        uint32_t ord    = (hdr >> 6) & 3u;
        uint32_t bwidth = hdr & 0x3Fu;
        if (bwidth > (uint32_t)(sample_bytes * 8) || cnt <= (size_t)ord) return 0;

        for (uint32_t i = 0; i < ord; i++) {
            uint32_t raw_seed = logos_br_get(&br, sample_bytes * 8);
            if (br.underflow) return 0;
            s_buf[i] = (sample_bytes == 2) ? (int32_t)(int16_t)raw_seed : (int32_t)raw_seed;
        }

        if (ord == 0u) {
            for (size_t i = 0; i < cnt; i++) {
                uint32_t z = bwidth ? logos_br_get(&br, (int)bwidth) : 0u;
                s_buf[i] = zz32_dec(z);
            }
        } else if (ord == 1u) {
            uint32_t p = (uint32_t)s_buf[0];
            for (size_t i = 1; i < cnt; i++) {
                uint32_t z = bwidth ? logos_br_get(&br, (int)bwidth) : 0u;
                p += (uint32_t)zz32_dec(z);
                s_buf[i] = (sample_bytes == 2) ? (int32_t)(int16_t)p : (int32_t)p;
            }
        } else if (ord == 2u) {
            uint32_t p  = (uint32_t)s_buf[1];
            uint32_t d1 = (uint32_t)s_buf[1] - (uint32_t)s_buf[0];
            for (size_t i = 2; i < cnt; i++) {
                uint32_t z = bwidth ? logos_br_get(&br, (int)bwidth) : 0u;
                d1 += (uint32_t)zz32_dec(z);
                p  += d1;
                s_buf[i] = (sample_bytes == 2) ? (int32_t)(int16_t)p : (int32_t)p;
            }
        } else {
            uint32_t d1_prev = (uint32_t)s_buf[1] - (uint32_t)s_buf[0];
            uint32_t d1      = (uint32_t)s_buf[2] - (uint32_t)s_buf[1];
            uint32_t d2      = d1 - d1_prev;
            uint32_t p       = (uint32_t)s_buf[2];
            for (size_t i = 3; i < cnt; i++) {
                uint32_t z = bwidth ? logos_br_get(&br, (int)bwidth) : 0u;
                d2 += (uint32_t)zz32_dec(z);
                d1 += d2;
                p  += d1;
                s_buf[i] = (sample_bytes == 2) ? (int32_t)(int16_t)p : (int32_t)p;
            }
        }
        if (br.underflow) return 0;

        for (size_t i = 0; i < cnt; i++) {
            store_sample_i32(dst + (off + i) * (size_t)sample_bytes, sample_bytes, s_buf[i]);
        }
    }
    return raw_bytes;
}

void logos_diff2d_mixed16_fwd(const uint8_t in[256], uint8_t out_zz[256]) {
    logos_simd_mixed16_fwd(in, out_zz);
}
void logos_diff2d_mixed16_inv(const uint8_t in_zz[256], uint8_t out[256]) {
    logos_simd_mixed16_inv(in_zz, out);
}
void logos_diff2d_mixed32_fwd(const uint8_t in[1024], uint8_t out_zz[1024]) {
    logos_simd_mixed32_fwd(in, out_zz);
}
void logos_diff2d_mixed32_inv(const uint8_t in_zz[1024], uint8_t out[1024]) {
    logos_simd_mixed32_inv(in_zz, out);
}

void logos_diff2d_laplacian16_fwd(const uint8_t in[256], uint8_t out_zz[256]) {
    /* Pass 1: even checkerboard (r + c) % 2 == 0 via causal MED/LEFT/TOP */
    for (int r = 0; r < 16; r++) {
        for (int c = 0; c < 16; c++) {
            if (((r + c) & 1) != 0) continue;
            uint8_t pr;
            if (r == 0 && c == 0) { out_zz[0] = in[0]; continue; }
            else if (r == 0) pr = in[c - 2];
            else if (c == 0) pr = (uint8_t)(((uint16_t)in[(r - 1) * 16 + 1] + in[(r - 2) * 16]) >> 1);
            else if (r == 1) pr = in[c - 1];
            else pr = (uint8_t)(((uint16_t)in[(r - 1) * 16 + (c - 1)] + in[(r - 1) * 16 + (c + 1 < 16 ? c + 1 : c - 1)]) >> 1);
            out_zz[r * 16 + c] = logos_zz8_enc((uint8_t)(in[r * 16 + c] - pr));
        }
    }
    /* Pass 2: odd checkerboard (r + c) % 2 == 1 predicted from 4-neighbor average of known even cells */
    for (int r = 0; r < 16; r++) {
        for (int c = 0; c < 16; c++) {
            if (((r + c) & 1) == 0) continue;
            uint16_t sum = 0, cnt = 0;
            if (c > 0)  { sum += in[r * 16 + c - 1]; cnt++; }
            if (c < 15) { sum += in[r * 16 + c + 1]; cnt++; }
            if (r > 0)  { sum += in[(r - 1) * 16 + c]; cnt++; }
            if (r < 15) { sum += in[(r + 1) * 16 + c]; cnt++; }
            uint8_t pr = (uint8_t)(sum / cnt);
            out_zz[r * 16 + c] = logos_zz8_enc((uint8_t)(in[r * 16 + c] - pr));
        }
    }
}

void logos_diff2d_laplacian16_inv(const uint8_t in_zz[256], uint8_t out[256]) {
    for (int r = 0; r < 16; r++) {
        for (int c = 0; c < 16; c++) {
            if (((r + c) & 1) != 0) continue;
            if (r == 0 && c == 0) { out[0] = in_zz[0]; continue; }
            uint8_t pr;
            if (r == 0) pr = out[c - 2];
            else if (c == 0) pr = (uint8_t)(((uint16_t)out[(r - 1) * 16 + 1] + out[(r - 2) * 16]) >> 1);
            else if (r == 1) pr = out[c - 1];
            else pr = (uint8_t)(((uint16_t)out[(r - 1) * 16 + (c - 1)] + out[(r - 1) * 16 + (c + 1 < 16 ? c + 1 : c - 1)]) >> 1);
            out[r * 16 + c] = (uint8_t)(pr + logos_zz8_dec(in_zz[r * 16 + c]));
        }
    }
    for (int r = 0; r < 16; r++) {
        for (int c = 0; c < 16; c++) {
            if (((r + c) & 1) == 0) continue;
            uint16_t sum = 0, cnt = 0;
            if (c > 0)  { sum += out[r * 16 + c - 1]; cnt++; }
            if (c < 15) { sum += out[r * 16 + c + 1]; cnt++; }
            if (r > 0)  { sum += out[(r - 1) * 16 + c]; cnt++; }
            if (r < 15) { sum += out[(r + 1) * 16 + c]; cnt++; }
            uint8_t pr = (uint8_t)(sum / cnt);
            out[r * 16 + c] = (uint8_t)(pr + logos_zz8_dec(in_zz[r * 16 + c]));
        }
    }
}
