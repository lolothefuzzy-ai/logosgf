#include "tile_fold.h"
#include "bitstream.h"
#include "gf_math.h"
#include "predictors.h"
#include <string.h>

static const uint8_t PAR4_LUT[16] = { 0,1,1,0, 1,0,0,1, 1,0,0,1, 0,1,1,0 };
static const uint8_t GF4_MUL_LUT[4][4] = { {0,0,0,0}, {0,1,2,3}, {0,2,3,1}, {0,3,1,2} };
static const uint8_t GF4_INV_LUT[4] = { 0, 1, 3, 2 };

/* ============================================================================
 * SPATIAL PREDICTORS ON 16x16 TILE (0=NONE, 1=LEFT, 2=TOP, 3=MED)
 * ============================================================================ */

void logos_pred16_fwd(const uint8_t in[256], uint8_t pred_id, uint8_t out[256]) {
    out[0] = in[0];
    if (pred_id == 0u) {
        memcpy(out + 1, in + 1, 255);
        return;
    }
    if (pred_id == 1u) {
        for (int i = 1; i < 256; i++) out[i] = logos_zz8_enc((uint8_t)(in[i] - in[i - 1]));
        return;
    }
    if (pred_id == 2u) {
        for (int c = 1; c < 16; c++) out[c] = logos_zz8_enc((uint8_t)(in[c] - in[c - 1]));
        for (int r = 1; r < 16; r++) {
            for (int c = 0; c < 16; c++) {
                out[r * 16 + c] = logos_zz8_enc((uint8_t)(in[r * 16 + c] - in[(r - 1) * 16 + c]));
            }
        }
        return;
    }
    for (int c = 1; c < 16; c++) out[c] = logos_zz8_enc((uint8_t)(in[c] - in[c - 1]));
    for (int r = 1; r < 16; r++) {
        out[r * 16] = logos_zz8_enc((uint8_t)(in[r * 16] - in[(r - 1) * 16]));
        for (int c = 1; c < 16; c++) {
            uint8_t p = logos_med_p(in[r * 16 + c - 1], in[(r - 1) * 16 + c], in[(r - 1) * 16 + c - 1]);
            out[r * 16 + c] = logos_zz8_enc((uint8_t)(in[r * 16 + c] - p));
        }
    }
}

void logos_pred16_inv(const uint8_t in[256], uint8_t pred_id, uint8_t out[256]) {
    out[0] = in[0];
    if (pred_id == 0u) {
        memcpy(out + 1, in + 1, 255);
        return;
    }
    if (pred_id == 1u) {
        for (int i = 1; i < 256; i++) out[i] = (uint8_t)(out[i - 1] + logos_zz8_dec(in[i]));
        return;
    }
    if (pred_id == 2u) {
        for (int c = 1; c < 16; c++) out[c] = (uint8_t)(out[c - 1] + logos_zz8_dec(in[c]));
        for (int r = 1; r < 16; r++) {
            for (int c = 0; c < 16; c++) {
                out[r * 16 + c] = (uint8_t)(out[(r - 1) * 16 + c] + logos_zz8_dec(in[r * 16 + c]));
            }
        }
        return;
    }
    for (int c = 1; c < 16; c++) out[c] = (uint8_t)(out[c - 1] + logos_zz8_dec(in[c]));
    for (int r = 1; r < 16; r++) {
        out[r * 16] = (uint8_t)(out[(r - 1) * 16] + logos_zz8_dec(in[r * 16]));
        for (int c = 1; c < 16; c++) {
            uint8_t p = logos_med_p(out[r * 16 + c - 1], out[(r - 1) * 16 + c], out[(r - 1) * 16 + c - 1]);
            out[r * 16 + c] = (uint8_t)(p + logos_zz8_dec(in[r * 16 + c]));
        }
    }
}

uint8_t logos_select_pred16(const uint8_t in[256], uint64_t *best_energy_out) {
    uint64_t e0 = 0, e1 = 0, e2 = 0, e3 = 0;
    for (int c = 1; c < 16; c++) {
        uint8_t d = logos_zz8_enc((uint8_t)(in[c] - in[c - 1]));
        e0 += in[c]; e1 += d; e2 += d; e3 += d;
    }
    for (int r = 1; r < 16; r++) {
        uint8_t v0 = in[r * 16];
        uint8_t dt = logos_zz8_enc((uint8_t)(v0 - in[(r - 1) * 16]));
        uint8_t dl = logos_zz8_enc((uint8_t)(v0 - in[r * 16 - 1]));
        e0 += v0; e1 += dl; e2 += dt; e3 += dt;
        for (int c = 1; c < 16; c++) {
            uint8_t v = in[r * 16 + c], L = in[r * 16 + c - 1], T = in[(r - 1) * 16 + c], TL = in[(r - 1) * 16 + c - 1];
            e0 += v;
            e1 += logos_zz8_enc((uint8_t)(v - L));
            e2 += logos_zz8_enc((uint8_t)(v - T));
            e3 += logos_zz8_enc((uint8_t)(v - logos_med_p(L, T, TL)));
        }
    }
    uint8_t best_p = 3u;
    uint64_t best_e = e3;
    if (e1 < best_e) { best_e = e1; best_p = 1u; }
    if (e2 < best_e) { best_e = e2; best_p = 2u; }
    if (e0 < best_e) { best_e = e0; best_p = 0u; }
    if (best_energy_out) *best_energy_out = best_e;
    return best_p;
}

/* ============================================================================
 * SECTIONED 16x16 CLZ RICE & RLE-RICE
 * ============================================================================ */

size_t logos_enc_rice_256(const uint8_t d[256], uint8_t k, uint8_t *out, size_t cap) {
    if (cap < 2u) return cap + 1u;
    out[0] = d[0];
    logos_bw_t bw;
    logos_bw_init(&bw, out + 1, cap - 1u);
    uint32_t mask = (1u << k) - 1u;
    if (k > 0u) {
        for (int i = 1; i < 256; i++) logos_bw_put(&bw, d[i] & mask, (int)k);
    }
    for (int i = 1; i < 256; i++) {
        uint8_t z = d[i], q = (uint8_t)(z >> k);
        if (q < 15u) {
            if (q > 0u) logos_bw_put(&bw, (1u << q) - 1u, (int)q);
            logos_bw_put(&bw, 0u, 1);
        } else {
            logos_bw_put(&bw, 0x7FFFu, 15);
            logos_bw_put(&bw, z, 8);
        }
    }
    size_t n = 1u + logos_bw_flush(&bw);
    return bw.overflow ? (cap + 1u) : n;
}

bool logos_dec_rice_256(const uint8_t *in, size_t max_len, uint8_t k, uint8_t d[256], size_t *used) {
    if (max_len < 1u) return false;
    d[0] = in[0];
    const uint8_t *sp = in + 1;
    logos_br_t br;
    logos_br_init(&br, sp, max_len - 1u);
    if (k > 0u) {
        for (int i = 1; i < 256; i++) d[i] = (uint8_t)logos_br_get(&br, (int)k);
    } else {
        memset(d + 1, 0, 255);
    }
    for (int i = 1; i < 256; i++) {
        uint32_t q = logos_br_unary15(&br);
        if (q < 15u) d[i] = (uint8_t)((q << k) | d[i]);
        else         d[i] = (uint8_t)logos_br_get(&br, 8);
    }
    if (br.underflow) return false;
    size_t bits = (size_t)(br.ptr - sp) * 8u - (size_t)br.avail;
    *used = 1u + ((bits + 7u) / 8u);
    return (*used <= max_len);
}

size_t logos_enc_rle_rice_256(const uint8_t d[256], uint8_t k, uint8_t *out, size_t cap) {
    if (cap < 2u) return cap + 1u;
    out[0] = d[0];
    logos_bw_t bw;
    logos_bw_init(&bw, out + 1, cap - 1u);
    uint32_t mask = (1u << k) - 1u;
    int i = 1;
    while (i < 256) {
        if (d[i] == 0u) {
            int r = 1;
            while (i + r < 256 && d[i + r] == 0u && r < 64) r++;
            logos_bw_put(&bw, (uint32_t)(r - 1), 7);
            i += r;
        } else {
            uint8_t z = (uint8_t)(d[i] - 1u), q = (uint8_t)(z >> k);
            logos_bw_put(&bw, 1u, 1);
            if (q < 15u) {
                if (q > 0u) logos_bw_put(&bw, (1u << q) - 1u, (int)q);
                logos_bw_put(&bw, 0u, 1);
                if (k > 0u) logos_bw_put(&bw, z & mask, (int)k);
            } else {
                logos_bw_put(&bw, 0x7FFFu, 15);
                logos_bw_put(&bw, z, 8);
            }
            i++;
        }
    }
    size_t n = 1u + logos_bw_flush(&bw);
    return bw.overflow ? (cap + 1u) : n;
}

bool logos_dec_rle_rice_256(const uint8_t *in, size_t max_len, uint8_t k, uint8_t d[256], size_t *used) {
    if (max_len < 1u) return false;
    d[0] = in[0];
    const uint8_t *sp = in + 1;
    logos_br_t br;
    logos_br_init(&br, sp, max_len - 1u);
    int i = 1;
    while (i < 256) {
        uint32_t tag = logos_br_get(&br, 1);
        if (br.underflow) return false;
        if (tag == 0u) {
            int r = (int)logos_br_get(&br, 6) + 1;
            if (br.underflow) return false;
            if (i + r > 256) r = 256 - i;
            memset(d + i, 0, (size_t)r);
            i += r;
        } else {
            uint32_t q = logos_br_unary15(&br);
            uint8_t z = (q < 15u)
                ? (uint8_t)((q << k) | (k > 0u ? logos_br_get(&br, (int)k) : 0u))
                : (uint8_t)logos_br_get(&br, 8);
            if (br.underflow) return false;
            d[i++] = (uint8_t)(z + 1u);
        }
    }
    size_t bits = (size_t)(br.ptr - sp) * 8u - (size_t)br.avail;
    *used = 1u + ((bits + 7u) / 8u);
    return (*used <= max_len);
}

/* ============================================================================
 * QUAD-ADAPTIVE GF(16) -> GF(8) -> SWAR GF(4)xGF(4) -> SWAR 4xGF(2) CASCADE
 * ============================================================================ */

static uint8_t enc_bitplane(const uint8_t *bp, int N, uint8_t *out, size_t *out_len) {
    int n = N * N;
    bool all0 = true, all1 = true;
    for (int i = 0; i < n; i++) {
        if (bp[i]) all0 = false;
        else       all1 = false;
    }
    if (all0) { *out_len = 0; return 0u; }
    if (all1) { *out_len = 0; return 1u; }

    /* Rank-1 XOR: bp[r,c] == R[r] ^ C[c] */
    uint16_t rmask = 0, cmask = 0;
    for (int c = 0; c < N; c++) if (bp[c]) cmask |= (uint16_t)(1u << c);
    bool xor_ok = true;
    for (int r = 1; r < N && xor_ok; r++) {
        uint8_t d = (uint8_t)(bp[r * N] ^ bp[0]);
        if (d) rmask |= (uint16_t)(1u << r);
        for (int c = 1; c < N; c++) {
            if ((uint8_t)(bp[r * N + c] ^ bp[c]) != d) { xor_ok = false; break; }
        }
    }
    if (xor_ok) {
        if (N == 8) { out[0] = (uint8_t)rmask; out[1] = (uint8_t)cmask; *out_len = 2; }
        else        { logos_put_u16le(out, rmask); logos_put_u16le(out + 2, cmask); *out_len = 4; }
        return 2u;
    }

    /* Rank-1 AND: bp[r,c] == R[r] & C[c] */
    int first_nz = -1;
    for (int r = 0; r < N && first_nz < 0; r++) {
        for (int c = 0; c < N; c++) if (bp[r * N + c]) { first_nz = r; break; }
    }
    rmask = 0; cmask = 0;
    for (int c = 0; c < N; c++) if (bp[first_nz * N + c]) cmask |= (uint16_t)(1u << c);
    bool and_ok = true;
    for (int r = 0; r < N && and_ok; r++) {
        bool row0 = true;
        for (int c = 0; c < N; c++) if (bp[r * N + c]) { row0 = false; break; }
        if (!row0) {
            rmask |= (uint16_t)(1u << r);
            for (int c = 0; c < N; c++) {
                if (bp[r * N + c] != bp[first_nz * N + c]) { and_ok = false; break; }
            }
        }
    }
    if (and_ok) {
        if (N == 8) { out[0] = (uint8_t)rmask; out[1] = (uint8_t)cmask; *out_len = 2; }
        else        { logos_put_u16le(out, rmask); logos_put_u16le(out + 2, cmask); *out_len = 4; }
        return 3u;
    }

    int nb = n / 8;
    for (int g = 0; g < nb; g++) {
        uint8_t b = 0;
        for (int j = 0; j < 8; j++) if (bp[g * 8 + j]) b |= (uint8_t)(1u << j);
        out[g] = b;
    }
    *out_len = (size_t)nb;
    return 4u;
}

static bool dec_bitplane(uint8_t mode, const uint8_t *in, size_t max_len, int N, uint8_t *bp, size_t *used) {
    int n = N * N;
    if (mode == 0u) { memset(bp, 0, (size_t)n); *used = 0; return true; }
    if (mode == 1u) { memset(bp, 1, (size_t)n); *used = 0; return true; }
    if (mode == 2u || mode == 3u) {
        size_t need = (N == 8) ? 2u : 4u;
        if (max_len < need) return false;
        if (N == 8) {
            /* Fast 64-bit SWAR outer-XOR / outer-MUL unpack */
            uint64_t plane = (mode == 2u)
                ? logos_gf2_outer8x8_xor(in[0], in[1])
                : logos_gf2_outer8x8_mul(in[0], in[1]);
            for (int i = 0; i < 64; i++) bp[i] = (uint8_t)((plane >> i) & 1u);
        } else {
            uint16_t rm = logos_get_u16le(in);
            uint16_t cm = logos_get_u16le(in + 2);
            for (int r = 0; r < 16; r++) {
                uint8_t rv = (uint8_t)((rm >> r) & 1u);
                for (int c = 0; c < 16; c++) {
                    uint8_t cv = (uint8_t)((cm >> c) & 1u);
                    bp[r * 16 + c] = (mode == 2u) ? (uint8_t)(rv ^ cv) : (uint8_t)(rv & cv);
                }
            }
        }
        *used = need;
        return true;
    }
    if (mode == 4u) {
        size_t nb = (size_t)(n / 8);
        if (max_len < nb) return false;
        for (size_t g = 0; g < nb; g++) {
            uint8_t b = in[g];
            for (int j = 0; j < 8; j++) bp[g * 8 + (size_t)j] = (uint8_t)((b >> j) & 1u);
        }
        *used = nb;
        return true;
    }
    return false;
}

static uint8_t enc_gf4_plane(const uint8_t *m, int N, uint8_t *out, size_t *out_len) {
    int n = N * N;
    bool c_ok = true;
    for (int i = 1; i < n; i++) if (m[i] != m[0]) { c_ok = false; break; }
    if (c_ok) { out[0] = m[0]; *out_len = 1; return 0u; }

    uint8_t R[16], C[16];
    for (int c = 0; c < N; c++) C[c] = m[c];
    R[0] = 0;
    bool xor_ok = true;
    for (int r = 1; r < N && xor_ok; r++) {
        uint8_t d = (uint8_t)(m[r * N] ^ m[0]);
        R[r] = d;
        for (int c = 1; c < N; c++) if ((uint8_t)(m[r * N + c] ^ m[c]) != d) { xor_ok = false; break; }
    }
    if (xor_ok) {
        int nb = N / 4;
        for (int g = 0; g < nb; g++) {
            out[g]      = (uint8_t)((R[4*g]<<6)|(R[4*g+1]<<4)|(R[4*g+2]<<2)|R[4*g+3]);
            out[nb + g] = (uint8_t)((C[4*g]<<6)|(C[4*g+1]<<4)|(C[4*g+2]<<2)|C[4*g+3]);
        }
        *out_len = (size_t)(nb * 2);
        return 1u;
    }

    int piv = -1;
    for (int i = 0; i < n; i++) if (m[i] != 0) { piv = i; break; }
    if (piv >= 0) {
        int pr = piv / N, pc = piv % N;
        uint8_t inv = GF4_INV_LUT[m[piv]];
        for (int c = 0; c < N; c++) C[c] = m[pr * N + c];
        for (int r = 0; r < N; r++) R[r] = GF4_MUL_LUT[m[r * N + pc]][inv];
        bool mul_ok = true;
        for (int r = 0; r < N && mul_ok; r++) {
            for (int c = 0; c < N; c++) if (GF4_MUL_LUT[R[r]][C[c]] != m[r * N + c]) { mul_ok = false; break; }
        }
        if (mul_ok) {
            int nb = N / 4;
            for (int g = 0; g < nb; g++) {
                out[g]      = (uint8_t)((R[4*g]<<6)|(R[4*g+1]<<4)|(R[4*g+2]<<2)|R[4*g+3]);
                out[nb + g] = (uint8_t)((C[4*g]<<6)|(C[4*g+1]<<4)|(C[4*g+2]<<2)|C[4*g+3]);
            }
            *out_len = (size_t)(nb * 2);
            return 2u;
        }
    }

    int nb = n / 4;
    for (int g = 0; g < nb; g++)
        out[g] = (uint8_t)((m[4*g]<<6)|(m[4*g+1]<<4)|(m[4*g+2]<<2)|m[4*g+3]);
    *out_len = (size_t)nb;
    return 3u;
}

static bool dec_gf4_plane(uint8_t mode, const uint8_t *in, size_t max_len, int N, uint8_t *m, size_t *used) {
    int n = N * N;
    if (mode == 0u) { if (max_len < 1u) return false; memset(m, in[0] & 3u, (size_t)n); *used = 1u; return true; }
    if (mode == 1u || mode == 2u) {
        size_t nb = (size_t)(N / 4);
        if (max_len < nb * 2u) return false;
        uint8_t R[16], C[16];
        for (size_t g = 0; g < nb; g++) {
            uint8_t br = in[g], bc = in[nb + g];
            R[4*g]=(br>>6)&3u; R[4*g+1]=(br>>4)&3u; R[4*g+2]=(br>>2)&3u; R[4*g+3]=br&3u;
            C[4*g]=(bc>>6)&3u; C[4*g+1]=(bc>>4)&3u; C[4*g+2]=(bc>>2)&3u; C[4*g+3]=bc&3u;
        }
        if (mode == 1u) {
            for (int r = 0; r < N; r++) for (int c = 0; c < N; c++) m[r * N + c] = (uint8_t)(R[r] ^ C[c]);
        } else {
            for (int r = 0; r < N; r++) {
                uint8_t r1 = R[r] >> 1, r0 = R[r] & 1u;
                for (int c = 0; c < N; c++) {
                    uint8_t c1 = C[c] >> 1, c0 = C[c] & 1u, p11 = r1 & c1;
                    m[r * N + c] = (uint8_t)((((r1 & c0) ^ (r0 & c1) ^ p11) << 1) | ((r0 & c0) ^ p11));
                }
            }
        }
        *used = nb * 2u;
        return true;
    }
    if (mode == 3u) {
        size_t nb = (size_t)(n / 4);
        if (max_len < nb) return false;
        for (size_t g = 0; g < nb; g++) {
            uint8_t v = in[g];
            m[4*g]=(v>>6)&3u; m[4*g+1]=(v>>4)&3u; m[4*g+2]=(v>>2)&3u; m[4*g+3]=v&3u;
        }
        *used = nb;
        return true;
    }
    return false;
}

static size_t pack_3bit(const uint8_t *v, int k, uint8_t *out) {
    logos_bw_t bw;
    logos_bw_init(&bw, out, (size_t)(k * 3 + 16) / 8u);
    for (int i = 0; i < k; i++) logos_bw_put(&bw, v[i] & 7u, 3);
    return logos_bw_flush(&bw);
}

static bool unpack_3bit(const uint8_t *in, size_t max_len, int k, uint8_t *v, size_t *used) {
    size_t need = (size_t)(k * 3 + 7) / 8u;
    if (max_len < need) return false;
    logos_br_t br;
    logos_br_init(&br, in, need);
    for (int i = 0; i < k; i++) v[i] = (uint8_t)logos_br_get(&br, 3);
    *used = need;
    return !br.underflow;
}

static uint8_t enc_gf8_plane(const uint8_t *m, int N, uint8_t *out, size_t *out_len) {
    int n = N * N;
    bool c_ok = true;
    for (int i = 1; i < n; i++) if (m[i] != m[0]) { c_ok = false; break; }
    if (c_ok) { out[0] = m[0]; *out_len = 1; return 0u; }

    uint8_t RC[33];
    for (int c = 0; c < N; c++) RC[N + c] = m[c];
    RC[0] = 0;
    bool ok = true;
    for (int r = 1; r < N && ok; r++) {
        uint8_t d = (uint8_t)(m[r * N] ^ m[0]);
        RC[r] = d;
        for (int c = 1; c < N; c++) if ((uint8_t)(m[r * N + c] ^ m[c]) != d) { ok = false; break; }
    }
    if (ok) { *out_len = pack_3bit(RC, 2 * N, out); return 1u; }

    int piv = -1;
    for (int i = 0; i < n; i++) if (m[i] != 0) { piv = i; break; }
    if (piv >= 0) {
        int pr = piv / N, pc = piv % N;
        uint8_t inv = LOGOS_GF8_INV[m[piv]];
        for (int c = 0; c < N; c++) RC[N + c] = m[pr * N + c];
        for (int r = 0; r < N; r++) RC[r] = LOGOS_GF8_MUL[m[r * N + pc]][inv];
        ok = true;
        for (int r = 0; r < N && ok; r++) {
            for (int c = 0; c < N; c++) if (LOGOS_GF8_MUL[RC[r]][RC[N + c]] != m[r * N + c]) { ok = false; break; }
        }
        if (ok) { *out_len = pack_3bit(RC, 2 * N, out); return 2u; }
    }

    uint8_t a = m[0];
    int cand_B = -1;
    for (int r = 1; r < N && cand_B < 0; r++) {
        uint8_t cv = m[r * N];
        for (int c = 1; c < N; c++) {
            uint8_t bv = m[c], dv = m[r * N + c], delta = (uint8_t)(a ^ bv ^ cv ^ dv);
            if (delta != 0) {
                uint8_t det = (uint8_t)(LOGOS_GF8_MUL[a][dv] ^ LOGOS_GF8_MUL[bv][cv]);
                cand_B = (int)LOGOS_GF8_MUL[det][LOGOS_GF8_INV[delta]];
                break;
            }
        }
    }
    if (cand_B > 0) {
        uint8_t sh[256];
        for (int i = 0; i < n; i++) sh[i] = (uint8_t)(m[i] ^ (uint8_t)cand_B);
        piv = -1;
        for (int i = 0; i < n; i++) if (sh[i]) { piv = i; break; }
        if (piv >= 0) {
            int pr = piv / N, pc = piv % N;
            uint8_t inv = LOGOS_GF8_INV[sh[piv]];
            for (int c = 0; c < N; c++) RC[N + c] = sh[pr * N + c];
            for (int r = 0; r < N; r++) RC[r] = LOGOS_GF8_MUL[sh[r * N + pc]][inv];
            ok = true;
            for (int r = 0; r < N && ok; r++) {
                for (int c = 0; c < N; c++) if (LOGOS_GF8_MUL[RC[r]][RC[N + c]] != sh[r * N + c]) { ok = false; break; }
            }
            if (ok) {
                RC[2 * N] = (uint8_t)cand_B;
                *out_len = pack_3bit(RC, 2 * N + 1, out);
                return 3u;
            }
        }
    }

    *out_len = pack_3bit(m, n, out);
    return 4u;
}

static bool dec_gf8_plane(uint8_t mode, const uint8_t *in, size_t max_len, int N, uint8_t *m, size_t *used) {
    int n = N * N;
    if (mode == 0u) { if (max_len < 1u) return false; memset(m, in[0] & 7u, (size_t)n); *used = 1u; return true; }
    if (mode == 1u || mode == 2u) {
        uint8_t RC[32];
        if (!unpack_3bit(in, max_len, 2 * N, RC, used)) return false;
        for (int r = 0; r < N; r++) {
            for (int c = 0; c < N; c++) {
                m[r * N + c] = (mode == 1u) ? (uint8_t)(RC[r] ^ RC[N + c]) : LOGOS_GF8_MUL[RC[r]][RC[N + c]];
            }
        }
        return true;
    }
    if (mode == 3u) {
        uint8_t RC[33];
        if (!unpack_3bit(in, max_len, 2 * N + 1, RC, used)) return false;
        uint8_t B = RC[2 * N];
        for (int r = 0; r < N; r++) {
            for (int c = 0; c < N; c++) m[r * N + c] = (uint8_t)(LOGOS_GF8_MUL[RC[r]][RC[N + c]] ^ B);
        }
        return true;
    }
    if (mode == 4u) return unpack_3bit(in, max_len, n, m, used);
    return false;
}

static size_t enc_gf16_nibble_plane(const uint8_t *nib, int N, uint8_t *out) {
    int n = N * N, raw_b = n / 2;
    bool ok = true;
    for (int i = 1; i < n; i++) if (nib[i] != nib[0]) { ok = false; break; }
    if (ok) { out[0] = 0u; out[1] = nib[0]; return 2u; }

    size_t best_len = 1u + (size_t)raw_b;
    uint8_t best_buf[140];
    best_buf[0] = 9u;
    for (int g = 0; g < raw_b; g++) best_buf[1 + g] = (uint8_t)((nib[2 * g] << 4) | nib[2 * g + 1]);

    uint8_t tmp[160];
    uint8_t R[16], C[16];
    for (int c = 0; c < N; c++) C[c] = nib[c];
    R[0] = 0; ok = true;
    for (int r = 1; r < N && ok; r++) {
        uint8_t d = (uint8_t)(nib[r * N] ^ nib[0]);
        R[r] = d;
        for (int c = 1; c < N; c++) if ((uint8_t)(nib[r * N + c] ^ nib[c]) != d) { ok = false; break; }
    }
    if (ok && (size_t)(1 + N) < best_len) {
        best_buf[0] = 1u;
        for (int i = 0; i < N / 2; i++) {
            best_buf[1 + i]         = (uint8_t)((R[2 * i] << 4) | R[2 * i + 1]);
            best_buf[1 + N / 2 + i] = (uint8_t)((C[2 * i] << 4) | C[2 * i + 1]);
        }
        best_len = (size_t)(1 + N);
        memcpy(out, best_buf, best_len);
        return best_len;
    }

    int piv = -1;
    for (int i = 0; i < n; i++) if (nib[i]) { piv = i; break; }
    if (piv >= 0) {
        int pr = piv / N, pc = piv % N;
        uint8_t inv = LOGOS_GF16_INV[nib[piv]];
        for (int c = 0; c < N; c++) C[c] = nib[pr * N + c];
        for (int r = 0; r < N; r++) R[r] = LOGOS_GF16_MUL[nib[r * N + pc]][inv];
        ok = true;
        for (int r = 0; r < N && ok; r++) {
            for (int c = 0; c < N; c++) if (LOGOS_GF16_MUL[R[r]][C[c]] != nib[r * N + c]) { ok = false; break; }
        }
        if (ok && (size_t)(1 + N) < best_len) {
            best_buf[0] = 2u;
            for (int i = 0; i < N / 2; i++) {
                best_buf[1 + i]         = (uint8_t)((R[2 * i] << 4) | R[2 * i + 1]);
                best_buf[1 + N / 2 + i] = (uint8_t)((C[2 * i] << 4) | C[2 * i + 1]);
            }
            best_len = (size_t)(1 + N);
            memcpy(out, best_buf, best_len);
            return best_len;
        }
    }

    uint8_t a = nib[0];
    int cand_B = -1;
    for (int r = 1; r < N && cand_B < 0; r++) {
        uint8_t cv = nib[r * N];
        for (int c = 1; c < N; c++) {
            uint8_t bv = nib[c], dv = nib[r * N + c], delta = (uint8_t)(a ^ bv ^ cv ^ dv);
            if (delta != 0) {
                uint8_t det = (uint8_t)(LOGOS_GF16_MUL[a][dv] ^ LOGOS_GF16_MUL[bv][cv]);
                cand_B = (int)LOGOS_GF16_MUL[det][LOGOS_GF16_INV[delta]];
                break;
            }
        }
    }
    if (cand_B > 0) {
        uint8_t sh[256];
        for (int i = 0; i < n; i++) sh[i] = (uint8_t)(nib[i] ^ (uint8_t)cand_B);
        piv = -1;
        for (int i = 0; i < n; i++) if (sh[i]) { piv = i; break; }
        if (piv >= 0) {
            int pr = piv / N, pc = piv % N;
            uint8_t inv = LOGOS_GF16_INV[sh[piv]];
            for (int c = 0; c < N; c++) C[c] = sh[pr * N + c];
            for (int r = 0; r < N; r++) R[r] = LOGOS_GF16_MUL[sh[r * N + pc]][inv];
            ok = true;
            for (int r = 0; r < N && ok; r++) {
                for (int c = 0; c < N; c++) if (LOGOS_GF16_MUL[R[r]][C[c]] != sh[r * N + c]) { ok = false; break; }
            }
            if (ok && (size_t)(2 + N) < best_len) {
                best_buf[0] = 3u;
                best_buf[1] = (uint8_t)cand_B;
                for (int i = 0; i < N / 2; i++) {
                    best_buf[2 + i]         = (uint8_t)((R[2 * i] << 4) | R[2 * i + 1]);
                    best_buf[2 + N / 2 + i] = (uint8_t)((C[2 * i] << 4) | C[2 * i + 1]);
                }
                best_len = (size_t)(2 + N);
            }
        }
    }

    /* Downward GF(16) -> GF(8) + 1b Catalyst (MSB & Parity) */
    for (int fmode = 0; fmode < 2; fmode++) {
        uint8_t cat[256], g8[256];
        for (int i = 0; i < n; i++) {
            uint8_t v = nib[i];
            if (fmode == 0) { cat[i] = v >> 3; g8[i] = v & 7u; }
            else            { cat[i] = PAR4_LUT[v]; g8[i] = v >> 1; }
        }
        size_t l_cat = 0, l_g8 = 0;
        uint8_t m_cat = enc_bitplane(cat, N, tmp + 2, &l_cat);
        uint8_t m_g8  = enc_gf8_plane(g8, N, tmp + 2 + l_cat, &l_g8);
        size_t tot = 2u + l_cat + l_g8;
        if (tot < best_len) {
            tmp[0] = (uint8_t)(4 + fmode);
            tmp[1] = (uint8_t)((m_cat << 4) | m_g8);
            memcpy(best_buf, tmp, tot);
            best_len = tot;
        }
    }

    /* Downward SWAR GF(4) x GF(4) (Hi2/Lo2 & Twisted) */
    for (int smode = 0; smode < 2; smode++) {
        uint8_t p0[256], p1[256];
        for (int i = 0; i < n; i++) {
            uint8_t v = nib[i];
            if (smode == 0) { p0[i] = v >> 2; p1[i] = v & 3u; }
            else            { p0[i] = (uint8_t)(((v >> 3) << 1) | PAR4_LUT[v]); p1[i] = (uint8_t)((v >> 1) & 3u); }
        }
        size_t l0 = 0, l1 = 0;
        uint8_t m0 = enc_gf4_plane(p0, N, tmp + 2, &l0);
        uint8_t m1 = enc_gf4_plane(p1, N, tmp + 2 + l0, &l1);
        size_t tot = 2u + l0 + l1;
        if (tot < best_len) {
            tmp[0] = (uint8_t)(6 + smode);
            tmp[1] = (uint8_t)((m0 << 4) | m1);
            memcpy(best_buf, tmp, tot);
            best_len = tot;
        }
    }

    /* Full Downward SWAR 4 x GF(2) Bitplanes */
    {
        uint16_t modes = 0;
        size_t pos = 3;
        uint8_t bp[256];
        for (int bit = 0; bit < 4; bit++) {
            for (int i = 0; i < n; i++) bp[i] = (uint8_t)((nib[i] >> bit) & 1u);
            size_t lb = 0;
            uint8_t mb = enc_bitplane(bp, N, tmp + pos, &lb);
            modes |= (uint16_t)((uint16_t)mb << (bit * 3));
            pos += lb;
        }
        if (pos < best_len) {
            tmp[0] = 8u;
            logos_put_u16le(tmp + 1, modes);
            memcpy(best_buf, tmp, pos);
            best_len = pos;
        }
    }

    memcpy(out, best_buf, best_len);
    return best_len;
}

static bool dec_gf16_nibble_plane(const uint8_t *in, size_t max_len, int N, uint8_t *nib, size_t *used) {
    if (max_len < 1u) return false;
    int n = N * N, raw_b = n / 2;
    uint8_t tag = in[0];
    if (tag == 0u) {
        if (max_len < 2u) return false;
        memset(nib, in[1] & 15u, (size_t)n);
        *used = 2u; return true;
    }
    if (tag == 9u) {
        if (max_len < 1u + (size_t)raw_b) return false;
        for (int g = 0; g < raw_b; g++) {
            uint8_t b = in[1 + g];
            nib[2 * g] = b >> 4;
            nib[2 * g + 1] = b & 15u;
        }
        *used = 1u + (size_t)raw_b; return true;
    }
    if (tag == 1u || tag == 2u || tag == 3u) {
        size_t off = (tag == 3u) ? 2u : 1u;
        if (max_len < off + (size_t)N) return false;
        uint8_t B = (tag == 3u) ? (in[1] & 15u) : 0u;
        uint8_t R[16], C[16];
        for (int i = 0; i < N / 2; i++) {
            uint8_t vr = in[off + (size_t)i], vc = in[off + (size_t)(N / 2 + i)];
            R[2 * i] = vr >> 4; R[2 * i + 1] = vr & 15u;
            C[2 * i] = vc >> 4; C[2 * i + 1] = vc & 15u;
        }
        if (tag == 1u) {
            for (int r = 0; r < N; r++) for (int c = 0; c < N; c++) nib[r * N + c] = (uint8_t)(R[r] ^ C[c]);
        } else {
            for (int r = 0; r < N; r++) {
                const uint8_t *mr = LOGOS_GF16_MUL[R[r]];
                for (int c = 0; c < N; c++) nib[r * N + c] = (uint8_t)(mr[C[c]] ^ B);
            }
        }
        *used = off + (size_t)N; return true;
    }
    if (tag == 4u || tag == 5u) {
        if (max_len < 2u) return false;
        uint8_t m_cat = in[1] >> 4, m_g8 = in[1] & 15u;
        uint8_t cat[256], g8[256];
        size_t u1 = 0, u2 = 0;
        if (!dec_bitplane(m_cat, in + 2, max_len - 2u, N, cat, &u1)) return false;
        if (!dec_gf8_plane(m_g8, in + 2 + u1, max_len - 2u - u1, N, g8, &u2)) return false;
        if (tag == 4u) {
            for (int i = 0; i < n; i++) nib[i] = (uint8_t)((cat[i] << 3) | g8[i]);
        } else {
            for (int i = 0; i < n; i++) nib[i] = (uint8_t)(LOGOS_GF8_PAR_OUT[1][g8[i]] ^ cat[i]);
        }
        *used = 2u + u1 + u2; return true;
    }
    if (tag == 6u || tag == 7u) {
        if (max_len < 2u) return false;
        uint8_t m0 = in[1] >> 4, m1 = in[1] & 15u;
        uint8_t p0[256], p1[256];
        size_t u1 = 0, u2 = 0;
        if (!dec_gf4_plane(m0, in + 2, max_len - 2u, N, p0, &u1)) return false;
        if (!dec_gf4_plane(m1, in + 2 + u1, max_len - 2u - u1, N, p1, &u2)) return false;
        if (tag == 6u) {
            for (int i = 0; i < n; i++) nib[i] = (uint8_t)((p0[i] << 2) | p1[i]);
        } else {
            for (int i = 0; i < n; i++) {
                uint8_t c1 = p0[i] >> 1, c2 = p0[i] & 1u, v8 = (uint8_t)((c1 << 2) | p1[i]);
                nib[i] = (uint8_t)(LOGOS_GF8_PAR_OUT[1][v8] ^ c2);
            }
        }
        *used = 2u + u1 + u2; return true;
    }
    if (tag == 8u) {
        if (max_len < 3u) return false;
        uint16_t modes = logos_get_u16le(in + 1);
        memset(nib, 0, (size_t)n);
        size_t pos = 3;
        uint8_t bp[256];
        for (int bit = 0; bit < 4; bit++) {
            uint8_t mb = (uint8_t)((modes >> (bit * 3)) & 7u);
            size_t ub = 0;
            if (!dec_bitplane(mb, in + pos, max_len - pos, N, bp, &ub)) return false;
            pos += ub;
            for (int i = 0; i < n; i++) if (bp[i]) nib[i] |= (uint8_t)(1u << bit);
        }
        *used = pos; return true;
    }
    return false;
}

static size_t enc_quad_gf_core16(const uint8_t tile[256], uint8_t *out) {
    uint8_t hi16[256], lo16[256];
    for (int i = 0; i < 256; i++) { hi16[i] = tile[i] >> 4; lo16[i] = tile[i] & 15u; }

    uint8_t b_hi16[160], b_hi4x8[200], b_lo16[160], b_lo4x8[200];
    size_t l_hi16 = enc_gf16_nibble_plane(hi16, 16, b_hi16);
    size_t l_lo16 = enc_gf16_nibble_plane(lo16, 16, b_lo16);

    size_t l_hiq = 0, l_loq = 0;
    uint8_t q8[64];
    for (int qy = 0; qy < 2; qy++) {
        for (int qx = 0; qx < 2; qx++) {
            for (int r = 0; r < 8; r++) memcpy(q8 + r * 8, hi16 + (qy * 8 + r) * 16 + qx * 8, 8);
            l_hiq += enc_gf16_nibble_plane(q8, 8, b_hi4x8 + l_hiq);
            for (int r = 0; r < 8; r++) memcpy(q8 + r * 8, lo16 + (qy * 8 + r) * 16 + qx * 8, 8);
            l_loq += enc_gf16_nibble_plane(q8, 8, b_lo4x8 + l_loq);
        }
    }

    uint8_t sflags = 0;
    size_t pos = 1;
    if (l_hiq < l_hi16) { sflags |= 1u; memcpy(out + pos, b_hi4x8, l_hiq); pos += l_hiq; }
    else                { memcpy(out + pos, b_hi16, l_hi16); pos += l_hi16; }
    if (l_loq < l_lo16) { sflags |= 2u; memcpy(out + pos, b_lo4x8, l_loq); pos += l_loq; }
    else                { memcpy(out + pos, b_lo16, l_lo16); pos += l_lo16; }
    out[0] = sflags;
    return pos;
}

size_t logos_enc_quad_gf_tile16_ex(const uint8_t tile[256], bool allow_gray, uint8_t *out) {
    logos_gf_init();
    size_t l_bin = enc_quad_gf_core16(tile, out);
    if (!allow_gray) return l_bin;

    uint8_t gtile[256], gout[416];
    for (size_t k = 0; k < 256u; k += 8u) {
        uint64_t w;
        memcpy(&w, tile + k, 8);
        w = logos_gray8_swar64_enc(w);
        memcpy(gtile + k, &w, 8);
    }
    size_t l_gray = enc_quad_gf_core16(gtile, gout);
    if (l_gray < l_bin) {
        gout[0] |= 0x04u; /* sflags bit 2: Gray-coded raw bitplanes */
        memcpy(out, gout, l_gray);
        return l_gray;
    }
    return l_bin;
}

size_t logos_enc_quad_gf_tile16(const uint8_t tile[256], uint8_t *out) {
    return logos_enc_quad_gf_tile16_ex(tile, false, out);
}

bool logos_dec_quad_gf_tile16(const uint8_t *in, size_t max_len, uint8_t tile[256], size_t *used) {
    logos_gf_init();
    if (max_len < 1u) return false;
    uint8_t sflags = in[0];
    if ((sflags & 0xF8u) != 0u) return false;
    size_t pos = 1;
    uint8_t hi16[256], lo16[256], q8[64];

    if (sflags & 1u) {
        for (int qy = 0; qy < 2; qy++) {
            for (int qx = 0; qx < 2; qx++) {
                size_t u = 0;
                if (!dec_gf16_nibble_plane(in + pos, max_len - pos, 8, q8, &u)) return false;
                pos += u;
                for (int r = 0; r < 8; r++) memcpy(hi16 + (qy * 8 + r) * 16 + qx * 8, q8 + r * 8, 8);
            }
        }
    } else {
        size_t u = 0;
        if (!dec_gf16_nibble_plane(in + pos, max_len - pos, 16, hi16, &u)) return false;
        pos += u;
    }

    if (sflags & 2u) {
        for (int qy = 0; qy < 2; qy++) {
            for (int qx = 0; qx < 2; qx++) {
                size_t u = 0;
                if (!dec_gf16_nibble_plane(in + pos, max_len - pos, 8, q8, &u)) return false;
                pos += u;
                for (int r = 0; r < 8; r++) memcpy(lo16 + (qy * 8 + r) * 16 + qx * 8, q8 + r * 8, 8);
            }
        }
    } else {
        size_t u = 0;
        if (!dec_gf16_nibble_plane(in + pos, max_len - pos, 16, lo16, &u)) return false;
        pos += u;
    }

    for (int i = 0; i < 256; i++) tile[i] = (uint8_t)((hi16[i] << 4) | lo16[i]);
    if (sflags & 0x04u) {
        /* Zero-LUT SWAR Gray-to-Binary inverse across 32 x uint64_t words */
        for (size_t k = 0; k < 256u; k += 8u) {
            uint64_t w;
            memcpy(&w, tile + k, 8);
            w = logos_gray8_swar64_dec(w);
            memcpy(tile + k, &w, 8);
        }
    }
    *used = pos;
    return true;
}

/* ============================================================================
 * UNIFIED 16x16 TILE STREAM COMPRESSOR & DECOMPRESSOR
 * ============================================================================ */

size_t logos_compress_tiles16_stream_ex(
    const uint8_t *tiles, size_t n_tiles,
    const logos_codec_cfg_t *cfg,
    bool allow_ho_ramp,
    uint8_t *dst, size_t dst_cap,
    logos_buffer_stats_t *st
) {
    logos_gf_init();
    uint8_t prev[256];
    memset(prev, 0, 256);
    bool has_prev = false;
    size_t pos = 0;
    int coal_type = 0, coal_cnt = 0;
    uint8_t coal_val = 0;
    size_t coal_hdr = 0;

    uint8_t res[256], ho_res[256], tmp_r[512], tmp_ho[516], tmp_g1[416], tmp_g2[416], tmp_p[100];

    for (size_t t = 0; t < n_tiles; t++) {
        const uint8_t *cur = tiles + t * 256u;

        /* 1. Coalesced IDLE run (1..64 tiles -> 1 B) */
        if (has_prev && memcmp(cur, prev, 256) == 0) {
            if (coal_type == 1 && coal_cnt < 64) {
                dst[coal_hdr] = (uint8_t)coal_cnt;
                coal_cnt++;
            } else {
                if (pos + 1u > dst_cap) return 0;
                coal_hdr = pos;
                dst[pos++] = LOGOS_TAG_IDLE_BASE;
                coal_type = 1;
                coal_cnt = 1;
            }
            if (st) st->idle_const_tiles++;
            continue;
        }

        /* 2. Coalesced CONST run (1..64 tiles -> 2 B) */
        uint8_t c0 = cur[0];
        bool is_c = true;
        for (int i = 1; i < 256; i++) if (cur[i] != c0) { is_c = false; break; }
        if (is_c) {
            if (coal_type == 2 && coal_val == c0 && coal_cnt < 64) {
                dst[coal_hdr] = (uint8_t)(LOGOS_TAG_CONST_BASE | (uint8_t)coal_cnt);
                coal_cnt++;
            } else {
                if (pos + 2u > dst_cap) return 0;
                coal_hdr = pos;
                dst[pos++] = LOGOS_TAG_CONST_BASE;
                dst[pos++] = c0;
                coal_type = 2;
                coal_val = c0;
                coal_cnt = 1;
            }
            memset(prev, c0, 256);
            has_prev = true;
            if (st) st->idle_const_tiles++;
            continue;
        }

        /* 3. Stage-0 Predictor + Optional Higher-Order Ramp Probe & Entropy Gate */
        uint64_t est_e = 0;
        uint8_t pred_id = logos_select_pred16(cur, &est_e);

        uint8_t best_ho_id = 0;
        uint64_t best_ho_e = 0xFFFFFFFFFFFFFFFFULL;
        if (allow_ho_ramp) {
            for (uint8_t hid = 0; hid < 4u; hid++) {
                uint8_t htmp[256];
                logos_ho_pred16_fwd(cur, hid, htmp);
                uint64_t he = 0;
                for (int i = 1; i < 256; i++) he += htmp[i];
                if (he < best_ho_e) {
                    best_ho_e = he;
                    best_ho_id = hid;
                    memcpy(ho_res, htmp, 256);
                }
            }
        }
        uint64_t gate_e = (best_ho_e < est_e) ? best_ho_e : est_e;
        if (cfg->fast_entropy_gate && gate_e >= 255ULL * 92ULL) {
            if (coal_type == 3 && coal_cnt < 16) {
                if (pos + 256u > dst_cap) return 0;
                dst[coal_hdr] = (uint8_t)(LOGOS_TAG_RAW_SHIELD_BASE | (uint8_t)coal_cnt);
                memcpy(dst + pos, cur, 256);
                pos += 256u;
                coal_cnt++;
            } else {
                if (pos + 257u > dst_cap) return 0;
                coal_hdr = pos;
                dst[pos++] = LOGOS_TAG_RAW_SHIELD_BASE;
                memcpy(dst + pos, cur, 256);
                pos += 256u;
                coal_type = 3;
                coal_cnt = 1;
            }
            memcpy(prev, cur, 256);
            has_prev = true;
            if (st) st->raw_shield_tiles++;
            continue;
        }

        logos_pred16_fwd(cur, pred_id, res);

        size_t best_len = 256u;
        uint8_t best_hdr = LOGOS_TAG_RAW_SHIELD_BASE;
        const uint8_t *best_ptr = cur;
        int best_kind = 0; /* 0=RAW, 1=RICE, 2=PAL, 3=GF */

        /* 4. CLZ Rice / RLE-Rice */
        {
            uint64_t e = 0, nz_s = 0;
            int nz = 0;
            for (int i = 1; i < 256; i++) {
                e += res[i];
                if (res[i] == 0u) nz++;
                else nz_s += (uint64_t)(res[i] - 1u);
            }
            if (nz * 100 >= 255 * 52) {
                int n_nz = 255 - nz;
                uint64_t sc = (n_nz > 0) ? ((nz_s * 7ULL) / ((uint64_t)n_nz * 10ULL)) : 0ULL;
                uint8_t k = 0;
                while (k < 5u && ((1ULL << k) <= sc)) k++;
                size_t l = logos_enc_rle_rice_256(res, k, tmp_r, sizeof(tmp_r));
                if (l < best_len) {
                    best_len = l;
                    best_hdr = (uint8_t)(LOGOS_TAG_RICE_BASE | ((pred_id & 3u) << 4) | ((k & 7u) << 1) | 1u);
                    best_ptr = tmp_r;
                    best_kind = 1;
                }
            } else {
                uint64_t sc = (e * 7ULL) / (255ULL * 10ULL);
                uint8_t k = 0;
                while (k < 5u && ((1ULL << k) <= sc)) k++;
                size_t l = logos_enc_rice_256(res, k, tmp_r, sizeof(tmp_r));
                if (l < best_len) {
                    best_len = l;
                    best_hdr = (uint8_t)(LOGOS_TAG_RICE_BASE | ((pred_id & 3u) << 4) | ((k & 7u) << 1) | 0u);
                    best_ptr = tmp_r;
                    best_kind = 1;
                }
            }
        }

        /* 4b. Higher-Order Delta2/Delta3 Ramp Rice / RLE-Rice (0xD5, 1D & Stride streams only) */
        if (allow_ho_ramp && best_ho_e * 100ULL < est_e * 88ULL) {
            uint64_t e = 0, nz_s = 0;
            int nz = 0;
            for (int i = 1; i < 256; i++) {
                e += ho_res[i];
                if (ho_res[i] == 0u) nz++;
                else nz_s += (uint64_t)(ho_res[i] - 1u);
            }
            if (nz * 100 >= 255 * 52) {
                int n_nz = 255 - nz;
                uint64_t sc = (n_nz > 0) ? ((nz_s * 7ULL) / ((uint64_t)n_nz * 10ULL)) : 0ULL;
                uint8_t k = 0;
                while (k < 5u && ((1ULL << k) <= sc)) k++;
                size_t l = logos_enc_rle_rice_256(ho_res, k, tmp_ho + 1, sizeof(tmp_ho) - 1u);
                if (1u + l < best_len) {
                    tmp_ho[0] = (uint8_t)(((best_ho_id & 3u) << 4) | ((k & 7u) << 1) | 1u);
                    best_len = 1u + l;
                    best_hdr = LOGOS_TAG_RICE_HO;
                    best_ptr = tmp_ho;
                    best_kind = 1;
                }
            } else {
                uint64_t sc = (e * 7ULL) / (255ULL * 10ULL);
                uint8_t k = 0;
                while (k < 5u && ((1ULL << k) <= sc)) k++;
                size_t l = logos_enc_rice_256(ho_res, k, tmp_ho + 1, sizeof(tmp_ho) - 1u);
                if (1u + l < best_len) {
                    tmp_ho[0] = (uint8_t)(((best_ho_id & 3u) << 4) | ((k & 7u) << 1) | 0u);
                    best_len = 1u + l;
                    best_hdr = LOGOS_TAG_RICE_HO;
                    best_ptr = tmp_ho;
                    best_kind = 1;
                }
            }
        }

        /* 5. Fast GF(2)/GF(4) Local Palettes */
        if (best_len > 36u) {
            uint8_t pal[4];
            int u = 0;
            bool ok = true;
            for (int i = 0; i < 256; i++) {
                uint8_t v = cur[i];
                int f = -1;
                for (int j = 0; j < u; j++) if (pal[j] == v) { f = j; break; }
                if (f < 0) {
                    if (u >= 4) { ok = false; break; }
                    pal[u++] = v;
                }
            }
            if (ok && u <= 2 && 34u < best_len) {
                tmp_p[0] = pal[0];
                tmp_p[1] = (u == 2) ? pal[1] : pal[0];
                for (int g = 0; g < 32; g++) {
                    uint8_t m = 0;
                    for (int j = 0; j < 8; j++) m = (uint8_t)((m << 1) | (cur[g * 8 + j] == tmp_p[1] ? 1u : 0u));
                    tmp_p[2 + g] = m;
                }
                best_len = 34u;
                best_hdr = LOGOS_TAG_PAL_GF2;
                best_ptr = tmp_p;
                best_kind = 2;
            } else if (ok && u <= 4 && 68u < best_len) {
                for (int j = 0; j < 4; j++) tmp_p[j] = (j < u) ? pal[j] : pal[0];
                for (int g = 0; g < 64; g++) {
                    uint8_t b = 0;
                    for (int j = 0; j < 4; j++) {
                        uint8_t v = cur[g * 4 + j], id = 0;
                        for (int q = 1; q < u; q++) if (pal[q] == v) { id = (uint8_t)q; break; }
                        b = (uint8_t)((b << 2) | id);
                    }
                    tmp_p[4 + g] = b;
                }
                best_len = 68u;
                best_hdr = LOGOS_TAG_PAL_GF4;
                best_ptr = tmp_p;
                best_kind = 2;
            }
        }

        /* 6. Quad-Adaptive 16x16 / 8x8 GF Cascade (gated at best_len > 40 B; Gray-code allowed ONLY on 0xD1 raw!) */
        if (cfg->enable_gf_fold && best_len > 40u) {
            size_t lg1 = logos_enc_quad_gf_tile16_ex(cur, true, tmp_g1);
            if (lg1 < best_len) {
                best_len = lg1;
                best_hdr = LOGOS_TAG_QUAD_GF_RAW;
                best_ptr = tmp_g1;
                best_kind = 3;
            }
            if (pred_id != 0u) {
                tmp_g2[0] = pred_id;
                size_t lg2 = 1u + logos_enc_quad_gf_tile16_ex(res, false, tmp_g2 + 1);
                if (lg2 < best_len) {
                    best_len = lg2;
                    best_hdr = LOGOS_TAG_QUAD_GF_PRED;
                    best_ptr = tmp_g2;
                    best_kind = 3;
                }
            }
        }

        if (best_kind == 0) {
            if (coal_type == 3 && coal_cnt < 16) {
                if (pos + 256u > dst_cap) return 0;
                dst[coal_hdr] = (uint8_t)(LOGOS_TAG_RAW_SHIELD_BASE | (uint8_t)coal_cnt);
                memcpy(dst + pos, cur, 256);
                pos += 256u;
                coal_cnt++;
            } else {
                if (pos + 257u > dst_cap) return 0;
                coal_hdr = pos;
                dst[pos++] = LOGOS_TAG_RAW_SHIELD_BASE;
                memcpy(dst + pos, cur, 256);
                pos += 256u;
                coal_type = 3;
                coal_cnt = 1;
            }
            if (st) st->raw_shield_tiles++;
        } else {
            coal_type = 0;
            if (pos + 1u + best_len > dst_cap) return 0;
            dst[pos++] = best_hdr;
            memcpy(dst + pos, best_ptr, best_len);
            pos += best_len;
            if (st) {
                if (best_kind == 1)      st->rice_tiles++;
                else if (best_kind == 2) st->pal_tiles++;
                else                     st->gf_tiles++;
            }
        }

        memcpy(prev, cur, 256);
        has_prev = true;
    }
    return pos;
}

size_t logos_compress_tiles16_stream(
    const uint8_t *tiles, size_t n_tiles,
    const logos_codec_cfg_t *cfg,
    uint8_t *dst, size_t dst_cap,
    logos_buffer_stats_t *st
) {
    return logos_compress_tiles16_stream_ex(tiles, n_tiles, cfg, false, dst, dst_cap, st);
}

bool logos_decompress_tiles16_stream(
    const uint8_t *src, size_t src_len,
    uint8_t *tiles_out, size_t n_tiles
) {
    logos_gf_init();
    uint8_t prev[256], res[256];
    memset(prev, 0, 256);
    size_t pos = 0, t = 0;

    while (t < n_tiles && pos < src_len) {
        uint8_t hdr = src[pos++];
        uint8_t top2 = hdr >> 6;
        if (top2 == 0u) {
            int run = (int)(hdr & 0x3Fu) + 1;
            for (int r = 0; r < run && t < n_tiles; r++, t++) memcpy(tiles_out + t * 256u, prev, 256);
        } else if (top2 == 1u) {
            if (pos >= src_len) return false;
            int run = (int)(hdr & 0x3Fu) + 1;
            uint8_t c0 = src[pos++];
            memset(prev, c0, 256);
            for (int r = 0; r < run && t < n_tiles; r++, t++) memset(tiles_out + t * 256u, c0, 256);
        } else if (top2 == 2u) {
            uint8_t pred_id = (hdr >> 4) & 3u, k = (hdr >> 1) & 7u, is_rle = hdr & 1u;
            size_t u = 0;
            bool ok = is_rle
                ? logos_dec_rle_rice_256(src + pos, src_len - pos, k, res, &u)
                : logos_dec_rice_256(src + pos, src_len - pos, k, res, &u);
            if (!ok) return false;
            pos += u;
            uint8_t *dst_t = tiles_out + t * 256u;
            logos_pred16_inv(res, pred_id, dst_t);
            memcpy(prev, dst_t, 256);
            t++;
        } else if ((hdr & 0xF0u) == LOGOS_TAG_RAW_SHIELD_BASE) {
            int run = (int)(hdr & 0x0Fu) + 1;
            for (int r = 0; r < run && t < n_tiles; r++, t++) {
                if (pos + 256u > src_len) return false;
                uint8_t *dst_t = tiles_out + t * 256u;
                memcpy(dst_t, src + pos, 256);
                pos += 256u;
                memcpy(prev, dst_t, 256);
            }
        } else if (hdr == LOGOS_TAG_QUAD_GF_RAW) {
            size_t u = 0;
            uint8_t *dst_t = tiles_out + t * 256u;
            if (!logos_dec_quad_gf_tile16(src + pos, src_len - pos, dst_t, &u)) return false;
            pos += u;
            memcpy(prev, dst_t, 256);
            t++;
        } else if (hdr == LOGOS_TAG_QUAD_GF_PRED) {
            if (pos >= src_len) return false;
            uint8_t pred_id = src[pos++];
            size_t u = 0;
            if (!logos_dec_quad_gf_tile16(src + pos, src_len - pos, res, &u)) return false;
            pos += u;
            uint8_t *dst_t = tiles_out + t * 256u;
            logos_pred16_inv(res, pred_id, dst_t);
            memcpy(prev, dst_t, 256);
            t++;
        } else if (hdr == LOGOS_TAG_PAL_GF2) {
            if (pos + 34u > src_len) return false;
            uint8_t p0 = src[pos++], p1 = src[pos++];
            uint8_t *dst_t = tiles_out + t * 256u;
            for (int g = 0; g < 32; g++) {
                uint8_t m = src[pos++];
                for (int j = 0; j < 8; j++) dst_t[g * 8 + j] = ((m >> (7 - j)) & 1u) ? p1 : p0;
            }
            memcpy(prev, dst_t, 256);
            t++;
        } else if (hdr == LOGOS_TAG_PAL_GF4) {
            if (pos + 68u > src_len) return false;
            const uint8_t *pal = src + pos;
            pos += 4u;
            uint8_t *dst_t = tiles_out + t * 256u;
            for (int g = 0; g < 64; g++) {
                uint8_t b = src[pos++];
                dst_t[4 * g + 0] = pal[(b >> 6) & 3u];
                dst_t[4 * g + 1] = pal[(b >> 4) & 3u];
                dst_t[4 * g + 2] = pal[(b >> 2) & 3u];
                dst_t[4 * g + 3] = pal[b & 3u];
            }
            memcpy(prev, dst_t, 256);
            t++;
        } else if (hdr == LOGOS_TAG_RICE_HO) {
            if (pos >= src_len) return false;
            uint8_t sub = src[pos++];
            uint8_t ho_id = (sub >> 4) & 3u, k = (sub >> 1) & 7u, is_rle = sub & 1u;
            size_t u = 0;
            bool ok = is_rle
                ? logos_dec_rle_rice_256(src + pos, src_len - pos, k, res, &u)
                : logos_dec_rice_256(src + pos, src_len - pos, k, res, &u);
            if (!ok) return false;
            pos += u;
            uint8_t *dst_t = tiles_out + t * 256u;
            logos_ho_pred16_inv(res, ho_id, dst_t);
            memcpy(prev, dst_t, 256);
            t++;
        } else {
            return false;
        }
    }
    return (t == n_tiles);
}
