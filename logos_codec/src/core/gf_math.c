#include "gf_math.h"

LOGOS_ALIGNAS(64) uint8_t LOGOS_GF8_MUL[8][8];
LOGOS_ALIGNAS(64) uint8_t LOGOS_GF8_PAR_OUT[8][8];
LOGOS_ALIGNAS(64) uint8_t LOGOS_GF16_MUL[16][16];
uint8_t                   LOGOS_GF8_INV[8];
uint8_t                   LOGOS_GF16_INV[16];
LOGOS_ALIGNAS(64) uint8_t LOGOS_GF16_BYTE_MUL[16][256];

static bool GF_TABLES_READY = false;

void logos_gf_init(void) {
    if (GF_TABLES_READY) return;

    /* 1. GF(8) over x^3 + x + 1 (primitive 0x0B -> x^3 == x + 1 == 0x03) */
    LOGOS_GF8_INV[0] = 0u;
    for (uint8_t a = 0; a < 8u; a++) {
        for (uint8_t b = 0; b < 8u; b++) {
            uint8_t x = a, y = b, r = 0u;
            for (int i = 0; i < 3; i++) {
                if (y & 1u) r ^= x;
                uint8_t hi = (uint8_t)(x & 4u);
                x = (uint8_t)((x << 1) & 0x07u);
                if (hi) x ^= 0x03u;
                y >>= 1;
            }
            LOGOS_GF8_MUL[a][b] = r;
            LOGOS_GF8_PAR_OUT[a][b] = (uint8_t)((r << 1) | logos_parity3(r));
            if (r == 1u) LOGOS_GF8_INV[a] = b;
        }
    }

    /* 2. GF(16) over x^4 + x + 1 (primitive 0x13 -> x^4 == x + 1 == 0x03) */
    LOGOS_GF16_INV[0] = 0u;
    for (uint8_t a = 0; a < 16u; a++) {
        for (uint8_t b = 0; b < 16u; b++) {
            uint8_t x = a, y = b, r = 0u;
            for (int i = 0; i < 4; i++) {
                if (y & 1u) r ^= x;
                uint8_t hi = (uint8_t)(x & 8u);
                x = (uint8_t)((x << 1) & 0x0Fu);
                if (hi) x ^= 0x03u;
                y >>= 1;
            }
            LOGOS_GF16_MUL[a][b] = r;
            if (r == 1u) LOGOS_GF16_INV[a] = b;
        }
    }

    /* 3. Shared 4 KB byte-parallel nibble multiply helper */
    for (int c = 0; c < 16; c++) {
        for (int b = 0; b < 256; b++) {
            LOGOS_GF16_BYTE_MUL[c][b] =
                (uint8_t)((LOGOS_GF16_MUL[c][b >> 4] << 4) | LOGOS_GF16_MUL[c][b & 0x0Fu]);
        }
    }

    GF_TABLES_READY = true;
}

void logos_gf16_muladd_buf(uint8_t *dst, const uint8_t *src, size_t len, uint8_t c) {
    c &= 0x0Fu;
    if (c == 0u) return;
    if (c == 1u) {
        for (size_t i = 0; i < len; i++) dst[i] ^= src[i];
        return;
    }
    const uint8_t *tab = LOGOS_GF16_BYTE_MUL[c];
    for (size_t i = 0; i < len; i++) dst[i] ^= tab[src[i]];
}

bool logos_gf16_invert_matrix(const uint8_t *A, uint8_t *inv_out, int n) {
    if (n <= 0 || n > 8) return false;
    uint8_t aug[8][16];
    for (int r = 0; r < n; r++) {
        for (int c = 0; c < n; c++) {
            aug[r][c]     = A[r * n + c] & 0x0Fu;
            aug[r][n + c] = (r == c) ? 1u : 0u;
        }
    }
    for (int col = 0; col < n; col++) {
        int piv = -1;
        for (int r = col; r < n; r++) {
            if (aug[r][col] != 0u) { piv = r; break; }
        }
        if (piv < 0) return false;
        if (piv != col) {
            for (int c = 0; c < 2 * n; c++) {
                uint8_t t = aug[col][c];
                aug[col][c] = aug[piv][c];
                aug[piv][c] = t;
            }
        }
        uint8_t inv_p = LOGOS_GF16_INV[aug[col][col]];
        if (inv_p != 1u) {
            for (int c = 0; c < 2 * n; c++) {
                aug[col][c] = LOGOS_GF16_MUL[aug[col][c]][inv_p];
            }
        }
        for (int r = 0; r < n; r++) {
            if (r == col) continue;
            uint8_t f = aug[r][col];
            if (f == 0u) continue;
            for (int c = col; c < 2 * n; c++) {
                aug[r][c] ^= LOGOS_GF16_MUL[f][aug[col][c]];
            }
        }
    }
    for (int r = 0; r < n; r++) {
        for (int c = 0; c < n; c++) inv_out[r * n + c] = aug[r][n + c];
    }
    return true;
}
