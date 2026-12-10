#ifndef LOGOS_CORE_GF_MATH_H
#define LOGOS_CORE_GF_MATH_H

#include "compat.h"
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * LOGOS Unified Galois Field & Zero-LUT SWAR Core
 *
 * L1D Static Decoder Tables (384 B core + 16 B GF16_INV + 8 B GF8_INV):
 *   - LOGOS_GF8_MUL[8][8]     :  64 B (GF(2^3) over x^3 + x + 1, poly 0x0B)
 *   - LOGOS_GF8_PAR_OUT[8][8] :  64 B (fused (v8 << 1) | parity3(v8))
 *   - LOGOS_GF16_MUL[16][16]  : 256 B (GF(2^4) over x^4 + x + 1, poly 0x13)
 *
 * Shared Transport Helper (1 copy in L1D):
 *   - LOGOS_GF16_BYTE_MUL[16][256] : 4 KB byte-parallel nibble multiply for LTP-RS
 * ============================================================================ */

extern LOGOS_ALIGNAS(64) uint8_t LOGOS_GF8_MUL[8][8];
extern LOGOS_ALIGNAS(64) uint8_t LOGOS_GF8_PAR_OUT[8][8];
extern LOGOS_ALIGNAS(64) uint8_t LOGOS_GF16_MUL[16][16];
extern uint8_t                   LOGOS_GF8_INV[8];
extern uint8_t                   LOGOS_GF16_INV[16];
extern LOGOS_ALIGNAS(64) uint8_t LOGOS_GF16_BYTE_MUL[16][256];

/* Thread-safe / idempotent initialization of all GF8 & GF16 tables */
void logos_gf_init(void);

/* 3-bit and 4-bit parity helpers */
static inline uint8_t logos_parity3(uint8_t v) {
    v ^= v >> 2;
    v ^= v >> 1;
    return (uint8_t)(v & 1u);
}

static inline uint8_t logos_parity4(uint8_t v) {
    v ^= v >> 2;
    v ^= v >> 1;
    return (uint8_t)(v & 1u);
}

/* ---- Zero-LUT 64-Bit SWAR 8x8 GF(2) Outer-AND Bitplane ----
 * Given 8-bit `row_mask` (bit r = row r) and 8-bit `col_mask` (bit c = col c),
 * returns the 64-bit 8x8 matrix where byte r == (row_mask & (1<<r)) ? col_mask : 0. */
static inline uint64_t logos_gf2_outer8x8_mul(uint8_t row_mask, uint8_t col_mask) {
    const uint64_t spread_even = 0x0000040010004001ULL; /* 2^0 + 2^14 + 2^28 + 2^42 */
    uint64_t ev = ((uint64_t)(row_mask & 0x55u) * spread_even);
    uint64_t od = (((uint64_t)((row_mask >> 1) & 0x55u) * spread_even) << 8);
    uint64_t row_lsb = (ev | od) & 0x0101010101010101ULL;
    return row_lsb * (uint64_t)col_mask;
}

/* ---- Zero-LUT 64-Bit SWAR 8x8 GF(2) Outer-XOR Bitplane ----
 * Byte r of output is `col_mask ^ 0xFF` when row_mask bit r == 1, else `col_mask`. */
static inline uint64_t logos_gf2_outer8x8_xor(uint8_t row_mask, uint8_t col_mask) {
    uint64_t row_fill = logos_gf2_outer8x8_mul(row_mask, 0xFFu);
    uint64_t col_rep  = 0x0101010101010101ULL * (uint64_t)col_mask;
    return row_fill ^ col_rep;
}

/* ---- Zero-LUT Bit-Sliced 32-Cell SWAR GF(4) Multiply (x^2 + x + 1) ----
 * Evaluates 32 independent GF(4) products in 5 bitwise ALU ops (0 table loads). */
static inline void logos_gf4_swar_mul32(
    uint32_t a_hi, uint32_t a_lo,
    uint32_t b_hi, uint32_t b_lo,
    uint32_t *out_hi, uint32_t *out_lo
) {
    uint32_t p11 = a_hi & b_hi;
    *out_hi = (a_hi & b_lo) ^ (a_lo & b_hi) ^ p11;
    *out_lo = (a_lo & b_lo) ^ p11;
}

/* Scalar GF(4) multiply reference helper (x^2 + x + 1) for seed extraction */
static inline uint8_t logos_gf4_mul_scalar(uint8_t a, uint8_t b) {
    uint8_t a0 = a & 1u, a1 = (a >> 1) & 1u;
    uint8_t b0 = b & 1u, b1 = (b >> 1) & 1u;
    uint8_t p11 = a1 & b1;
    uint8_t hi = (uint8_t)((a1 & b0) ^ (a0 & b1) ^ p11);
    uint8_t lo = (uint8_t)((a0 & b0) ^ p11);
    return (uint8_t)((hi << 1) | lo);
}

/* Persistence cross-product: 2-bit seed x 2-bit expansion -> 4-bit Persist8 coset nibble */
static inline uint8_t logos_persist_cross(uint8_t seed2, uint8_t exp2) {
    uint8_t s = seed2 & 3u;
    uint8_t inv_s = (uint8_t)(s ^ 3u);
    uint8_t hi = (exp2 & 2u) ? inv_s : s;
    uint8_t lo = (exp2 & 1u) ? inv_s : s;
    return (uint8_t)((hi << 2) | lo);
}

/* Shared GF(16) buffer multiply-accumulate & small-matrix inversion (used by LTP-RS & rank-k solvers) */
void logos_gf16_muladd_buf(uint8_t *dst, const uint8_t *src, size_t len, uint8_t c);
bool logos_gf16_invert_matrix(const uint8_t *A, uint8_t *inv_out, int n);

#ifdef __cplusplus
}
#endif

#endif /* LOGOS_CORE_GF_MATH_H */
