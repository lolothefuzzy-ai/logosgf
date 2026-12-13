/*
 * Out-of-repo C11 Rectangular GF Kernel Prototype (rect_gf_bench.c)
 * Compiles to rect_gf_bench.dll with /O2 /W4 /WX /arch:AVX2.
 * Generalizes GF(16) / GF(8) / SWAR GF(4) / SWAR GF(2) outer-product kernels
 * from fixed N x N squares to arbitrary R x C rectangles (R, C in {4, 8, 16})
 * and compares Square-Only {16x16, 4x(8x8)} vs Rectangular {+ 2x(8x16), 2x(16x8),
 * 4x(4x16), 4x(16x4)} on real video frames/planes with full bit-exact decode!
 */

#if !defined(_MSC_VER) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include <stdlib.h>

#ifdef _MSC_VER
#define EXPORT_FN __declspec(dllexport)
#include <windows.h>
static double now_sec(void) {
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)f.QuadPart;
}
#else
#define EXPORT_FN
#include <time.h>
static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}
#endif

static uint8_t GF8_M[8][8], GF8_PAR[8][8], GF8_INV[8];
static uint8_t GF16_M[16][16], GF16_INV[16];
static const uint8_t PAR3[8]  = { 0,1,1,0, 1,0,0,1 };
static const uint8_t PAR4[16] = { 0,1,1,0, 1,0,0,1, 1,0,0,1, 0,1,1,0 };
static const uint8_t GF4_M[4][4] = { {0,0,0,0}, {0,1,2,3}, {0,2,3,1}, {0,3,1,2} };
static const uint8_t GF4_I[4]    = { 0, 1, 3, 2 };
static bool READY = false;

static void init_tables(void) {
    if (READY) return;
    for (int a = 0; a < 8; a++) {
        for (int b = 0; b < 8; b++) {
            uint8_t x = (uint8_t)a, y = (uint8_t)b, r = 0;
            for (int i = 0; i < 3; i++) {
                if (y & 1u) r ^= x;
                uint8_t hi = x & 4u;
                x = (uint8_t)((x << 1) & 7u);
                if (hi) x ^= 3u;
                y >>= 1;
            }
            GF8_M[a][b] = r;
            GF8_PAR[a][b] = (uint8_t)((r << 1) | PAR3[r]);
            if (r == 1u) GF8_INV[a] = (uint8_t)b;
        }
    }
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
            if (r == 1u) GF16_INV[a] = (uint8_t)b;
        }
    }
    READY = true;
}

static inline size_t mask_bytes(int cnt) { return (size_t)((cnt + 7) >> 3); }
static inline void write_mask16(uint8_t *dst, uint16_t m, size_t nb) {
    dst[0] = (uint8_t)(m & 0xFFu);
    if (nb > 1u) dst[1] = (uint8_t)(m >> 8);
}
static inline uint16_t read_mask16(const uint8_t *src, size_t nb) {
    return (nb > 1u) ? (uint16_t)(src[0] | ((uint16_t)src[1] << 8)) : (uint16_t)src[0];
}

/* ---- Arbitrary R x C Bitplane (R, C <= 16) ---- */
static uint8_t enc_rect_bp(const uint8_t *bp, int R, int C, uint8_t *out, size_t *out_len) {
    int n = R * C;
    bool all0 = true, all1 = true;
    for (int i = 0; i < n; i++) { if (bp[i]) all0 = false; else all1 = false; }
    if (all0) { *out_len = 0; return 0u; }
    if (all1) { *out_len = 0; return 1u; }

    size_t rb = mask_bytes(R), cb = mask_bytes(C);

    /* XOR: R[r] ^ C[c] */
    uint16_t rm = 0, cm = 0;
    for (int c = 0; c < C; c++) if (bp[c]) cm |= (uint16_t)(1u << c);
    bool ok = true;
    for (int r = 1; r < R && ok; r++) {
        uint8_t d = (uint8_t)(bp[r * C] ^ bp[0]);
        if (d) rm |= (uint16_t)(1u << r);
        for (int c = 1; c < C; c++) if ((uint8_t)(bp[r * C + c] ^ bp[c]) != d) { ok = false; break; }
    }
    if (ok) {
        write_mask16(out, rm, rb);
        write_mask16(out + rb, cm, cb);
        *out_len = rb + cb;
        return 2u;
    }

    /* AND: R[r] & C[c] */
    int fz = -1;
    for (int r = 0; r < R && fz < 0; r++)
        for (int c = 0; c < C; c++) if (bp[r * C + c]) { fz = r; break; }
    rm = 0; cm = 0;
    for (int c = 0; c < C; c++) if (bp[fz * C + c]) cm |= (uint16_t)(1u << c);
    ok = true;
    for (int r = 0; r < R && ok; r++) {
        bool row0 = true;
        for (int c = 0; c < C; c++) if (bp[r * C + c]) { row0 = false; break; }
        if (!row0) {
            rm |= (uint16_t)(1u << r);
            for (int c = 0; c < C; c++) if (bp[r * C + c] != bp[fz * C + c]) { ok = false; break; }
        }
    }
    if (ok) {
        write_mask16(out, rm, rb);
        write_mask16(out + rb, cm, cb);
        *out_len = rb + cb;
        return 3u;
    }

    size_t nb = mask_bytes(n);
    memset(out, 0, nb);
    for (int i = 0; i < n; i++) if (bp[i]) out[i >> 3] |= (uint8_t)(1u << (i & 7));
    *out_len = nb;
    return 4u;
}

static bool dec_rect_bp(uint8_t mode, const uint8_t *in, size_t max_len, int R, int C, uint8_t *bp, size_t *used) {
    int n = R * C;
    if (mode == 0u) { memset(bp, 0, (size_t)n); *used = 0; return true; }
    if (mode == 1u) { memset(bp, 1, (size_t)n); *used = 0; return true; }
    if (mode == 2u || mode == 3u) {
        size_t rb = mask_bytes(R), cb = mask_bytes(C), need = rb + cb;
        if (max_len < need) return false;
        uint16_t rm = read_mask16(in, rb), cm = read_mask16(in + rb, cb);
        for (int r = 0; r < R; r++) {
            uint8_t rv = (uint8_t)((rm >> r) & 1u);
            for (int c = 0; c < C; c++) {
                uint8_t cv = (uint8_t)((cm >> c) & 1u);
                bp[r * C + c] = (mode == 2u) ? (uint8_t)(rv ^ cv) : (uint8_t)(rv & cv);
            }
        }
        *used = need; return true;
    }
    if (mode == 4u) {
        size_t nb = mask_bytes(n);
        if (max_len < nb) return false;
        for (int i = 0; i < n; i++) bp[i] = (uint8_t)((in[i >> 3] >> (i & 7)) & 1u);
        *used = nb; return true;
    }
    return false;
}

static size_t pack_2bit(const uint8_t *v, int n, uint8_t *out) {
    size_t nb = (size_t)((n + 3) >> 2);
    memset(out, 0, nb);
    for (int i = 0; i < n; i++) out[i >> 2] |= (uint8_t)((v[i] & 3u) << ((i & 3) * 2));
    return nb;
}
static void unpack_2bit(const uint8_t *in, int n, uint8_t *v) {
    for (int i = 0; i < n; i++) v[i] = (uint8_t)((in[i >> 2] >> ((i & 3) * 2)) & 3u);
}

static size_t pack_3bit(const uint8_t *v, int n, uint8_t *out) {
    size_t nb = (size_t)((n * 3 + 7) >> 3);
    size_t pos = 0; uint32_t acc = 0; int abits = 0;
    for (int i = 0; i < n; i++) {
        acc |= ((uint32_t)(v[i] & 7u)) << abits;
        abits += 3;
        while (abits >= 8) { out[pos++] = (uint8_t)(acc & 0xFFu); acc >>= 8; abits -= 8; }
    }
    if (abits > 0) out[pos++] = (uint8_t)(acc & 0xFFu);
    return nb;
}
static void unpack_3bit(const uint8_t *in, int n, uint8_t *v) {
    size_t pos = 0; uint32_t acc = 0; int abits = 0;
    for (int i = 0; i < n; i++) {
        while (abits < 3) { acc |= ((uint32_t)in[pos++]) << abits; abits += 8; }
        v[i] = (uint8_t)(acc & 7u);
        acc >>= 3; abits -= 3;
    }
}

static size_t pack_4bit(const uint8_t *v, int n, uint8_t *out) {
    size_t nb = (size_t)((n + 1) >> 1);
    for (int i = 0; i < n; i += 2) {
        uint8_t hi = v[i] & 15u, lo = (i + 1 < n) ? (v[i + 1] & 15u) : 0u;
        out[i >> 1] = (uint8_t)((hi << 4) | lo);
    }
    return nb;
}
static void unpack_4bit(const uint8_t *in, int n, uint8_t *v) {
    for (int i = 0; i < n; i++) {
        uint8_t b = in[i >> 1];
        v[i] = (i & 1) ? (b & 15u) : (b >> 4);
    }
}

/* ---- Arbitrary R x C GF(4), GF(8), GF(16) Planes ---- */
static uint8_t enc_rect_gf4(const uint8_t *m, int R, int C, uint8_t *out, size_t *out_len) {
    int n = R * C;
    bool ok = true;
    for (int i = 1; i < n; i++) if (m[i] != m[0]) { ok = false; break; }
    if (ok) { out[0] = m[0]; *out_len = 1; return 0u; }

    uint8_t Rv[16], Cv[16], vec[32];
    for (int c = 0; c < C; c++) Cv[c] = m[c];
    Rv[0] = 0; ok = true;
    for (int r = 1; r < R && ok; r++) {
        uint8_t d = (uint8_t)(m[r * C] ^ m[0]); Rv[r] = d;
        for (int c = 1; c < C; c++) if ((uint8_t)(m[r * C + c] ^ m[c]) != d) { ok = false; break; }
    }
    if (ok) {
        memcpy(vec, Rv, (size_t)R); memcpy(vec + R, Cv, (size_t)C);
        *out_len = pack_2bit(vec, R + C, out);
        return 1u;
    }

    int piv = -1;
    for (int i = 0; i < n; i++) if (m[i]) { piv = i; break; }
    if (piv >= 0) {
        int pr = piv / C, pc = piv % C;
        uint8_t inv = GF4_I[m[piv]];
        for (int c = 0; c < C; c++) Cv[c] = m[pr * C + c];
        for (int r = 0; r < R; r++) Rv[r] = GF4_M[m[r * C + pc]][inv];
        ok = true;
        for (int r = 0; r < R && ok; r++)
            for (int c = 0; c < C; c++) if (GF4_M[Rv[r]][Cv[c]] != m[r * C + c]) { ok = false; break; }
        if (ok) {
            memcpy(vec, Rv, (size_t)R); memcpy(vec + R, Cv, (size_t)C);
            *out_len = pack_2bit(vec, R + C, out);
            return 2u;
        }
    }

    *out_len = pack_2bit(m, n, out);
    return 3u;
}

static bool dec_rect_gf4(uint8_t mode, const uint8_t *in, size_t max_len, int R, int C, uint8_t *m, size_t *used) {
    int n = R * C;
    if (mode == 0u) { if (max_len < 1u) return false; memset(m, in[0] & 3u, (size_t)n); *used = 1u; return true; }
    if (mode == 1u || mode == 2u) {
        size_t need = (size_t)((R + C + 3) >> 2);
        if (max_len < need) return false;
        uint8_t vec[32];
        unpack_2bit(in, R + C, vec);
        const uint8_t *Rv = vec, *Cv = vec + R;
        for (int r = 0; r < R; r++)
            for (int c = 0; c < C; c++)
                m[r * C + c] = (mode == 1u) ? (uint8_t)(Rv[r] ^ Cv[c]) : GF4_M[Rv[r]][Cv[c]];
        *used = need; return true;
    }
    if (mode == 3u) {
        size_t need = (size_t)((n + 3) >> 2);
        if (max_len < need) return false;
        unpack_2bit(in, n, m);
        *used = need; return true;
    }
    return false;
}

static uint8_t enc_rect_gf8(const uint8_t *m, int R, int C, uint8_t *out, size_t *out_len) {
    int n = R * C;
    bool ok = true;
    for (int i = 1; i < n; i++) if (m[i] != m[0]) { ok = false; break; }
    if (ok) { out[0] = m[0]; *out_len = 1; return 0u; }

    uint8_t Rv[16], Cv[16], vec[32];
    for (int c = 0; c < C; c++) Cv[c] = m[c];
    Rv[0] = 0; ok = true;
    for (int r = 1; r < R && ok; r++) {
        uint8_t d = (uint8_t)(m[r * C] ^ m[0]); Rv[r] = d;
        for (int c = 1; c < C; c++) if ((uint8_t)(m[r * C + c] ^ m[c]) != d) { ok = false; break; }
    }
    if (ok) {
        memcpy(vec, Rv, (size_t)R); memcpy(vec + R, Cv, (size_t)C);
        *out_len = pack_3bit(vec, R + C, out);
        return 1u;
    }

    int piv = -1;
    for (int i = 0; i < n; i++) if (m[i]) { piv = i; break; }
    if (piv >= 0) {
        int pr = piv / C, pc = piv % C;
        uint8_t inv = GF8_INV[m[piv]];
        for (int c = 0; c < C; c++) Cv[c] = m[pr * C + c];
        for (int r = 0; r < R; r++) Rv[r] = GF8_M[m[r * C + pc]][inv];
        ok = true;
        for (int r = 0; r < R && ok; r++)
            for (int c = 0; c < C; c++) if (GF8_M[Rv[r]][Cv[c]] != m[r * C + c]) { ok = false; break; }
        if (ok) {
            memcpy(vec, Rv, (size_t)R); memcpy(vec + R, Cv, (size_t)C);
            *out_len = pack_3bit(vec, R + C, out);
            return 2u;
        }
    }

    *out_len = pack_3bit(m, n, out);
    return 4u;
}

static bool dec_rect_gf8(uint8_t mode, const uint8_t *in, size_t max_len, int R, int C, uint8_t *m, size_t *used) {
    int n = R * C;
    if (mode == 0u) { if (max_len < 1u) return false; memset(m, in[0] & 7u, (size_t)n); *used = 1u; return true; }
    if (mode == 1u || mode == 2u) {
        size_t need = (size_t)(((R + C) * 3 + 7) >> 3);
        if (max_len < need) return false;
        uint8_t vec[32];
        unpack_3bit(in, R + C, vec);
        const uint8_t *Rv = vec, *Cv = vec + R;
        for (int r = 0; r < R; r++)
            for (int c = 0; c < C; c++)
                m[r * C + c] = (mode == 1u) ? (uint8_t)(Rv[r] ^ Cv[c]) : GF8_M[Rv[r]][Cv[c]];
        *used = need; return true;
    }
    if (mode == 4u) {
        size_t need = (size_t)((n * 3 + 7) >> 3);
        if (max_len < need) return false;
        unpack_3bit(in, n, m);
        *used = need; return true;
    }
    return false;
}

static size_t enc_rect_gf16(const uint8_t *nib, int R, int C, uint8_t *out) {
    int n = R * C;
    bool ok = true;
    for (int i = 1; i < n; i++) if (nib[i] != nib[0]) { ok = false; break; }
    if (ok) { out[0] = 0u; out[1] = nib[0]; return 2u; }

    uint8_t best_buf[160], tmp[160];
    size_t best_len = 1u + pack_4bit(nib, n, best_buf + 1);
    best_buf[0] = 9u;

    uint8_t Rv[16], Cv[16], vec[32];
    for (int c = 0; c < C; c++) Cv[c] = nib[c];
    Rv[0] = 0; ok = true;
    for (int r = 1; r < R && ok; r++) {
        uint8_t d = (uint8_t)(nib[r * C] ^ nib[0]); Rv[r] = d;
        for (int c = 1; c < C; c++) if ((uint8_t)(nib[r * C + c] ^ nib[c]) != d) { ok = false; break; }
    }
    if (ok) {
        memcpy(vec, Rv, (size_t)R); memcpy(vec + R, Cv, (size_t)C);
        size_t vl = pack_4bit(vec, R + C, tmp + 1);
        if (1u + vl < best_len) {
            out[0] = 1u; memcpy(out + 1, tmp + 1, vl);
            return 1u + vl;
        }
    }

    int piv = -1;
    for (int i = 0; i < n; i++) if (nib[i]) { piv = i; break; }
    if (piv >= 0) {
        int pr = piv / C, pc = piv % C;
        uint8_t inv = GF16_INV[nib[piv]];
        for (int c = 0; c < C; c++) Cv[c] = nib[pr * C + c];
        for (int r = 0; r < R; r++) Rv[r] = GF16_M[nib[r * C + pc]][inv];
        ok = true;
        for (int r = 0; r < R && ok; r++)
            for (int c = 0; c < C; c++) if (GF16_M[Rv[r]][Cv[c]] != nib[r * C + c]) { ok = false; break; }
        if (ok) {
            memcpy(vec, Rv, (size_t)R); memcpy(vec + R, Cv, (size_t)C);
            size_t vl = pack_4bit(vec, R + C, tmp + 1);
            if (1u + vl < best_len) {
                out[0] = 2u; memcpy(out + 1, tmp + 1, vl);
                return 1u + vl;
            }
        }
    }

    /* Downward GF(16) -> GF(8) + 1b Catalyst */
    for (int fmode = 0; fmode < 2; fmode++) {
        uint8_t cat[256], g8[256];
        for (int i = 0; i < n; i++) {
            uint8_t v = nib[i];
            if (fmode == 0) { cat[i] = v >> 3; g8[i] = v & 7u; }
            else            { cat[i] = PAR4[v]; g8[i] = v >> 1; }
        }
        size_t l_cat = 0, l_g8 = 0;
        uint8_t m_cat = enc_rect_bp(cat, R, C, tmp + 2, &l_cat);
        uint8_t m_g8  = enc_rect_gf8(g8, R, C, tmp + 2 + l_cat, &l_g8);
        size_t tot = 2u + l_cat + l_g8;
        if (tot < best_len) {
            tmp[0] = (uint8_t)(4 + fmode);
            tmp[1] = (uint8_t)((m_cat << 4) | m_g8);
            memcpy(best_buf, tmp, tot);
            best_len = tot;
        }
    }

    /* Downward SWAR GF(4) x GF(4) */
    for (int smode = 0; smode < 2; smode++) {
        uint8_t p0[256], p1[256];
        for (int i = 0; i < n; i++) {
            uint8_t v = nib[i];
            if (smode == 0) { p0[i] = v >> 2; p1[i] = v & 3u; }
            else            { p0[i] = (uint8_t)(((v >> 3) << 1) | PAR4[v]); p1[i] = (uint8_t)((v >> 1) & 3u); }
        }
        size_t l0 = 0, l1 = 0;
        uint8_t m0 = enc_rect_gf4(p0, R, C, tmp + 2, &l0);
        uint8_t m1 = enc_rect_gf4(p1, R, C, tmp + 2 + l0, &l1);
        size_t tot = 2u + l0 + l1;
        if (tot < best_len) {
            tmp[0] = (uint8_t)(6 + smode);
            tmp[1] = (uint8_t)((m0 << 4) | m1);
            memcpy(best_buf, tmp, tot);
            best_len = tot;
        }
    }

    /* Full 4 x Rectangular Bitplanes */
    {
        uint16_t modes = 0;
        size_t pos = 3;
        uint8_t bp[256];
        for (int bit = 0; bit < 4; bit++) {
            for (int i = 0; i < n; i++) bp[i] = (uint8_t)((nib[i] >> bit) & 1u);
            size_t lb = 0;
            uint8_t mb = enc_rect_bp(bp, R, C, tmp + pos, &lb);
            modes |= (uint16_t)((uint16_t)mb << (bit * 3));
            pos += lb;
        }
        if (pos < best_len) {
            tmp[0] = 8u;
            tmp[1] = (uint8_t)(modes & 0xFFu);
            tmp[2] = (uint8_t)(modes >> 8);
            memcpy(best_buf, tmp, pos);
            best_len = pos;
        }
    }

    memcpy(out, best_buf, best_len);
    return best_len;
}

static bool dec_rect_gf16(const uint8_t *in, size_t max_len, int R, int C, uint8_t *nib, size_t *used) {
    if (max_len < 1u) return false;
    int n = R * C;
    uint8_t tag = in[0];
    if (tag == 0u) {
        if (max_len < 2u) return false;
        memset(nib, in[1] & 15u, (size_t)n);
        *used = 2u; return true;
    }
    if (tag == 9u) {
        size_t nb = (size_t)((n + 1) >> 1);
        if (max_len < 1u + nb) return false;
        unpack_4bit(in + 1, n, nib);
        *used = 1u + nb; return true;
    }
    if (tag == 1u || tag == 2u) {
        size_t vl = (size_t)((R + C + 1) >> 1);
        if (max_len < 1u + vl) return false;
        uint8_t vec[32];
        unpack_4bit(in + 1, R + C, vec);
        const uint8_t *Rv = vec, *Cv = vec + R;
        for (int r = 0; r < R; r++)
            for (int c = 0; c < C; c++)
                nib[r * C + c] = (tag == 1u) ? (uint8_t)(Rv[r] ^ Cv[c]) : GF16_M[Rv[r]][Cv[c]];
        *used = 1u + vl; return true;
    }
    if (tag == 4u || tag == 5u) {
        if (max_len < 2u) return false;
        uint8_t m_cat = in[1] >> 4, m_g8 = in[1] & 15u;
        uint8_t cat[256], g8[256];
        size_t u1 = 0, u2 = 0;
        if (!dec_rect_bp(m_cat, in + 2, max_len - 2u, R, C, cat, &u1)) return false;
        if (!dec_rect_gf8(m_g8, in + 2 + u1, max_len - 2u - u1, R, C, g8, &u2)) return false;
        if (tag == 4u) for (int i = 0; i < n; i++) nib[i] = (uint8_t)((cat[i] << 3) | g8[i]);
        else           for (int i = 0; i < n; i++) nib[i] = (uint8_t)(GF8_PAR[1][g8[i]] ^ cat[i]);
        *used = 2u + u1 + u2; return true;
    }
    if (tag == 6u || tag == 7u) {
        if (max_len < 2u) return false;
        uint8_t m0 = in[1] >> 4, m1 = in[1] & 15u;
        uint8_t p0[256], p1[256];
        size_t u1 = 0, u2 = 0;
        if (!dec_rect_gf4(m0, in + 2, max_len - 2u, R, C, p0, &u1)) return false;
        if (!dec_rect_gf4(m1, in + 2 + u1, max_len - 2u - u1, R, C, p1, &u2)) return false;
        if (tag == 6u) for (int i = 0; i < n; i++) nib[i] = (uint8_t)((p0[i] << 2) | p1[i]);
        else           for (int i = 0; i < n; i++) {
            uint8_t c1 = p0[i] >> 1, c2 = p0[i] & 1u, v8 = (uint8_t)((c1 << 2) | p1[i]);
            nib[i] = (uint8_t)(GF8_PAR[1][v8] ^ c2);
        }
        *used = 2u + u1 + u2; return true;
    }
    if (tag == 8u) {
        if (max_len < 3u) return false;
        uint16_t modes = (uint16_t)(in[1] | ((uint16_t)in[2] << 8));
        memset(nib, 0, (size_t)n);
        size_t pos = 3;
        uint8_t bp[256];
        for (int bit = 0; bit < 4; bit++) {
            uint8_t mb = (uint8_t)((modes >> (bit * 3)) & 7u);
            size_t ub = 0;
            if (!dec_rect_bp(mb, in + pos, max_len - pos, R, C, bp, &ub)) return false;
            pos += ub;
            for (int i = 0; i < n; i++) if (bp[i]) nib[i] |= (uint8_t)(1u << bit);
        }
        *used = pos; return true;
    }
    return false;
}

/* Partition modes for a 16x16 nibble matrix:
 *   0: 1x (16x16)
 *   1: 4x (8x8)
 *   2: 2x (8x16)  -- horizontal split
 *   3: 2x (16x8)  -- vertical split
 *   4: 4x (4x16)  -- horizontal bands
 *   5: 4x (16x4)  -- vertical stripes
 */
static size_t enc_nibble_partition(const uint8_t nib[256], bool allow_rect, uint8_t *out, int *chosen_shape) {
    uint8_t best_buf[400], tmp[400], sub[256];
    size_t best_len = enc_rect_gf16(nib, 16, 16, best_buf);
    int best_s = 0;

    /* Shape 1: 4 x (8x8) */
    size_t lq = 0;
    for (int qy = 0; qy < 2; qy++) {
        for (int qx = 0; qx < 2; qx++) {
            for (int r = 0; r < 8; r++) memcpy(sub + r * 8, nib + (qy * 8 + r) * 16 + qx * 8, 8);
            lq += enc_rect_gf16(sub, 8, 8, tmp + lq);
        }
    }
    if (lq < best_len) { best_len = lq; memcpy(best_buf, tmp, lq); best_s = 1; }

    if (allow_rect) {
        /* Shape 2: 2 x (8x16) */
        size_t lh2 = enc_rect_gf16(nib, 8, 16, tmp);
        lh2 += enc_rect_gf16(nib + 8 * 16, 8, 16, tmp + lh2);
        if (lh2 < best_len) { best_len = lh2; memcpy(best_buf, tmp, lh2); best_s = 2; }

        /* Shape 3: 2 x (16x8) */
        size_t lv2 = 0;
        for (int qx = 0; qx < 2; qx++) {
            for (int r = 0; r < 16; r++) memcpy(sub + r * 8, nib + r * 16 + qx * 8, 8);
            lv2 += enc_rect_gf16(sub, 16, 8, tmp + lv2);
        }
        if (lv2 < best_len) { best_len = lv2; memcpy(best_buf, tmp, lv2); best_s = 3; }

        /* Shape 4: 4 x (4x16) */
        size_t lh4 = 0;
        for (int b = 0; b < 4; b++) lh4 += enc_rect_gf16(nib + b * 4 * 16, 4, 16, tmp + lh4);
        if (lh4 < best_len) { best_len = lh4; memcpy(best_buf, tmp, lh4); best_s = 4; }

        /* Shape 5: 4 x (16x4) */
        size_t lv4 = 0;
        for (int b = 0; b < 4; b++) {
            for (int r = 0; r < 16; r++) memcpy(sub + r * 4, nib + r * 16 + b * 4, 4);
            lv4 += enc_rect_gf16(sub, 16, 4, tmp + lv4);
        }
        if (lv4 < best_len) { best_len = lv4; memcpy(best_buf, tmp, lv4); best_s = 5; }
    }

    *chosen_shape = best_s;
    memcpy(out, best_buf, best_len);
    return best_len;
}

static bool dec_nibble_partition(const uint8_t *in, size_t max_len, int shape, uint8_t nib[256], size_t *used) {
    uint8_t sub[256];
    size_t pos = 0, u = 0;
    if (shape == 0) {
        if (!dec_rect_gf16(in, max_len, 16, 16, nib, &u)) return false;
        *used = u; return true;
    }
    if (shape == 1) {
        for (int qy = 0; qy < 2; qy++) {
            for (int qx = 0; qx < 2; qx++) {
                if (!dec_rect_gf16(in + pos, max_len - pos, 8, 8, sub, &u)) return false;
                pos += u;
                for (int r = 0; r < 8; r++) memcpy(nib + (qy * 8 + r) * 16 + qx * 8, sub + r * 8, 8);
            }
        }
        *used = pos; return true;
    }
    if (shape == 2) {
        if (!dec_rect_gf16(in, max_len, 8, 16, nib, &u)) return false;
        pos += u;
        if (!dec_rect_gf16(in + pos, max_len - pos, 8, 16, nib + 8 * 16, &u)) return false;
        *used = pos + u; return true;
    }
    if (shape == 3) {
        for (int qx = 0; qx < 2; qx++) {
            if (!dec_rect_gf16(in + pos, max_len - pos, 16, 8, sub, &u)) return false;
            pos += u;
            for (int r = 0; r < 16; r++) memcpy(nib + r * 16 + qx * 8, sub + r * 8, 8);
        }
        *used = pos; return true;
    }
    if (shape == 4) {
        for (int b = 0; b < 4; b++) {
            if (!dec_rect_gf16(in + pos, max_len - pos, 4, 16, nib + b * 4 * 16, &u)) return false;
            pos += u;
        }
        *used = pos; return true;
    }
    if (shape == 5) {
        for (int b = 0; b < 4; b++) {
            if (!dec_rect_gf16(in + pos, max_len - pos, 16, 4, sub, &u)) return false;
            pos += u;
            for (int r = 0; r < 16; r++) memcpy(nib + r * 16 + b * 4, sub + r * 4, 4);
        }
        *used = pos; return true;
    }
    return false;
}

typedef struct {
    uint64_t raw_bytes;
    uint64_t comp_bytes;
    double   enc_mbs;
    double   dec_mbs;
    uint64_t shape_counts[6];
    int      exact;
} rect_gf_report_t;

/* Benchmarks Square vs Rectangular GF (with optional Gray-code) across a flat W x H plane,
 * runs full encode + full decode, and verifies bit-exact equality via memcmp. */
EXPORT_FN int bench_plane_gf_shapes(
    const uint8_t *plane, int W, int H, int allow_rect, int allow_gray, rect_gf_report_t *rep
) {
    init_tables();
    if (!plane || W <= 0 || H <= 0 || !rep) return 0;
    memset(rep, 0, sizeof(*rep));
    int mw = (W + 15) / 16, mh = (H + 15) / 16;
    size_t n_tiles = (size_t)mw * (size_t)mh;
    uint8_t *tiles = (uint8_t *)malloc(n_tiles * 256u);
    uint8_t *dec_tiles = (uint8_t *)malloc(n_tiles * 256u);
    uint8_t *stream = (uint8_t *)malloc(n_tiles * 340u + 64u);
    if (!tiles || !dec_tiles || !stream) { free(tiles); free(dec_tiles); free(stream); return 0; }

    for (int ty = 0; ty < mh; ty++) {
        for (int tx = 0; tx < mw; tx++) {
            uint8_t *td = tiles + ((size_t)ty * (size_t)mw + (size_t)tx) * 256u;
            for (int r = 0; r < 16; r++) {
                int sy = (ty * 16 + r < H) ? (ty * 16 + r) : (H - 1);
                const uint8_t *row = plane + (size_t)sy * (size_t)W;
                for (int c = 0; c < 16; c++) {
                    int sx = (tx * 16 + c < W) ? (tx * 16 + c) : (W - 1);
                    td[r * 16 + c] = row[sx];
                }
            }
        }
    }

    double t0 = now_sec();
    size_t pos = 0;
    for (size_t t = 0; t < n_tiles; t++) {
        const uint8_t *src = tiles + t * 256u;
        uint8_t hi[256], lo[256], bhi[360], blo[360];
        uint8_t best_tile[520];
        size_t best_tot = 260u;
        int best_s_hi = 0, best_s_lo = 0;

        for (int g = 0; g <= (allow_gray ? 1 : 0); g++) {
            for (int i = 0; i < 256; i++) {
                uint8_t v = g ? (uint8_t)(src[i] ^ (src[i] >> 1)) : src[i];
                hi[i] = v >> 4;
                lo[i] = v & 15u;
            }
            int sh = 0, sl = 0;
            size_t lh = enc_nibble_partition(hi, allow_rect != 0, bhi, &sh);
            size_t ll = enc_nibble_partition(lo, allow_rect != 0, blo, &sl);
            if (1u + lh + ll < best_tot) {
                best_tot = 1u + lh + ll;
                best_tile[0] = (uint8_t)(((g & 1) << 6) | ((sh & 7) << 3) | (sl & 7));
                memcpy(best_tile + 1, bhi, lh);
                memcpy(best_tile + 1 + lh, blo, ll);
                best_s_hi = sh; best_s_lo = sl;
            }
        }
        rep->shape_counts[best_s_hi]++;
        rep->shape_counts[best_s_lo]++;
        memcpy(stream + pos, best_tile, best_tot);
        pos += best_tot;
    }
    double t1 = now_sec();

    double t2 = now_sec();
    size_t dpos = 0;
    bool ok = true;
    for (size_t t = 0; t < n_tiles; t++) {
        if (dpos >= pos) { ok = false; break; }
        uint8_t hdr = stream[dpos++];
        bool gray = (hdr & 0x40u) != 0;
        int sh = (hdr >> 3) & 7;
        int sl = hdr & 7;
        uint8_t hi[256], lo[256];
        size_t u = 0;
        if (!dec_nibble_partition(stream + dpos, pos - dpos, sh, hi, &u)) { ok = false; break; }
        dpos += u;
        if (!dec_nibble_partition(stream + dpos, pos - dpos, sl, lo, &u)) { ok = false; break; }
        dpos += u;
        uint8_t *dst = dec_tiles + t * 256u;
        for (int i = 0; i < 256; i++) {
            uint8_t v = (uint8_t)((hi[i] << 4) | lo[i]);
            if (gray) {
                v ^= v >> 4; v ^= v >> 2; v ^= v >> 1;
            }
            dst[i] = v;
        }
    }
    double t3 = now_sec();

    if (ok && dpos == pos && memcmp(tiles, dec_tiles, n_tiles * 256u) == 0) rep->exact = 1;
    else rep->exact = 0;

    rep->raw_bytes = (uint64_t)W * (uint64_t)H;
    rep->comp_bytes = pos;
    double raw_mb = (double)rep->raw_bytes / (1024.0 * 1024.0);
    rep->enc_mbs = raw_mb / ((t1 - t0) > 1e-6 ? (t1 - t0) : 1e-6);
    rep->dec_mbs = raw_mb / ((t3 - t2) > 1e-6 ? (t3 - t2) : 1e-6);

    free(tiles); free(dec_tiles); free(stream);
    return rep->exact;
}
