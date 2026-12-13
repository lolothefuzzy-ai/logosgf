#ifndef LOGOS_CORE_TILE_FOLD_H
#define LOGOS_CORE_TILE_FOLD_H

#include "logos_codec.h"
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * LOGOS Quad-Adaptive 16x16 / 8x8 GF Tile Folder & 16x16 Stream Engine
 *
 * Zero duplicate LUTs: shares `LOGOS_GF8_MUL`, `LOGOS_GF8_PAR_OUT`,
 * `LOGOS_GF16_MUL`, `LOGOS_GF8_INV`, `LOGOS_GF16_INV` (384 B static core)
 * from `gf_math.h`, plus `logos_bw_t` / `logos_br_t` from `bitstream.h`.
 * ============================================================================ */

/* 16x16 spatial predictors: 0=NONE, 1=LEFT, 2=TOP (structs), 3=MED */
void    logos_pred16_fwd(const uint8_t in_tile[256], uint8_t pred_id, uint8_t out_res[256]);
void    logos_pred16_inv(const uint8_t in_res[256], uint8_t pred_id, uint8_t out_tile[256]);
uint8_t logos_select_pred16(const uint8_t in_tile[256], uint64_t *best_energy_out);

/* Unified Sectioned CLZ Rice & RLE-Rice (N-generic: 64, 256, 1024) */
size_t logos_enc_rice_n(const uint8_t *d, int n_sym, uint8_t k, uint8_t *out, size_t cap);
bool   logos_dec_rice_n(const uint8_t *in, size_t max_len, int n_sym, uint8_t k, uint8_t *d, size_t *used);
size_t logos_enc_rle_rice_n(const uint8_t *d, int n_sym, uint8_t k, uint8_t *out, size_t cap);
bool   logos_dec_rle_rice_n(const uint8_t *in, size_t max_len, int n_sym, uint8_t k, uint8_t *d, size_t *used);

static inline size_t logos_enc_rice_256(const uint8_t d[256], uint8_t k, uint8_t *out, size_t cap) {
    return logos_enc_rice_n(d, 256, k, out, cap);
}
static inline bool logos_dec_rice_256(const uint8_t *in, size_t max_len, uint8_t k, uint8_t d[256], size_t *used) {
    return logos_dec_rice_n(in, max_len, 256, k, d, used);
}
static inline size_t logos_enc_rle_rice_256(const uint8_t d[256], uint8_t k, uint8_t *out, size_t cap) {
    return logos_enc_rle_rice_n(d, 256, k, out, cap);
}
static inline bool logos_dec_rle_rice_256(const uint8_t *in, size_t max_len, uint8_t k, uint8_t d[256], size_t *used) {
    return logos_dec_rle_rice_n(in, max_len, 256, k, d, used);
}

/* Quad-Adaptive 16x16 -> 4x(8x8) GF(16) / GF(8) / SWAR GF(4) / SWAR GF(2) tile codec
 * `allow_gray = true` enables 1-bit Gray-code bitplane conditioning (strictly for raw 0xD1, NEVER post-MED) */
size_t logos_enc_quad_gf_tile16_ex(const uint8_t tile[256], bool allow_gray, uint8_t *out);
size_t logos_enc_quad_gf_tile16(const uint8_t tile[256], uint8_t *out);
bool   logos_dec_quad_gf_tile16(const uint8_t *in, size_t max_len, uint8_t tile[256], size_t *used);

/* Unified 16x16 tile stream encoder/decoder (`allow_ho_ramp` enables 0xD5 Delta2/Delta3 on 1D/stride streams) */
size_t logos_compress_tiles16_stream_ex(
    const uint8_t *tiles, size_t n_tiles,
    const logos_codec_cfg_t *cfg,
    bool allow_ho_ramp,
    uint8_t *dst, size_t dst_cap,
    logos_buffer_stats_t *st
);

size_t logos_compress_tiles16_stream(
    const uint8_t *tiles, size_t n_tiles,
    const logos_codec_cfg_t *cfg,
    uint8_t *dst, size_t dst_cap,
    logos_buffer_stats_t *st
);

bool logos_decompress_tiles16_stream(
    const uint8_t *src, size_t src_len,
    uint8_t *tiles_out, size_t n_tiles
);

#ifdef __cplusplus
}
#endif

#endif /* LOGOS_CORE_TILE_FOLD_H */
