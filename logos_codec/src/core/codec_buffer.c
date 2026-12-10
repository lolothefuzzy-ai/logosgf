#include "logos_codec.h"
#include "bitstream.h"
#include "gf_math.h"
#include "predictors.h"
#include "tile_fold.h"
#include <stdlib.h>
#include <string.h>

/* ============================================================================
 * 1. 2D PLANE COMPRESS / DECOMPRESS (ARBITRARY W x H, EDGE REPLICATE-PADDED)
 *    Header (12 bytes): [0..1: "GH"][2: ver=1][3: layout=1][4..7: W][8..11: H]
 * ============================================================================ */

size_t logos_compress_plane(
    const uint8_t *src, int width, int height, int stride,
    const logos_codec_cfg_t *cfg_in,
    uint8_t *dst, size_t dst_cap,
    logos_buffer_stats_t *stats_out
) {
    logos_codec_init();
    if (!src || !dst || width <= 0 || height <= 0 || stride < width || dst_cap < 16u) return 0;
    logos_codec_cfg_t cfg = cfg_in ? *cfg_in : logos_profile_cfg(LOGOS_PROFILE_MAX_RATIO_UI, 1);

    int mw = (width + 15) / 16, mh = (height + 15) / 16;
    size_t n_tiles = (size_t)mw * (size_t)mh;
    uint8_t *tiles = (uint8_t *)malloc(n_tiles * 256u);
    if (!tiles) return 0;

    for (int ty = 0; ty < mh; ty++) {
        for (int tx = 0; tx < mw; tx++) {
            uint8_t *td = tiles + ((size_t)ty * (size_t)mw + (size_t)tx) * 256u;
            for (int r = 0; r < 16; r++) {
                int sy = (ty * 16 + r < height) ? (ty * 16 + r) : (height - 1);
                const uint8_t *row = src + (size_t)sy * (size_t)stride;
                int x0 = tx * 16;
                if (x0 + 16 <= width) {
                    memcpy(td + r * 16, row + x0, 16);
                } else {
                    for (int c = 0; c < 16; c++) {
                        td[r * 16 + c] = row[(x0 + c < width) ? (x0 + c) : (width - 1)];
                    }
                }
            }
        }
    }

    dst[0] = 'G'; dst[1] = 'H'; dst[2] = 1u; dst[3] = (uint8_t)LOGOS_LAYOUT_2D_PLANE;
    logos_put_u32le(dst + 4, (uint32_t)width);
    logos_put_u32le(dst + 8, (uint32_t)height);

    logos_buffer_stats_t st;
    memset(&st, 0, sizeof(st));
    st.raw_bytes     = (uint64_t)width * (uint64_t)height;
    st.total_tiles   = n_tiles;
    st.chosen_layout = (uint8_t)LOGOS_LAYOUT_2D_PLANE;

    /* 2D planes disable 1D/column Delta2 ramps (preserving sharp 2D MED step edges) */
    size_t body = logos_compress_tiles16_stream_ex(tiles, n_tiles, &cfg, false, dst + 12, dst_cap - 12u, &st);
    free(tiles);
    if (body == 0) return 0;
    st.comp_bytes = 12u + body;
    if (stats_out) *stats_out = st;
    return 12u + body;
}

size_t logos_decompress_plane(
    const uint8_t *src, size_t src_len,
    uint8_t *dst, int width, int height, int stride
) {
    logos_codec_init();
    if (!src || !dst || src_len < 12u || src[0] != 'G' || src[1] != 'H' || src[2] != 1u) return 0;
    int W = (int)logos_get_u32le(src + 4), H = (int)logos_get_u32le(src + 8);
    if (W != width || H != height || W <= 0 || H <= 0 || stride < W) return 0;

    int mw = (W + 15) / 16, mh = (H + 15) / 16;
    size_t n_tiles = (size_t)mw * (size_t)mh;
    uint8_t *tiles = (uint8_t *)malloc(n_tiles * 256u);
    if (!tiles) return 0;

    if (!logos_decompress_tiles16_stream(src + 12, src_len - 12u, tiles, n_tiles)) {
        free(tiles);
        return 0;
    }

    for (int ty = 0; ty < mh; ty++) {
        int rmax = (ty * 16 + 16 <= H) ? 16 : (H - ty * 16);
        for (int tx = 0; tx < mw; tx++) {
            int cmax = (tx * 16 + 16 <= W) ? 16 : (W - tx * 16);
            const uint8_t *ts = tiles + ((size_t)ty * (size_t)mw + (size_t)tx) * 256u;
            for (int r = 0; r < rmax; r++) {
                memcpy(dst + (size_t)(ty * 16 + r) * (size_t)stride + (size_t)(tx * 16), ts + r * 16, (size_t)cmax);
            }
        }
    }
    free(tiles);
    return (size_t)W * (size_t)H;
}

/* ============================================================================
 * 2. ZERO-DECODER-LUT LZ-LITE ENGINE (16 KB Enc Hash, 0 B Dec RAM)
 *    Token byte: [lit_len_hi4 : match_len_minus_4_lo4] + ext lengths + 2B offset
 * ============================================================================ */

#define LZ_HTAB_BITS 12
#define LZ_HTAB_SIZE (1u << LZ_HTAB_BITS) /* 4096 x 4B = 16 KB L1D encoder table */

static inline uint32_t lz_hash4(const uint8_t *p) {
    return (logos_get_u32le(p) * 2654435761u) >> (32 - LZ_HTAB_BITS);
}

static size_t lz_lite_compress(const uint8_t *src, size_t src_len, uint8_t *dst, size_t dst_cap) {
    if (src_len == 0) return 0;
    uint32_t *htab = (uint32_t *)malloc(LZ_HTAB_SIZE * sizeof(uint32_t));
    if (!htab) return 0;
    memset(htab, 0xFF, LZ_HTAB_SIZE * sizeof(uint32_t));

    size_t ip = 0, anchor = 0, op = 0;
    size_t match_limit = (src_len >= 12u) ? (src_len - 8u) : 0u;
    size_t mflimit     = (src_len >= 12u) ? (src_len - 12u) : 0u;

    if (src_len >= 16u) {
        htab[lz_hash4(src)] = 0u;
        ip = 1u;
        while (ip <= mflimit) {
            uint32_t h = lz_hash4(src + ip);
            uint32_t ref = htab[h];
            htab[h] = (uint32_t)ip;

            if (ref == 0xFFFFFFFFu || (ip - (size_t)ref) > 65535u || (ip <= (size_t)ref) ||
                logos_get_u32le(src + ref) != logos_get_u32le(src + ip)) {
                /* Adaptive step acceleration on incompressible stretches */
                ip += 1u + ((ip - anchor) >> 6);
                continue;
            }

            /* Extend match backward if possible */
            while (ip > anchor && ref > 0u && src[ip - 1u] == src[ref - 1u]) {
                ip--;
                ref--;
            }

            size_t lit_len = ip - anchor;
            size_t mlen = 4u;
            while (ip + mlen < match_limit && src[ref + mlen] == src[ip + mlen]) mlen++;

            uint16_t offset = (uint16_t)(ip - (size_t)ref);
            size_t max_seq = 3u + lit_len + (lit_len / 255u) + (mlen / 255u) + 8u;
            if (op + max_seq > dst_cap) { free(htab); return 0; }

            size_t tok_pos = op++;
            uint8_t tok = (uint8_t)(((lit_len < 15u) ? lit_len : 15u) << 4);
            if (lit_len >= 15u) {
                size_t rem = lit_len - 15u;
                while (rem >= 255u) { dst[op++] = 255u; rem -= 255u; }
                dst[op++] = (uint8_t)rem;
            }
            if (lit_len > 0u) {
                memcpy(dst + op, src + anchor, lit_len);
                op += lit_len;
            }

            logos_put_u16le(dst + op, offset);
            op += 2u;

            size_t ml_code = mlen - 4u;
            if (ml_code >= 15u) {
                tok |= 15u;
                size_t rem = ml_code - 15u;
                while (rem >= 255u) { dst[op++] = 255u; rem -= 255u; }
                dst[op++] = (uint8_t)rem;
            } else {
                tok |= (uint8_t)ml_code;
            }
            dst[tok_pos] = tok;

            ip += mlen;
            anchor = ip;
            if (ip <= mflimit) {
                htab[lz_hash4(src + ip - 2u)] = (uint32_t)(ip - 2u);
            }
        }
    }

    /* Emit trailing literals */
    size_t last_lit = src_len - anchor;
    if (op + 2u + last_lit + (last_lit / 255u) > dst_cap) { free(htab); return 0; }
    dst[op++] = (uint8_t)(((last_lit < 15u) ? last_lit : 15u) << 4);
    if (last_lit >= 15u) {
        size_t rem = last_lit - 15u;
        while (rem >= 255u) { dst[op++] = 255u; rem -= 255u; }
        dst[op++] = (uint8_t)rem;
    }
    if (last_lit > 0u) {
        memcpy(dst + op, src + anchor, last_lit);
        op += last_lit;
    }

    free(htab);
    return op;
}

static bool lz_lite_decompress(const uint8_t *src, size_t src_len, uint8_t *dst, size_t dst_len) {
    size_t sp = 0, op = 0;
    while (sp < src_len) {
        uint8_t tok = src[sp++];
        size_t lit_len = (size_t)(tok >> 4);
        if (lit_len == 15u) {
            uint8_t s;
            do {
                if (sp >= src_len) return false;
                s = src[sp++];
                if (lit_len > dst_len - s) return false;
                lit_len += s;
            } while (s == 255u);
        }
        if (lit_len > src_len - sp || lit_len > dst_len - op) return false;
        if (lit_len > 0u) {
            memcpy(dst + op, src + sp, lit_len);
            sp += lit_len;
            op += lit_len;
        }
        if (op == dst_len) return (sp == src_len);

        if (sp + 2u > src_len) return false;
        uint16_t offset = logos_get_u16le(src + sp);
        sp += 2u;
        if (offset == 0u || (size_t)offset > op) return false;

        size_t mlen = (size_t)(tok & 0x0Fu);
        if (mlen == 15u) {
            uint8_t s;
            do {
                if (sp >= src_len) return false;
                s = src[sp++];
                if (mlen > dst_len - s) return false;
                mlen += s;
            } while (s == 255u);
        }
        mlen += 4u;
        if (mlen > dst_len - op) return false;

        size_t ref = op - (size_t)offset;
        if ((size_t)offset >= mlen) {
            memcpy(dst + op, dst + ref, mlen);
            op += mlen;
        } else {
            for (size_t i = 0; i < mlen; i++) dst[op + i] = dst[ref + i];
            op += mlen;
        }
    }
    return (op == dst_len);
}

/* ============================================================================
 * 3. 1D / STRUCTURED BUFFER COMPRESS & DECOMPRESS (AUTO LAYOUT + LZ_LITE ROUTER)
 *    Header (12 bytes): [0..1: "GB"][2: ver=1][3: chosen_layout][4..11: len u64le]
 * ============================================================================ */

static logos_layout_t auto_detect_1d_layout(const uint8_t *src, size_t len) {
    size_t probe = (len < 4096u) ? len : 4096u;
    if (probe < 64u) return LOGOS_LAYOUT_1D_LINEAR;

    uint64_t e1 = 0, e2 = 0, e4 = 0, e16 = 0;
    for (size_t i = 16; i < probe; i++) {
        e1  += logos_zz8_enc((uint8_t)(src[i] - src[i - 1]));
        e2  += logos_zz8_enc((uint8_t)(src[i] - src[i - 2]));
        e4  += logos_zz8_enc((uint8_t)(src[i] - src[i - 4]));
        e16 += logos_zz8_enc((uint8_t)(src[i] - src[i - 16]));
    }
    uint64_t best_e = e1;
    logos_layout_t best_l = LOGOS_LAYOUT_1D_LINEAR;
    if (e2  * 100ULL < best_e * 92ULL) { best_e = e2;  best_l = LOGOS_LAYOUT_STRIDE2; }
    if (e4  * 100ULL < best_e * 92ULL) { best_e = e4;  best_l = LOGOS_LAYOUT_STRIDE4; }
    if (e16 * 100ULL < best_e * 90ULL) { best_e = e16; best_l = LOGOS_LAYOUT_STRIDE16; }

    /* Fast 512-slot stack 4-byte match probe for UTF-8 text / source code / JSON */
    uint16_t mini_h[512];
    memset(mini_h, 0xFF, sizeof(mini_h));
    size_t matched_bytes = 0;
    size_t pi = 0;
    while (pi + 8u <= probe) {
        uint32_t h = (logos_get_u32le(src + pi) * 2654435761u) >> 23;
        uint16_t r = mini_h[h];
        mini_h[h] = (uint16_t)pi;
        if (r != 0xFFFFu && logos_get_u32le(src + r) == logos_get_u32le(src + pi)) {
            size_t ml = 4u;
            while (pi + ml < probe && src[r + ml] == src[pi + ml]) ml++;
            matched_bytes += ml;
            pi += ml;
        } else {
            pi++;
        }
    }
    /* Switch to LZ_LITE when repeated token coverage >= 18% and stream isn't strongly stride-structured */
    if (matched_bytes * 100u >= probe * 18u && best_e >= (uint64_t)(probe - 16u) * 14ULL) {
        return LOGOS_LAYOUT_LZ_LITE;
    }
    return best_l;
}

static void buffer_to_tiles16(const uint8_t *src, size_t len, int S, uint8_t *tiles, size_t n_tiles) {
    memset(tiles, 0, n_tiles * 256u);
    if (S <= 1 || S == 16) {
        memcpy(tiles, src, len);
        return;
    }
    size_t full_elems = len / (size_t)S;
    size_t rem        = len % (size_t)S;
    for (int lane = 0; lane < S; lane++) {
        uint8_t *ldst = tiles + (size_t)lane * full_elems;
        for (size_t i = 0; i < full_elems; i++) ldst[i] = src[i * (size_t)S + (size_t)lane];
    }
    if (rem > 0) memcpy(tiles + full_elems * (size_t)S, src + full_elems * (size_t)S, rem);
}

static void tiles16_to_buffer(const uint8_t *tiles, size_t len, int S, uint8_t *dst) {
    if (S <= 1 || S == 16) {
        memcpy(dst, tiles, len);
        return;
    }
    size_t full_elems = len / (size_t)S;
    size_t rem        = len % (size_t)S;
    for (int lane = 0; lane < S; lane++) {
        const uint8_t *lsrc = tiles + (size_t)lane * full_elems;
        for (size_t i = 0; i < full_elems; i++) dst[i * (size_t)S + (size_t)lane] = lsrc[i];
    }
    if (rem > 0) memcpy(dst + full_elems * (size_t)S, tiles + full_elems * (size_t)S, rem);
}

size_t logos_compress_buffer(
    const uint8_t *src, size_t len,
    logos_layout_t layout,
    const logos_codec_cfg_t *cfg_in,
    uint8_t *dst, size_t dst_cap,
    logos_buffer_stats_t *stats_out
) {
    logos_codec_init();
    if (!src || !dst || len == 0 || dst_cap < 16u) return 0;
    logos_codec_cfg_t cfg = cfg_in ? *cfg_in : logos_profile_cfg(LOGOS_PROFILE_STRUCTURED_DATA, 1);

    logos_layout_t chosen = (layout == LOGOS_LAYOUT_AUTO) ? auto_detect_1d_layout(src, len) : layout;

    logos_buffer_stats_t st;
    memset(&st, 0, sizeof(st));
    st.raw_bytes     = (uint64_t)len;
    st.total_tiles   = (len + 255u) / 256u;
    st.chosen_layout = (uint8_t)chosen;

    if (chosen == LOGOS_LAYOUT_LZ_LITE) {
        size_t lz_body = lz_lite_compress(src, len, dst + 12, dst_cap - 12u);
        if (lz_body > 0 && lz_body <= len) {
            dst[0] = 'G'; dst[1] = 'B'; dst[2] = 1u; dst[3] = (uint8_t)LOGOS_LAYOUT_LZ_LITE;
            logos_put_u64le(dst + 4, (uint64_t)len);
            st.comp_bytes = 12u + lz_body;
            if (stats_out) *stats_out = st;
            return 12u + lz_body;
        }
        /* Graceful fallback to RAW_SHIELD-protected 1D tile stream if LZ expands */
        chosen = LOGOS_LAYOUT_1D_LINEAR;
        st.chosen_layout = (uint8_t)chosen;
    }

    int S = (chosen == LOGOS_LAYOUT_STRIDE2)  ? 2 :
            (chosen == LOGOS_LAYOUT_STRIDE4)  ? 4 :
            (chosen == LOGOS_LAYOUT_STRIDE16) ? 16 : 1;

    size_t n_tiles = (len + 255u) / 256u;
    uint8_t *tiles = (uint8_t *)malloc(n_tiles * 256u);
    if (!tiles) return 0;
    buffer_to_tiles16(src, len, S, tiles, n_tiles);

    dst[0] = 'G'; dst[1] = 'B'; dst[2] = 1u; dst[3] = (uint8_t)chosen;
    logos_put_u64le(dst + 4, (uint64_t)len);

    size_t body = logos_compress_tiles16_stream_ex(tiles, n_tiles, &cfg, true, dst + 12, dst_cap - 12u, &st);
    free(tiles);
    if (body == 0) return 0;
    st.comp_bytes = 12u + body;
    if (stats_out) *stats_out = st;
    return 12u + body;
}

size_t logos_decompress_buffer(
    const uint8_t *src, size_t src_len,
    uint8_t *dst, size_t dst_cap
) {
    logos_codec_init();
    if (!src || !dst || src_len < 12u || src[0] != 'G' || src[1] != 'B' || src[2] != 1u) return 0;
    logos_layout_t chosen = (logos_layout_t)src[3];
    uint64_t len64 = logos_get_u64le(src + 4);
    if (len64 == 0ULL || len64 > (uint64_t)dst_cap) return 0;
    size_t len = (size_t)len64;

    if (chosen == LOGOS_LAYOUT_LZ_LITE) {
        return lz_lite_decompress(src + 12, src_len - 12u, dst, len) ? len : 0u;
    }

    int S = (chosen == LOGOS_LAYOUT_STRIDE2)  ? 2 :
            (chosen == LOGOS_LAYOUT_STRIDE4)  ? 4 :
            (chosen == LOGOS_LAYOUT_STRIDE16) ? 16 : 1;

    size_t n_tiles = (len + 255u) / 256u;
    uint8_t *tiles = (uint8_t *)malloc(n_tiles * 256u);
    if (!tiles) return 0;

    if (!logos_decompress_tiles16_stream(src + 12, src_len - 12u, tiles, n_tiles)) {
        free(tiles);
        return 0;
    }
    tiles16_to_buffer(tiles, len, S, dst);
    free(tiles);
    return len;
}

/* ============================================================================
 * 4. DEDICATED LOSSLESS STEREO / MONO PCM16 AUDIO CODER
 *    Reversible Mid/Side Lifting + Adaptive Order-1 / Delta2 / Delta3 + CLZ Rice
 *    Header (12 bytes): [0..1: "GA"][2: ver=2][3: channels][4..11: num_frames u64le]
 * ============================================================================ */

#define PCM_BLK_SAMPLES 256

static inline int32_t floor_half_i32(int32_t x) {
    return (x >= 0) ? (x / 2) : ((x - 1) / 2);
}

static inline uint32_t zz32_enc(int32_t e) {
    uint32_t u = (uint32_t)e;
    return (u << 1) ^ (0u - (u >> 31));
}

static inline int32_t zz32_dec(uint32_t z) {
    return (int32_t)((z >> 1) ^ (0u - (z & 1u)));
}

static inline int32_t pcm_pred_eval(int ord, size_t g_idx, int32_t h1, int32_t h2, int32_t h3) {
    if (g_idx == 0u) return 0;
    if (ord == 1 || g_idx == 1u) return h1;
    if (ord == 2 || g_idx == 2u) return 2 * h1 - h2;
    return 3 * h1 - 3 * h2 + h3; /* Delta3 */
}

size_t logos_compress_pcm16(
    const int16_t *samples, size_t num_frames, int channels,
    uint8_t *dst, size_t dst_cap
) {
    if (!samples || !dst || num_frames == 0 || (channels != 1 && channels != 2) || dst_cap < 16u) return 0;

    dst[0] = 'G'; dst[1] = 'A'; dst[2] = 2u; dst[3] = (uint8_t)channels;
    logos_put_u64le(dst + 4, (uint64_t)num_frames);

    logos_bw_t bw;
    logos_bw_init(&bw, dst + 12, dst_cap - 12u);

    int32_t h1[2] = {0, 0}, h2[2] = {0, 0}, h3[2] = {0, 0};
    int32_t ch_blk[2][PCM_BLK_SAMPLES];
    uint32_t zcand[4][PCM_BLK_SAMPLES];

    size_t pos_f = 0;
    while (pos_f < num_frames) {
        size_t blk = (num_frames - pos_f >= PCM_BLK_SAMPLES) ? PCM_BLK_SAMPLES : (num_frames - pos_f);

        for (size_t i = 0; i < blk; i++) {
            if (channels == 2) {
                int32_t L = (int32_t)samples[(pos_f + i) * 2u + 0u];
                int32_t R = (int32_t)samples[(pos_f + i) * 2u + 1u];
                int32_t side = L - R;
                int32_t mid  = R + floor_half_i32(side);
                ch_blk[0][i] = mid;
                ch_blk[1][i] = side;
            } else {
                ch_blk[0][i] = (int32_t)samples[pos_f + i];
                ch_blk[1][i] = 0;
            }
        }

        for (int c = 0; c < channels; c++) {
            int best_ord = 1;
            uint64_t best_sum = 0xFFFFFFFFFFFFFFFFULL;
            for (int ord = 1; ord <= 3; ord++) {
                int32_t t1 = h1[c], t2 = h2[c], t3 = h3[c];
                uint64_t s = 0;
                for (size_t i = 0; i < blk; i++) {
                    int32_t pred = pcm_pred_eval(ord, pos_f + i, t1, t2, t3);
                    uint32_t z = zz32_enc(ch_blk[c][i] - pred);
                    zcand[ord][i] = z;
                    s += z;
                    t3 = t2; t2 = t1; t1 = ch_blk[c][i];
                }
                if (s < best_sum) { best_sum = s; best_ord = ord; }
            }

            /* Advance persistent history for this channel */
            for (size_t i = 0; i < blk; i++) {
                h3[c] = h2[c]; h2[c] = h1[c]; h1[c] = ch_blk[c][i];
            }

            if (best_sum == 0ULL) {
                logos_bw_put(&bw, 0u, 2); /* 2-bit ord_code == 0: all-zero residual block! */
                continue;
            }

            logos_bw_put(&bw, (uint32_t)best_ord, 2); /* 1=Delta1, 2=Delta2, 3=Delta3 */
            uint64_t mean = (best_sum * 7ULL) / (blk * 10ULL);
            int k = 0;
            while (k < 18 && ((1ULL << k) <= mean)) k++;
            logos_bw_put(&bw, (uint32_t)k, 5);

            uint32_t mask = (k > 0) ? ((1u << k) - 1u) : 0u;
            for (size_t i = 0; i < blk; i++) {
                uint32_t z = zcand[best_ord][i];
                uint32_t q = z >> k;
                if (q < 15u) {
                    if (q > 0u) logos_bw_put(&bw, (1u << q) - 1u, (int)q);
                    logos_bw_put(&bw, 0u, 1);
                    if (k > 0) logos_bw_put(&bw, z & mask, k);
                } else {
                    logos_bw_put(&bw, 0x7FFFu, 15);
                    logos_bw_put(&bw, z, 21); /* |err| <= 458745 -> z < 2^20, fits in 21 bits */
                }
            }
        }

        if (bw.overflow) return 0;
        pos_f += blk;
    }

    size_t body = logos_bw_flush(&bw);
    return bw.overflow ? 0u : (12u + body);
}

size_t logos_decompress_pcm16(
    const uint8_t *src, size_t src_len,
    int16_t *samples_out, size_t max_frames, int *channels_out
) {
    if (!src || !samples_out || src_len < 12u || src[0] != 'G' || src[1] != 'A' || src[2] != 2u) return 0;
    int channels = (int)src[3];
    if (channels != 1 && channels != 2) return 0;
    uint64_t nf64 = logos_get_u64le(src + 4);
    if (nf64 == 0ULL || nf64 > (uint64_t)max_frames) return 0;
    size_t num_frames = (size_t)nf64;
    if (channels_out) *channels_out = channels;

    logos_br_t br;
    logos_br_init(&br, src + 12, src_len - 12u);

    int32_t h1[2] = {0, 0}, h2[2] = {0, 0}, h3[2] = {0, 0};
    int32_t ch_blk[2][PCM_BLK_SAMPLES];

    size_t pos_f = 0;
    while (pos_f < num_frames) {
        size_t blk = (num_frames - pos_f >= PCM_BLK_SAMPLES) ? PCM_BLK_SAMPLES : (num_frames - pos_f);

        for (int c = 0; c < channels; c++) {
            uint32_t ord_code = logos_br_get(&br, 2);
            if (br.underflow) return 0;

            uint32_t z = 0;
            uint32_t k = 0;
            int ord = (ord_code == 0u) ? 1 : (int)ord_code;
            if (ord_code != 0u) {
                k = logos_br_get(&br, 5);
                if (br.underflow || k > 18u) return 0;
            }

            for (size_t i = 0; i < blk; i++) {
                if (ord_code == 0u) {
                    z = 0u;
                } else {
                    uint32_t q = logos_br_unary15(&br);
                    if (q < 15u) {
                        uint32_t rem = (k > 0u) ? logos_br_get(&br, (int)k) : 0u;
                        z = (q << k) | rem;
                    } else {
                        z = logos_br_get(&br, 21);
                    }
                    if (br.underflow) return 0;
                }
                int32_t pred = pcm_pred_eval(ord, pos_f + i, h1[c], h2[c], h3[c]);
                int32_t val  = pred + zz32_dec(z);
                ch_blk[c][i] = val;
                h3[c] = h2[c]; h2[c] = h1[c]; h1[c] = val;
            }
        }

        for (size_t i = 0; i < blk; i++) {
            if (channels == 2) {
                int32_t mid  = ch_blk[0][i];
                int32_t side = ch_blk[1][i];
                int32_t R    = mid - floor_half_i32(side);
                int32_t L    = R + side;
                samples_out[(pos_f + i) * 2u + 0u] = (int16_t)L;
                samples_out[(pos_f + i) * 2u + 1u] = (int16_t)R;
            } else {
                samples_out[pos_f + i] = (int16_t)ch_blk[0][i];
            }
        }
        pos_f += blk;
    }

    return num_frames;
}
