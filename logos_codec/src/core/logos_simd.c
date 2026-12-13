#include "logos_simd.h"
#include "compat.h"
#include <string.h>

#if defined(__AVX2__) || defined(__SSE2__)
#include <immintrin.h>
#endif

#if !defined(__AVX2__)
static inline uint8_t zz8_enc_s(int8_t d)  { return (uint8_t)(((uint8_t)d << 1) ^ (uint8_t)(d >> 7)); }
#endif
static inline uint8_t zz8_dec_s(uint8_t z) { return (uint8_t)((z >> 1) ^ (uint8_t)(-(int8_t)(z & 1u))); }

/* Precomputed GF(16) multiplication table (x^4 + x + 1 = 0x13), 256 bytes = 16 x 16B vpshufb vectors */
LOGOS_ALIGNAS(64) static const uint8_t GF16_M[16][16] = {
    {0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0},
    {0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15},
    {0,2,4,6,8,10,12,14,3,1,7,5,11,9,15,13},
    {0,3,6,5,12,15,10,9,11,8,13,14,7,4,1,2},
    {0,4,8,12,3,7,11,15,6,2,14,10,5,1,13,9},
    {0,5,10,15,7,2,13,8,14,11,4,1,9,12,3,6},
    {0,6,12,10,11,13,7,1,5,3,9,15,14,8,2,4},
    {0,7,14,9,15,8,1,6,13,10,3,4,2,5,12,11},
    {0,8,3,11,6,14,5,13,12,4,15,7,10,2,9,1},
    {0,9,1,8,2,11,3,10,4,13,5,12,6,15,7,14},
    {0,10,7,13,14,4,9,3,15,5,8,2,1,11,6,12},
    {0,11,5,14,10,1,15,4,7,12,2,9,13,6,8,3},
    {0,12,11,7,5,9,14,2,10,6,1,13,15,3,4,8},
    {0,13,9,4,1,12,8,5,2,15,11,6,3,14,10,7},
    {0,14,15,1,13,3,2,12,9,7,6,8,4,10,11,5},
    {0,15,13,2,9,6,4,11,1,14,12,3,8,7,5,10}
};

/* Shifted high-nibble GF(16) table: GF16_M_HI[c][x] = GF16_M[c][x] << 4 */
LOGOS_ALIGNAS(64) static const uint8_t GF16_M_HI[16][16] = {
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},
    {0x00,0x10,0x20,0x30,0x40,0x50,0x60,0x70,0x80,0x90,0xa0,0xb0,0xc0,0xd0,0xe0,0xf0},
    {0x00,0x20,0x40,0x60,0x80,0xa0,0xc0,0xe0,0x30,0x10,0x70,0x50,0xb0,0x90,0xf0,0xd0},
    {0x00,0x30,0x60,0x50,0xc0,0xf0,0xa0,0x90,0xb0,0x80,0xd0,0xe0,0x70,0x40,0x10,0x20},
    {0x00,0x40,0x80,0xc0,0x30,0x70,0xb0,0xf0,0x60,0x20,0xe0,0xa0,0x50,0x10,0xd0,0x90},
    {0x00,0x50,0xa0,0xf0,0x70,0x20,0xd0,0x80,0xe0,0xb0,0x40,0x10,0x90,0xc0,0x30,0x60},
    {0x00,0x60,0xc0,0xa0,0xb0,0xd0,0x70,0x10,0x50,0x30,0x90,0xf0,0xe0,0x80,0x20,0x40},
    {0x00,0x70,0xe0,0x90,0xf0,0x80,0x10,0x60,0xd0,0xa0,0x30,0x40,0x20,0x50,0xc0,0xb0},
    {0x00,0x80,0x30,0xb0,0x60,0xe0,0x50,0xd0,0xc0,0x40,0xf0,0x70,0xa0,0x20,0x90,0x10},
    {0x00,0x90,0x10,0x80,0x20,0xb0,0x30,0xa0,0x40,0xd0,0x50,0xc0,0x60,0xf0,0x70,0xe0},
    {0x00,0xa0,0x70,0xd0,0xe0,0x40,0x90,0x30,0xf0,0x50,0x80,0x20,0x10,0xb0,0x60,0xc0},
    {0x00,0xb0,0x50,0xe0,0xa0,0x10,0xf0,0x40,0x70,0xc0,0x20,0x90,0xd0,0x60,0x80,0x30},
    {0x00,0xc0,0xb0,0x70,0x50,0x90,0xe0,0x20,0xa0,0x60,0x10,0xd0,0xf0,0x30,0x40,0x80},
    {0x00,0xd0,0x90,0x40,0x10,0xc0,0x80,0x50,0x20,0xf0,0xb0,0x60,0x30,0xe0,0xa0,0x70},
    {0x00,0xe0,0xf0,0x10,0xd0,0x30,0x20,0xc0,0x90,0x70,0x60,0x80,0x40,0xa0,0xb0,0x50},
    {0x00,0xf0,0xd0,0x20,0x90,0x60,0x40,0xb0,0x10,0xe0,0xc0,0x30,0x80,0x70,0x50,0xa0}
};

const char *logos_simd_isa_name(void) {
#if defined(__AVX2__)
    return "AVX2";
#elif defined(__SSSE3__)
    return "SSSE3";
#elif defined(__SSE2__)
    return "SSE2";
#else
    return "Scalar C11";
#endif
}

#if defined(__AVX2__)
static inline __m256i avx2_zz8_enc(__m256i d) {
    __m256i zero = _mm256_setzero_si256();
    __m256i shl  = _mm256_add_epi8(d, d);
    __m256i sgn  = _mm256_cmpgt_epi8(zero, d);
    return _mm256_xor_si256(shl, sgn);
}

static inline __m256i avx2_zz8_dec(__m256i z) {
    __m256i zero = _mm256_setzero_si256();
    __m256i one  = _mm256_set1_epi8(1);
    __m256i m7f  = _mm256_set1_epi8(0x7F);
    __m256i shr  = _mm256_and_si256(_mm256_srli_epi16(z, 1), m7f);
    __m256i neg  = _mm256_sub_epi8(zero, _mm256_and_si256(z, one));
    return _mm256_xor_si256(shr, neg);
}

static inline __m256i avx2_prefix16_x2(__m256i v) {
    v = _mm256_add_epi8(v, _mm256_slli_si256(v, 1));
    v = _mm256_add_epi8(v, _mm256_slli_si256(v, 2));
    v = _mm256_add_epi8(v, _mm256_slli_si256(v, 4));
    v = _mm256_add_epi8(v, _mm256_slli_si256(v, 8));
    return v;
}

static inline __m256i avx2_prefix32(__m256i v) {
    v = avx2_prefix16_x2(v);
    __m128i lo15 = _mm_shuffle_epi8(_mm256_castsi256_si128(v), _mm_set1_epi8(15));
    __m256i carry = _mm256_set_m128i(lo15, _mm_setzero_si128());
    return _mm256_add_epi8(v, carry);
}
#endif

/* ============================================================================
 * 1. SEPARABLE 2D MIXED PARTIAL d2f/dxdy mod 256 (16x16 & 32x32)
 * ============================================================================ */

void logos_simd_mixed16_fwd(const uint8_t in[256], uint8_t out_zz[256]) {
#if defined(__AVX2__)
    __m128i r0 = _mm_loadu_si128((const __m128i *)in);
    __m128i r1 = _mm_loadu_si128((const __m128i *)(in + 16));
    __m128i d0 = _mm_sub_epi8(r0, _mm_slli_si128(r0, 1));
    __m128i vd1 = _mm_sub_epi8(r1, r0);
    __m128i d1  = _mm_sub_epi8(vd1, _mm_slli_si128(vd1, 1));
    __m256i z01 = avx2_zz8_enc(_mm256_set_m128i(d1, d0));
    _mm256_storeu_si256((__m256i *)out_zz, z01);
    out_zz[0] = in[0];

    for (int r = 2; r < 16; r += 2) {
        __m256i cur = _mm256_loadu_si256((const __m256i *)(in + r * 16));
        __m256i prv = _mm256_loadu_si256((const __m256i *)(in + (r - 1) * 16));
        __m256i vd  = _mm256_sub_epi8(cur, prv);
        __m256i mx  = _mm256_sub_epi8(vd, _mm256_slli_si256(vd, 1));
        _mm256_storeu_si256((__m256i *)(out_zz + r * 16), avx2_zz8_enc(mx));
    }
#else
    out_zz[0] = in[0];
    for (int c = 1; c < 16; c++) out_zz[c] = zz8_enc_s((int8_t)(in[c] - in[c - 1]));
    for (int r = 1; r < 16; r++) {
        out_zz[r * 16] = zz8_enc_s((int8_t)(in[r * 16] - in[(r - 1) * 16]));
        for (int c = 1; c < 16; c++) {
            uint8_t pr = (uint8_t)(in[r * 16 + c - 1] + in[(r - 1) * 16 + c] - in[(r - 1) * 16 + c - 1]);
            out_zz[r * 16 + c] = zz8_enc_s((int8_t)(in[r * 16 + c] - pr));
        }
    }
#endif
}

void logos_simd_mixed16_inv(const uint8_t in_zz[256], uint8_t out[256]) {
#if defined(__AVX2__)
    __m256i z01 = _mm256_loadu_si256((const __m256i *)in_zz);
    __m256i d01 = avx2_zz8_dec(z01);
    __m128i d0  = _mm256_castsi256_si128(d01);
    d0 = _mm_insert_epi8(d0, (int)in_zz[0], 0);
    d01 = _mm256_inserti128_si256(d01, d0, 0);

    __m256i p01 = avx2_prefix16_x2(d01);
    __m128i row0 = _mm256_castsi256_si128(p01);
    __m128i row1 = _mm_add_epi8(row0, _mm256_extracti128_si256(p01, 1));
    _mm_storeu_si128((__m128i *)(out + 0),  row0);
    _mm_storeu_si128((__m128i *)(out + 16), row1);
    __m128i acc = row1;

    for (int r = 2; r < 16; r += 2) {
        __m256i zr = _mm256_loadu_si256((const __m256i *)(in_zz + r * 16));
        __m256i pr = avx2_prefix16_x2(avx2_zz8_dec(zr));
        __m128i ra = _mm_add_epi8(acc, _mm256_castsi256_si128(pr));
        __m128i rb = _mm_add_epi8(ra,  _mm256_extracti128_si256(pr, 1));
        _mm_storeu_si128((__m128i *)(out + r * 16),       ra);
        _mm_storeu_si128((__m128i *)(out + (r + 1) * 16), rb);
        acc = rb;
    }
#else
    out[0] = in_zz[0];
    for (int c = 1; c < 16; c++) out[c] = (uint8_t)(out[c - 1] + zz8_dec_s(in_zz[c]));
    for (int r = 1; r < 16; r++) {
        uint8_t acc = zz8_dec_s(in_zz[r * 16]); out[r * 16] = acc;
        for (int c = 1; c < 16; c++) { acc = (uint8_t)(acc + zz8_dec_s(in_zz[r * 16 + c])); out[r * 16 + c] = acc; }
    }
    for (int r = 1; r < 16; r++)
        for (int c = 0; c < 16; c++) out[r * 16 + c] = (uint8_t)(out[r * 16 + c] + out[(r - 1) * 16 + c]);
#endif
}

void logos_simd_mixed32_fwd(const uint8_t in[1024], uint8_t out_zz[1024]) {
#if defined(__AVX2__)
    __m256i r0 = _mm256_loadu_si256((const __m256i *)in);
    __m256i r0_shl = _mm256_alignr_epi8(r0, _mm256_permute2x128_si256(r0, r0, 0x08), 15);
    __m256i z0 = avx2_zz8_enc(_mm256_sub_epi8(r0, r0_shl));
    _mm256_storeu_si256((__m256i *)out_zz, z0);
    out_zz[0] = in[0];

    __m256i prv = r0;
    for (int r = 1; r < 32; r++) {
        __m256i cur = _mm256_loadu_si256((const __m256i *)(in + r * 32));
        __m256i vd  = _mm256_sub_epi8(cur, prv);
        __m256i vd_shl = _mm256_alignr_epi8(vd, _mm256_permute2x128_si256(vd, vd, 0x08), 15);
        _mm256_storeu_si256((__m256i *)(out_zz + r * 32), avx2_zz8_enc(_mm256_sub_epi8(vd, vd_shl)));
        prv = cur;
    }
#else
    out_zz[0] = in[0];
    for (int c = 1; c < 32; c++) out_zz[c] = zz8_enc_s((int8_t)(in[c] - in[c - 1]));
    for (int r = 1; r < 32; r++) {
        out_zz[r * 32] = zz8_enc_s((int8_t)(in[r * 32] - in[(r - 1) * 32]));
        for (int c = 1; c < 32; c++) {
            uint8_t pr = (uint8_t)(in[r * 32 + c - 1] + in[(r - 1) * 32 + c] - in[(r - 1) * 32 + c - 1]);
            out_zz[r * 32 + c] = zz8_enc_s((int8_t)(in[r * 32 + c] - pr));
        }
    }
#endif
}

void logos_simd_mixed32_inv(const uint8_t in_zz[1024], uint8_t out[1024]) {
#if defined(__AVX2__)
    __m256i d0 = avx2_zz8_dec(_mm256_loadu_si256((const __m256i *)in_zz));
    __m128i lo = _mm_insert_epi8(_mm256_castsi256_si128(d0), (int)in_zz[0], 0);
    d0 = _mm256_inserti128_si256(d0, lo, 0);
    __m256i acc = avx2_prefix32(d0);
    _mm256_storeu_si256((__m256i *)out, acc);

    for (int r = 1; r < 32; r++) {
        __m256i dr = avx2_zz8_dec(_mm256_loadu_si256((const __m256i *)(in_zz + r * 32)));
        acc = _mm256_add_epi8(acc, avx2_prefix32(dr));
        _mm256_storeu_si256((__m256i *)(out + r * 32), acc);
    }
#else
    out[0] = in_zz[0];
    for (int c = 1; c < 32; c++) out[c] = (uint8_t)(out[c - 1] + zz8_dec_s(in_zz[c]));
    for (int r = 1; r < 32; r++) {
        uint8_t acc = zz8_dec_s(in_zz[r * 32]); out[r * 32] = acc;
        for (int c = 1; c < 32; c++) { acc = (uint8_t)(acc + zz8_dec_s(in_zz[r * 32 + c])); out[r * 32 + c] = acc; }
    }
    for (int r = 1; r < 32; r++)
        for (int c = 0; c < 32; c++) out[r * 32 + c] = (uint8_t)(out[r * 32 + c] + out[(r - 1) * 32 + c]);
#endif
}

/* ============================================================================
 * 2. AVX2 TEMPORAL GMV_DELTA + 2-BIT BEST-CT INVERSE
 * ============================================================================ */

void logos_simd_gmv_delta_ct_inv(
    const uint8_t *p0, const uint8_t *p1, const uint8_t *p2,
    const uint8_t *t0, const uint8_t *t1, const uint8_t *t2,
    uint8_t *r0, uint8_t *r1, uint8_t *r2,
    size_t n_sym, uint8_t ct
) {
    size_t i = 0;
#if defined(__AVX2__)
    for (; i + 32u <= n_sym; i += 32u) {
        __m256i d0 = avx2_zz8_dec(_mm256_loadu_si256((const __m256i *)(t0 + i)));
        __m256i d1 = avx2_zz8_dec(_mm256_loadu_si256((const __m256i *)(t1 + i)));
        __m256i d2 = avx2_zz8_dec(_mm256_loadu_si256((const __m256i *)(t2 + i)));
        __m256i vp0 = _mm256_loadu_si256((const __m256i *)(p0 + i));
        __m256i vp1 = _mm256_loadu_si256((const __m256i *)(p1 + i));
        __m256i vp2 = _mm256_loadu_si256((const __m256i *)(p2 + i));
        if (ct == 0u) {
            d1 = _mm256_add_epi8(d1, d0);
            d2 = _mm256_add_epi8(d2, d0);
        } else if (ct == 1u) {
            d0 = _mm256_add_epi8(d0, d1);
            d2 = _mm256_add_epi8(d2, d1);
        } else if (ct == 2u) {
            d0 = _mm256_add_epi8(d0, d2);
            d1 = _mm256_add_epi8(d1, d2);
        }
        _mm256_storeu_si256((__m256i *)(r0 + i), _mm256_add_epi8(vp0, d0));
        _mm256_storeu_si256((__m256i *)(r1 + i), _mm256_add_epi8(vp1, d1));
        _mm256_storeu_si256((__m256i *)(r2 + i), _mm256_add_epi8(vp2, d2));
    }
#endif
    for (; i < n_sym; i++) {
        uint8_t d0 = zz8_dec_s(t0[i]), d1 = zz8_dec_s(t1[i]), d2 = zz8_dec_s(t2[i]);
        if (ct == 0u)      { d1 = (uint8_t)(d1 + d0); d2 = (uint8_t)(d2 + d0); }
        else if (ct == 1u) { d0 = (uint8_t)(d0 + d1); d2 = (uint8_t)(d2 + d1); }
        else if (ct == 2u) { d0 = (uint8_t)(d0 + d2); d1 = (uint8_t)(d1 + d2); }
        r0[i] = (uint8_t)(p0[i] + d0);
        r1[i] = (uint8_t)(p1[i] + d1);
        r2[i] = (uint8_t)(p2[i] + d2);
    }
}

void logos_simd_gmv_delta_1ch_inv(const uint8_t *p, const uint8_t *t, uint8_t *r, size_t n_sym) {
    size_t i = 0;
#if defined(__AVX2__)
    for (; i + 32u <= n_sym; i += 32u) {
        __m256i d = avx2_zz8_dec(_mm256_loadu_si256((const __m256i *)(t + i)));
        __m256i v = _mm256_loadu_si256((const __m256i *)(p + i));
        _mm256_storeu_si256((__m256i *)(r + i), _mm256_add_epi8(v, d));
    }
#endif
    for (; i < n_sym; i++) r[i] = (uint8_t)(p[i] + zz8_dec_s(t[i]));
}

/* ============================================================================
 * 3. AVX2 BGRA32 OPAQUE ALPHA SCAN & PLANAR EXTRACT / WRITE
 * ============================================================================ */

bool logos_simd_bgra_is_opaque(const uint8_t *bgra, int width, int height, uint32_t stride) {
#if defined(__AVX2__)
    __m256i amask = _mm256_set1_epi32((int)0xFF000000u);
    for (int y = 0; y < height; y++) {
        const uint8_t *row = bgra + (size_t)y * stride;
        int x = 0;
        for (; x + 8 <= width; x += 8) {
            __m256i v = _mm256_loadu_si256((const __m256i *)(row + (size_t)x * 4u));
            __m256i a = _mm256_and_si256(v, amask);
            if (_mm256_movemask_epi8(_mm256_cmpeq_epi32(a, amask)) != -1) return false;
        }
        for (; x < width; x++) if (row[4 * x + 3] != 0xFFu) return false;
    }
    return true;
#else
    for (int y = 0; y < height; y++) {
        const uint8_t *row = bgra + (size_t)y * stride;
        for (int x = 0; x < width; x++) if (row[4 * x + 3] != 0xFFu) return false;
    }
    return true;
#endif
}

void logos_simd_bgra_extract_tile(
    const uint8_t *bgra, uint32_t stride, int N,
    uint8_t *g_out, uint8_t *r_out, uint8_t *b_out, uint8_t *a_out
) {
#if defined(__AVX2__)
    if ((N & 15) == 0) {
        __m256i shuf = _mm256_setr_epi8(
            0,4,8,12, 1,5,9,13, 2,6,10,14, 3,7,11,15,
            0,4,8,12, 1,5,9,13, 2,6,10,14, 3,7,11,15
        );
        __m256i perm = _mm256_setr_epi32(0,4, 1,5, 2,6, 3,7);
        for (int y = 0; y < N; y++) {
            const uint8_t *src = bgra + (size_t)y * stride;
            uint8_t *dg = g_out + y * N, *dr = r_out + y * N, *db = b_out + y * N;
            uint8_t *da = a_out ? (a_out + y * N) : NULL;
            for (int x = 0; x < N; x += 16) {
                __m256i v0 = _mm256_shuffle_epi8(_mm256_loadu_si256((const __m256i *)(src + (size_t)x * 4u)),      shuf);
                __m256i v1 = _mm256_shuffle_epi8(_mm256_loadu_si256((const __m256i *)(src + (size_t)x * 4u + 32)), shuf);
                __m256i p0 = _mm256_permutevar8x32_epi32(v0, perm); /* [B0..7 R0..7 | G0..7 A0..7] -> wait: */
                /* v0 lanes: lo=[B0..3 G0..3 R0..3 A0..3], hi=[B4..7 G4..7 R4..7 A4..7]
                 * perm (0,4, 1,5, 2,6, 3,7): [B0..7 G0..7 | R0..7 A0..7] */
                __m256i p1 = _mm256_permutevar8x32_epi32(v1, perm); /* [B8..15 G8..15 | R8..15 A8..15] */
                __m256i bg = _mm256_unpacklo_epi64(p0, p1);         /* [B0..15 | R0..15] */
                __m256i ga = _mm256_unpackhi_epi64(p0, p1);         /* [G0..15 | A0..15] */
                _mm_storeu_si128((__m128i *)(db + x), _mm256_castsi256_si128(bg));
                _mm_storeu_si128((__m128i *)(dg + x), _mm256_castsi256_si128(ga));
                _mm_storeu_si128((__m128i *)(dr + x), _mm256_extracti128_si256(bg, 1));
                if (da) _mm_storeu_si128((__m128i *)(da + x), _mm256_extracti128_si256(ga, 1));
            }
        }
        return;
    }
#endif
    for (int y = 0; y < N; y++) {
        const uint8_t *src = bgra + (size_t)y * stride;
        for (int x = 0; x < N; x++) {
            b_out[y * N + x] = src[4 * x + 0];
            g_out[y * N + x] = src[4 * x + 1];
            r_out[y * N + x] = src[4 * x + 2];
            if (a_out) a_out[y * N + x] = src[4 * x + 3];
        }
    }
}

void logos_simd_bgra_write_tile(
    uint8_t *bgra, uint32_t stride, int N,
    const uint8_t *g_in, const uint8_t *r_in, const uint8_t *b_in, const uint8_t *a_in
) {
#if defined(__AVX2__)
    if ((N & 15) == 0) {
        __m128i a_ff = _mm_set1_epi8(-1);
        for (int y = 0; y < N; y++) {
            uint8_t *dst = bgra + (size_t)y * stride;
            const uint8_t *sg = g_in + y * N, *sr = r_in + y * N, *sb = b_in + y * N;
            const uint8_t *sa = a_in ? (a_in + y * N) : NULL;
            for (int x = 0; x < N; x += 16) {
                __m128i vb = _mm_loadu_si128((const __m128i *)(sb + x));
                __m128i vg = _mm_loadu_si128((const __m128i *)(sg + x));
                __m128i vr = _mm_loadu_si128((const __m128i *)(sr + x));
                __m128i va = sa ? _mm_loadu_si128((const __m128i *)(sa + x)) : a_ff;
                __m128i bg_lo = _mm_unpacklo_epi8(vb, vg); /* B0 G0 B1 G1 ... B7 G7 */
                __m128i bg_hi = _mm_unpackhi_epi8(vb, vg); /* B8 G8 ... B15 G15 */
                __m128i ra_lo = _mm_unpacklo_epi8(vr, va); /* R0 A0 R1 A1 ... R7 A7 */
                __m128i ra_hi = _mm_unpackhi_epi8(vr, va); /* R8 A8 ... R15 A15 */
                _mm_storeu_si128((__m128i *)(dst + (size_t)x * 4u +  0), _mm_unpacklo_epi16(bg_lo, ra_lo));
                _mm_storeu_si128((__m128i *)(dst + (size_t)x * 4u + 16), _mm_unpackhi_epi16(bg_lo, ra_lo));
                _mm_storeu_si128((__m128i *)(dst + (size_t)x * 4u + 32), _mm_unpacklo_epi16(bg_hi, ra_hi));
                _mm_storeu_si128((__m128i *)(dst + (size_t)x * 4u + 48), _mm_unpackhi_epi16(bg_hi, ra_hi));
            }
        }
        return;
    }
#endif
    for (int y = 0; y < N; y++) {
        uint8_t *dst = bgra + (size_t)y * stride;
        for (int x = 0; x < N; x++) {
            dst[4 * x + 0] = b_in[y * N + x];
            dst[4 * x + 1] = g_in[y * N + x];
            dst[4 * x + 2] = r_in[y * N + x];
            dst[4 * x + 3] = a_in ? a_in[y * N + x] : 0xFFu;
        }
    }
}

/* ============================================================================
 * 4. AVX2 VPSHUFB GF(16) CAUCHY FEC MUL-ADD
 *    For each byte b = (hi << 4) | lo:
 *      dst[i] ^= (GF16_M_HI[coeff][hi] | GF16_M[coeff][lo])
 * ============================================================================ */

void logos_simd_gf16_fec_muladd(uint8_t *dst, const uint8_t *src, uint8_t coeff, size_t len) {
    uint8_t c = (uint8_t)(coeff & 0x0Fu);
    if (c == 0u) return;
    if (c == 1u) {
        size_t i = 0;
#if defined(__AVX2__)
        for (; i + 32u <= len; i += 32u) {
            __m256i vd = _mm256_loadu_si256((const __m256i *)(dst + i));
            __m256i vs = _mm256_loadu_si256((const __m256i *)(src + i));
            _mm256_storeu_si256((__m256i *)(dst + i), _mm256_xor_si256(vd, vs));
        }
#endif
        for (; i < len; i++) dst[i] ^= src[i];
        return;
    }

    size_t i = 0;
#if defined(__AVX2__)
    __m256i lut_lo = _mm256_broadcastsi128_si256(_mm_load_si128((const __m128i *)GF16_M[c]));
    __m256i lut_hi = _mm256_broadcastsi128_si256(_mm_load_si128((const __m128i *)GF16_M_HI[c]));
    __m256i mask0f = _mm256_set1_epi8(0x0F);
    for (; i + 32u <= len; i += 32u) {
        __m256i vs = _mm256_loadu_si256((const __m256i *)(src + i));
        __m256i vd = _mm256_loadu_si256((const __m256i *)(dst + i));
        __m256i lo = _mm256_and_si256(vs, mask0f);
        __m256i hi = _mm256_and_si256(_mm256_srli_epi16(vs, 4), mask0f);
        __m256i p_lo = _mm256_shuffle_epi8(lut_lo, lo);
        __m256i p_hi = _mm256_shuffle_epi8(lut_hi, hi);
        _mm256_storeu_si256((__m256i *)(dst + i), _mm256_xor_si256(vd, _mm256_or_si256(p_lo, p_hi)));
    }
#endif
    const uint8_t *tlo = GF16_M[c];
    const uint8_t *thi = GF16_M_HI[c];
    for (; i < len; i++) {
        uint8_t b = src[i];
        dst[i] ^= (uint8_t)(thi[b >> 4] | tlo[b & 0x0Fu]);
    }
}

/* ============================================================================
 * 5. 8x8 BITPLANE -> 64 BYTES + OPTIONAL SWAR INVERSE GRAY-CODE
 * ============================================================================ */

void logos_simd_bp8x8_to_bytes(const uint64_t planes[8], uint8_t out[64], bool inv_gray) {
    uint64_t g[8];
    if (inv_gray) {
        g[7] = planes[7];
        for (int b = 6; b >= 0; b--) g[b] = g[b + 1] ^ planes[b];
    } else {
        for (int b = 0; b < 8; b++) g[b] = planes[b];
    }
    for (int i = 0; i < 64; i++) {
        uint8_t v = 0;
        for (int b = 0; b < 8; b++) v |= (uint8_t)(((g[b] >> i) & 1ULL) << b);
        out[i] = v;
    }
}
