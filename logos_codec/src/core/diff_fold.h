#ifndef LOGOS_CORE_DIFF_FOLD_H
#define LOGOS_CORE_DIFF_FOLD_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * LOGOS 1D/2D Calculus Differentials & Truncated Bitplane Folding
 *   - 1D Adaptive D0-D3 + Truncated Bitplane ('DF' header, 0 B LUT)
 *   - 2D Mixed Partial d2f/dxdy mod 256 (delegated to AVX2 logos_simd)
 *   - 2D Checkerboard Discrete Laplacian (smooth fields)
 * ============================================================================ */

size_t logos_diff1d_compress_bp(
    const uint8_t *src, size_t n_samples, int sample_bytes,
    uint8_t *dst, size_t dst_cap
);

size_t logos_diff1d_decompress_bp(
    const uint8_t *src, size_t src_len,
    uint8_t *dst, size_t dst_cap, int *sample_bytes_out
);

void logos_diff2d_mixed16_fwd(const uint8_t in[256], uint8_t out_zz[256]);
void logos_diff2d_mixed16_inv(const uint8_t in_zz[256], uint8_t out[256]);
void logos_diff2d_mixed32_fwd(const uint8_t in[1024], uint8_t out_zz[1024]);
void logos_diff2d_mixed32_inv(const uint8_t in_zz[1024], uint8_t out[1024]);

void logos_diff2d_laplacian16_fwd(const uint8_t in[256], uint8_t out_zz[256]);
void logos_diff2d_laplacian16_inv(const uint8_t in_zz[256], uint8_t out[256]);

#ifdef __cplusplus
}
#endif

#endif /* LOGOS_CORE_DIFF_FOLD_H */
