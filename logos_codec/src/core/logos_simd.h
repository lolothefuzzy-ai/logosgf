#ifndef LOGOS_CORE_SIMD_H
#define LOGOS_CORE_SIMD_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

const char *logos_simd_isa_name(void);

/* 1. Separable 2D Mixed Partial d2f/dxdy mod 256 (16x16 & 32x32) */
void logos_simd_mixed16_fwd(const uint8_t in[256], uint8_t out_zz[256]);
void logos_simd_mixed16_inv(const uint8_t in_zz[256], uint8_t out[256]);
void logos_simd_mixed32_fwd(const uint8_t in[1024], uint8_t out_zz[1024]);
void logos_simd_mixed32_inv(const uint8_t in_zz[1024], uint8_t out[1024]);

/* 2. AVX2 Temporal GMV_DELTA + 2-bit Best-CT Inverse */
void logos_simd_gmv_delta_ct_inv(
    const uint8_t *p0, const uint8_t *p1, const uint8_t *p2,
    const uint8_t *t0, const uint8_t *t1, const uint8_t *t2,
    uint8_t *r0, uint8_t *r1, uint8_t *r2,
    size_t n_sym, uint8_t ct
);
void logos_simd_gmv_delta_1ch_inv(const uint8_t *p, const uint8_t *t, uint8_t *r, size_t n_sym);

/* 3. AVX2 BGRA32 Opaque Alpha Scan & Planar Extract / Write (N = 8, 16, or 32) */
bool logos_simd_bgra_is_opaque(const uint8_t *bgra, int width, int height, uint32_t stride);
void logos_simd_bgra_extract_tile(
    const uint8_t *bgra, uint32_t stride, int N,
    uint8_t *g_out, uint8_t *r_out, uint8_t *b_out, uint8_t *a_out
);
void logos_simd_bgra_write_tile(
    uint8_t *bgra, uint32_t stride, int N,
    const uint8_t *g_in, const uint8_t *r_in, const uint8_t *b_in, const uint8_t *a_in
);

/* 4. AVX2 vpshufb GF(16) Cauchy FEC Mul-Add (dst[i] ^= gf16_mul_byte(coeff, src[i])) */
void logos_simd_gf16_fec_muladd(uint8_t *dst, const uint8_t *src, uint8_t coeff, size_t len);

/* 5. 8x8 Bitplane <-> Byte Transpose + Optional SWAR Inverse Gray-Code */
void logos_simd_bp8x8_to_bytes(const uint64_t planes[8], uint8_t out[64], bool inv_gray);

#ifdef __cplusplus
}
#endif

#endif /* LOGOS_CORE_SIMD_H */
