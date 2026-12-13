#!/usr/bin/env python3
"""SIMD lane probe for the MSB group decoder (spec §81). Writes a patched copy of a source tree to OUT_DIR (never the
tree). The 4 lockstep tiles of a group are decoded as vector lanes, with identical output by construction:
  pass 1   plane-1 magnitudes: 4 lanes (SSE4.1 + AVX2 gathers)
  pass 02  plane-0/2 magnitudes: 8 lanes in refill order (t0 p0, t0 p2, t1 p0, ...), AVX2
Per step, per lane: context from a transposed copy of the tiles' magnitudes (one byte per tile per position, so the
3 neighbours of 4 tiles are 3 word loads), `slut` and a packed freq | cum << 16 entry by gather, the state update by
one vector multiply, the 16-bit refill for the lanes that need it in lane order (pshufb table indexed by the lane
mask, pointer += 2 x popcount). Zero-block lanes are masked (state kept, outputs 0). Counts stay scalar.
Only the unchecked path (>= 2 readable bytes per symbol guaranteed) is vectorised; the checked path is unchanged.
LP_SIMD selects at run time: unset/0 = the unchanged scalar loops, 1 = pass 1, 2 = pass 02, 3 = both. One binary,
so A/B timing compares the same build. Usage: s1_simd_probe.py TREE OUT_DIR"""
import os, shutil, sys
tree, out = sys.argv[1:3]
for sub in ('src', 'include'): shutil.copytree(os.path.join(tree, sub), os.path.join(out, sub))
p = os.path.join(out, 'src', 'logos_pack.c'); s = open(p).read()
def rep(o, n):
    global s
    assert s.count(o) == 1, o[:70]; s = s.replace(o, n)

# packed freq | cum << 16 per (context, symbol), decoder side, rebuilt with the context's table
rep('    uint16_t scum[NCTX][17];', '    uint32_t fcum[NCTX][NS];    /* probe: freq | cum << 16 */\n    uint16_t scum[NCTX][17];')
rep('''        memcpy(oc, cu, sizeof c->scum[ctx]);
    }''', '''        memcpy(oc, cu, sizeof c->scum[ctx]);
        for (int s = 0; s < NS; s++) c->fcum[ctx][s] = (uint32_t)(cu[s + 1] - cu[s]) | (uint32_t)cu[s] << 16;
    }''')
# tables: padded hq copy for 4-byte gathers, refill shuffles, run-time switch
rep('static void init_tabs_once(void) {', '''#if defined(__AVX2__)
#include <immintrin.h>
#include <stdlib.h>
static uint8_t hq_pad[512 + 8];
static uint8_t rn4[16][16];      /* 4 lanes: mask -> pshufb placing the next 16-bit words in the masked lanes, in order */
static uint8_t rn8[256][32];     /* 8 lanes: per 128-bit half, built at run time from the low-half count */
static int simd_mode;
#endif
static void init_tabs_once(void) {''')
rep('''    for (int v = 0; v < 256; v++) mv_tab[v] = msym_tab[sym_tab[v]];
}''', '''    for (int v = 0; v < 256; v++) mv_tab[v] = msym_tab[sym_tab[v]];
#if defined(__AVX2__)
    memcpy(hq_pad, hq_tab, 512);
    for (int mk = 0; mk < 16; mk++) { int k = 0; for (int l = 0; l < 4; l++) {
        uint8_t *q = rn4[mk] + 4 * l; if (mk >> l & 1) { q[0] = (uint8_t)(2 * k); q[1] = (uint8_t)(2 * k + 1); k++; } else q[0] = q[1] = 0x80; q[2] = q[3] = 0x80; } }
    for (int mk = 0; mk < 256; mk++) { int k = 0; for (int l = 0; l < 8; l++) {
        uint8_t *q = rn8[mk] + 4 * l; if (mk >> l & 1) { q[0] = (uint8_t)(2 * k); q[1] = (uint8_t)(2 * k + 1); k++; } else q[0] = q[1] = 0x80; q[2] = q[3] = 0x80; } }
    { const char *e = getenv("LP_SIMD"); simd_mode = e ? atoi(e) : 0; }
#endif
}''')

KERNELS = r'''
#if defined(__AVX2__)
/* plane-1 magnitudes, 4 lanes = tiles 0..3 (lanes >= k and zero blocks masked) */
static void g1_simd(const lp_ctx *c, uint32_t (*cnt)[NS], uint32_t *x, const uint8_t **mpp, uint8_t (*r)[3][TP], mag_t (*m)[3], uint8_t (*z)[3][16], int k) {
    uint32_t M1[MS * MS]; memset(M1, 0, sizeof M1);
    __m128i X = _mm_loadu_si128((const __m128i *)x);
    const uint8_t *mp = *mpp; uint32_t *cf = &cnt[0][0];
    const __m128i k4095 = _mm_set1_epi32(4095), kff = _mm_set1_epi32(0xff), kffff = _mm_set1_epi32(0xffff), zero = _mm_setzero_si128();
    const __m128i msv = _mm_loadu_si128((const __m128i *)msym_tab), pk = _mm_setr_epi8(0, 4, 8, 12, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1);
    for (int b = 0; b < 16; b++) {
        int act = 0; for (int t = 0; t < k; t++) act |= !z[t][1][b] << t;
        if (!act) continue;
        const __m128i av = _mm_setr_epi32(-(act & 1), -(act >> 1 & 1), -(act >> 2 & 1), -(act >> 3 & 1));
        const uint32_t abytes = (act & 1 ? 0xffu : 0) | (act & 2 ? 0xff00u : 0) | (act & 4 ? 0xff0000u : 0) | (act & 8 ? 0xff000000u : 0);
        for (int j = 0; j < 16; j++) {
            const int i = BI(b, j), p = MP(i);
            const __m128i a = _mm_add_epi32(_mm_add_epi32(_mm_cvtepu8_epi32(_mm_cvtsi32_si128((int)M1[p - 1])), _mm_cvtepu8_epi32(_mm_cvtsi32_si128((int)M1[p - MS]))),
                                            _mm_srli_epi32(_mm_cvtepu8_epi32(_mm_cvtsi32_si128((int)M1[p - MS - 1])), 1));
            const __m128i ctx = _mm_and_si128(_mm_i32gather_epi32((const int *)hq_pad, a, 1), kff);
            const __m128i sl = _mm_and_si128(X, k4095);
            const __m128i sv = _mm_and_si128(_mm_i32gather_epi32((const int *)c->slut, _mm_or_si128(_mm_slli_epi32(ctx, 12), sl), 1), kff);
            const __m128i fi = _mm_or_si128(_mm_slli_epi32(ctx, 4), sv);
            const __m128i fe = _mm_i32gather_epi32((const int *)c->fcum, fi, 4);
            const __m128i Xn = _mm_sub_epi32(_mm_add_epi32(_mm_mullo_epi32(_mm_and_si128(fe, kffff), _mm_srli_epi32(X, 12)), sl), _mm_srli_epi32(fe, 16));
            X = _mm_blendv_epi8(X, Xn, av);
            const __m128i need = _mm_and_si128(_mm_cmpeq_epi32(_mm_srli_epi32(X, 16), zero), av);
            const int nm = _mm_movemask_ps(_mm_castsi128_ps(need));
            if (nm) {
                const __m128i w = _mm_shuffle_epi8(_mm_loadl_epi64((const __m128i *)mp), _mm_loadu_si128((const __m128i *)rn4[nm]));
                X = _mm_blendv_epi8(X, _mm_or_si128(_mm_slli_epi32(X, 16), w), need);
                mp += 2 * __builtin_popcount((unsigned)nm);
            }
            const uint32_t sw = (uint32_t)_mm_cvtsi128_si32(_mm_shuffle_epi8(sv, pk)) & abytes;
            const uint32_t mw = (uint32_t)_mm_cvtsi128_si32(_mm_shuffle_epi8(msv, _mm_cvtsi32_si128((int)sw))) & abytes;
            M1[p] = mw;
            for (int t = 0; t < k; t++) r[t][1][i] = (uint8_t)(sw >> (8 * t));
            uint32_t fl[4]; _mm_storeu_si128((__m128i *)fl, fi);
            for (int bb = act; bb; bb &= bb - 1) cf[fl[__builtin_ctz((unsigned)bb)]]++;
        }
    }
    _mm_storeu_si128((__m128i *)x, X); *mpp = mp;
    for (int i = 0; i < TP; i++) { const int p = MP(i); const uint32_t v = M1[p]; for (int t = 0; t < k; t++) m[t][1][p] = (uint8_t)(v >> (8 * t)); }
}
/* plane-0/2 magnitudes, 8 lanes in refill order: lane 2t = tile t plane 0 (state x[t]), lane 2t+1 = tile t plane 2 (x[4+t]) */
static void g02_simd(const lp_ctx *c, uint32_t (*cnt)[NS], uint32_t *x, const uint8_t **mpp, uint8_t (*r)[3][TP], mag_t (*m)[3], uint8_t (*z)[3][16], int k) {
    uint64_t M[MS * MS]; memset(M, 0, sizeof M);          /* byte 2t = tile t plane 0, byte 2t+1 = plane 2 */
    const __m256i perm_in = _mm256_setr_epi32(0, 4, 1, 5, 2, 6, 3, 7);
    __m256i X = _mm256_permutevar8x32_epi32(_mm256_loadu_si256((const __m256i *)x), perm_in);
    const uint8_t *mp = *mpp; uint32_t *cf = &cnt[0][0];
    const __m256i k4095 = _mm256_set1_epi32(4095), kff = _mm256_set1_epi32(0xff), kffff = _mm256_set1_epi32(0xffff), zero = _mm256_setzero_si256();
    const __m128i msv = _mm_loadu_si128((const __m128i *)msym_tab);
    const __m256i pk = _mm256_setr_epi8(0, 4, 8, 12, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 0, 4, 8, 12, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1);
    uint8_t bqt[KT][MS * MS];
    for (int t = 0; t < k; t++) for (int i = 0; i < TP; i++) { const int p = MP(i); bqt[t][p] = bq_tab[m[t][1][p]]; }
    for (int b = 0; b < 16; b++) {
        int act = 0; for (int t = 0; t < k; t++) act |= (!z[t][0][b]) << (2 * t) | (!z[t][2][b]) << (2 * t + 1);
        if (!act) continue;
        uint64_t ab = 0; for (int l = 0; l < 8; l++) if (act >> l & 1) ab |= 0xffull << (8 * l);
        const __m256i av = _mm256_cvtepi8_epi32(_mm_cvtsi64_si128((long long)ab));
        for (int j = 0; j < 16; j++) {
            const int i = BI(b, j), p = MP(i);
            const __m256i a = _mm256_add_epi32(_mm256_add_epi32(_mm256_cvtepu8_epi32(_mm_cvtsi64_si128((long long)M[p - 1])), _mm256_cvtepu8_epi32(_mm_cvtsi64_si128((long long)M[p - MS]))),
                                               _mm256_srli_epi32(_mm256_cvtepu8_epi32(_mm_cvtsi64_si128((long long)M[p - MS - 1])), 1));
            uint64_t bq = 0; for (int t = 0; t < k; t++) bq |= (uint64_t)bqt[t][p] * (0x101ull << (16 * t));
            const __m256i ctx = _mm256_add_epi32(_mm256_slli_epi32(_mm256_cvtepu8_epi32(_mm_cvtsi64_si128((long long)bq)), 4),
                                                 _mm256_and_si256(_mm256_i32gather_epi32((const int *)hq_pad, a, 1), kff));
            const __m256i sl = _mm256_and_si256(X, k4095);
            const __m256i sv = _mm256_and_si256(_mm256_i32gather_epi32((const int *)c->slut, _mm256_or_si256(_mm256_slli_epi32(ctx, 12), sl), 1), kff);
            const __m256i fi = _mm256_or_si256(_mm256_slli_epi32(ctx, 4), sv);
            const __m256i fe = _mm256_i32gather_epi32((const int *)c->fcum, fi, 4);
            const __m256i Xn = _mm256_sub_epi32(_mm256_add_epi32(_mm256_mullo_epi32(_mm256_and_si256(fe, kffff), _mm256_srli_epi32(X, 12)), sl), _mm256_srli_epi32(fe, 16));
            X = _mm256_blendv_epi8(X, Xn, av);
            const __m256i need = _mm256_and_si256(_mm256_cmpeq_epi32(_mm256_srli_epi32(X, 16), zero), av);
            const int nm = _mm256_movemask_ps(_mm256_castsi256_ps(need));
            if (nm) {
                const int nlo = __builtin_popcount((unsigned)nm & 15);
                __m128i lo = _mm_shuffle_epi8(_mm_loadl_epi64((const __m128i *)mp), _mm_loadu_si128((const __m128i *)rn4[nm & 15]));
                __m128i hi = _mm_shuffle_epi8(_mm_loadl_epi64((const __m128i *)(mp + 2 * nlo)), _mm_loadu_si128((const __m128i *)rn4[nm >> 4]));
                const __m256i w = _mm256_inserti128_si256(_mm256_castsi128_si256(lo), hi, 1);
                X = _mm256_blendv_epi8(X, _mm256_or_si256(_mm256_slli_epi32(X, 16), w), need);
                mp += 2 * __builtin_popcount((unsigned)nm);
            }
            const __m256i sp = _mm256_shuffle_epi8(sv, pk);
            const uint64_t sw = ((uint64_t)(uint32_t)_mm256_extract_epi32(sp, 0) | (uint64_t)(uint32_t)_mm256_extract_epi32(sp, 4) << 32) & ab;
            const uint64_t mw = (uint64_t)_mm_cvtsi128_si64(_mm_shuffle_epi8(msv, _mm_cvtsi64_si128((long long)sw))) & ab;
            M[p] = mw;
            for (int t = 0; t < k; t++) { r[t][0][i] = (uint8_t)(sw >> (16 * t)); r[t][2][i] = (uint8_t)(sw >> (16 * t + 8)); }
            uint32_t fl[8]; _mm256_storeu_si256((__m256i *)fl, fi);
            for (int bb = act; bb; bb &= bb - 1) cf[fl[__builtin_ctz((unsigned)bb)]]++;
        }
    }
    const __m256i perm_out = _mm256_setr_epi32(0, 2, 4, 6, 1, 3, 5, 7);
    _mm256_storeu_si256((__m256i *)x, _mm256_permutevar8x32_epi32(X, perm_out)); *mpp = mp;
    for (int i = 0; i < TP; i++) { const int p = MP(i); const uint64_t v = M[p]; for (int t = 0; t < k; t++) { m[t][0][p] = (uint8_t)(v >> (16 * t)); m[t][2][p] = (uint8_t)(v >> (16 * t + 8)); } }
}
#endif
/* decoder: MSB symbols of a group'''
rep('\n/* decoder: MSB symbols of a group', KERNELS)

# dispatch inside the group decoder (unchecked path only)
rep('''    for (int b = 0; b < 16; b++)
        for (int j = 0; j < 16; j++) {
            const int i = BI(b, j), p = MP(i);
            for (int t = 0; t < k; t++)
                if (!z[t][1][b]) { const int s = dsym(c, cnt, &x[t], &mp, end, &bad, ctx_p(m[t][1], 0, p), checked); r[t][1][i] = (uint8_t)s; m[t][1][p] = msym_tab[s]; }
        }''', '''#if defined(__AVX2__)
    if (!checked && (simd_mode & 1)) g1_simd(c, cnt, x, &mp, r, m, z, k); else
#endif
    for (int b = 0; b < 16; b++)
        for (int j = 0; j < 16; j++) {
            const int i = BI(b, j), p = MP(i);
            for (int t = 0; t < k; t++)
                if (!z[t][1][b]) { const int s = dsym(c, cnt, &x[t], &mp, end, &bad, ctx_p(m[t][1], 0, p), checked); r[t][1][i] = (uint8_t)s; m[t][1][p] = msym_tab[s]; }
        }''')
rep('''    for (int b = 0; b < 16; b++)
        for (int j = 0; j < 16; j++) {
            const int i = BI(b, j), p = MP(i);
            for (int t = 0; t < k; t++) {
                const int bq = bq_tab[m[t][1][p]];''', '''#if defined(__AVX2__)
    if (!checked && (simd_mode & 2)) g02_simd(c, cnt, x, &mp, r, m, z, k); else
#endif
    for (int b = 0; b < 16; b++)
        for (int j = 0; j < 16; j++) {
            const int i = BI(b, j), p = MP(i);
            for (int t = 0; t < k; t++) {
                const int bq = bq_tab[m[t][1][p]];''')
open(p, 'w').write(s)
print('patched', p)
