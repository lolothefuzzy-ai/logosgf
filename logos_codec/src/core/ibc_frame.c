#include "ibc_frame.h"
#include <string.h>

bool logos_ibc_is_const_8x8(const logos62_frame_view_t *fv, int x0, int y0, bool alpha_active) {
    if (fv->fmt == LOGOS62_PIX_RGB24) {
        const uint8_t *p0 = fv->data[0] + (size_t)y0 * fv->linesize[0] + (size_t)x0 * 3u;
        uint8_t r0 = p0[0], g0 = p0[1], b0 = p0[2];
        for (int r = 0; r < 8; r++) {
            const uint8_t *p = fv->data[0] + (size_t)(y0 + r) * fv->linesize[0] + (size_t)x0 * 3u;
            for (int c = 0; c < 8; c++) {
                if (p[3 * c] != r0 || p[3 * c + 1] != g0 || p[3 * c + 2] != b0) return false;
            }
        }
        return true;
    }
    if (fv->fmt == LOGOS62_PIX_BGRX32 || fv->fmt == LOGOS62_PIX_BGRA32) {
        const uint8_t *p0 = fv->data[0] + (size_t)y0 * fv->linesize[0] + (size_t)x0 * 4u;
        uint8_t b0 = p0[0], g0 = p0[1], r0 = p0[2], a0 = p0[3];
        for (int r = 0; r < 8; r++) {
            const uint8_t *p = fv->data[0] + (size_t)(y0 + r) * fv->linesize[0] + (size_t)x0 * 4u;
            for (int c = 0; c < 8; c++) {
                if (p[4 * c] != b0 || p[4 * c + 1] != g0 || p[4 * c + 2] != r0 ||
                    (alpha_active && p[4 * c + 3] != a0)) return false;
            }
        }
        return true;
    }
    uint8_t yv = fv->data[0][(size_t)y0 * fv->linesize[0] + (size_t)x0];
    uint8_t uv = fv->data[1][(size_t)y0 * fv->linesize[1] + (size_t)x0];
    uint8_t vv = fv->data[2][(size_t)y0 * fv->linesize[2] + (size_t)x0];
    for (int r = 0; r < 8; r++) {
        const uint8_t *py = fv->data[0] + (size_t)(y0 + r) * fv->linesize[0] + (size_t)x0;
        const uint8_t *pu = fv->data[1] + (size_t)(y0 + r) * fv->linesize[1] + (size_t)x0;
        const uint8_t *pv = fv->data[2] + (size_t)(y0 + r) * fv->linesize[2] + (size_t)x0;
        for (int c = 0; c < 8; c++) {
            if (py[c] != yv || pu[c] != uv || pv[c] != vv) return false;
        }
    }
    return true;
}

uint32_t logos_ibc_hash_8x8(const logos62_frame_view_t *fv, int x0, int y0, bool alpha_active) {
    uint64_t h = 0x9E3779B97F4A7C15ULL;
    if (fv->fmt == LOGOS62_PIX_RGB24) {
        for (int r = 0; r < 8; r += 2) {
            const uint8_t *p = fv->data[0] + (size_t)(y0 + r) * fv->linesize[0] + (size_t)x0 * 3u;
            uint64_t w0, w1, w2;
            memcpy(&w0, p, 8); memcpy(&w1, p + 8, 8); memcpy(&w2, p + 16, 8);
            h ^= (w0 + (w1 * 0xBF58476D1CE4E5B9ULL) + (w2 * 0x94D049BB133111EBULL));
            h = (h << 13) | (h >> 51);
        }
    } else if (fv->fmt == LOGOS62_PIX_BGRX32 || fv->fmt == LOGOS62_PIX_BGRA32) {
        uint64_t amask = alpha_active ? 0xFFFFFFFFFFFFFFFFULL : 0x00FFFFFF00FFFFFFULL;
        for (int r = 0; r < 8; r += 2) {
            const uint8_t *p = fv->data[0] + (size_t)(y0 + r) * fv->linesize[0] + (size_t)x0 * 4u;
            uint64_t w0, w1, w2, w3;
            memcpy(&w0, p, 8); memcpy(&w1, p + 8, 8); memcpy(&w2, p + 16, 8); memcpy(&w3, p + 24, 8);
            h ^= ((w0 & amask) + ((w1 & amask) * 0xBF58476D1CE4E5B9ULL) +
                  ((w2 & amask) * 0x94D049BB133111EBULL) + (w3 & amask));
            h = (h << 13) | (h >> 51);
        }
    } else {
        for (int r = 0; r < 8; r += 2) {
            uint64_t wy, wu, wv;
            memcpy(&wy, fv->data[0] + (size_t)(y0 + r) * fv->linesize[0] + (size_t)x0, 8);
            memcpy(&wu, fv->data[1] + (size_t)(y0 + r) * fv->linesize[1] + (size_t)x0, 8);
            memcpy(&wv, fv->data[2] + (size_t)(y0 + r) * fv->linesize[2] + (size_t)x0, 8);
            h ^= (wy + wu * 0xBF58476D1CE4E5B9ULL + wv * 0x94D049BB133111EBULL);
            h = (h << 13) | (h >> 51);
        }
    }
    h ^= h >> 30; h *= 0xBF58476D1CE4E5B9ULL; h ^= h >> 27;
    return (uint32_t)h;
}

bool logos_ibc_equal_8x8(const logos62_frame_view_t *fv, int ax, int ay, int bx, int by, bool alpha_active) {
    if (fv->fmt == LOGOS62_PIX_RGB24) {
        /* Fast row-0 64-bit prefix reject before full 8-row check */
        const uint8_t *pa0 = fv->data[0] + (size_t)ay * fv->linesize[0] + (size_t)ax * 3u;
        const uint8_t *pb0 = fv->data[0] + (size_t)by * fv->linesize[0] + (size_t)bx * 3u;
        uint64_t wa, wb;
        memcpy(&wa, pa0, 8); memcpy(&wb, pb0, 8);
        if (wa != wb) return false;
        for (int r = 0; r < 8; r++) {
            const uint8_t *pa = fv->data[0] + (size_t)(ay + r) * fv->linesize[0] + (size_t)ax * 3u;
            const uint8_t *pb = fv->data[0] + (size_t)(by + r) * fv->linesize[0] + (size_t)bx * 3u;
            if (memcmp(pa, pb, 24) != 0) return false;
        }
        return true;
    }
    if (fv->fmt == LOGOS62_PIX_BGRX32 || fv->fmt == LOGOS62_PIX_BGRA32) {
        if (alpha_active) {
            for (int r = 0; r < 8; r++) {
                const uint8_t *pa = fv->data[0] + (size_t)(ay + r) * fv->linesize[0] + (size_t)ax * 4u;
                const uint8_t *pb = fv->data[0] + (size_t)(by + r) * fv->linesize[0] + (size_t)bx * 4u;
                if (memcmp(pa, pb, 32) != 0) return false;
            }
            return true;
        }
        for (int r = 0; r < 8; r++) {
            const uint8_t *pa = fv->data[0] + (size_t)(ay + r) * fv->linesize[0] + (size_t)ax * 4u;
            const uint8_t *pb = fv->data[0] + (size_t)(by + r) * fv->linesize[0] + (size_t)bx * 4u;
            for (int c = 0; c < 8; c++) {
                if (pa[4 * c] != pb[4 * c] || pa[4 * c + 1] != pb[4 * c + 1] || pa[4 * c + 2] != pb[4 * c + 2])
                    return false;
            }
        }
        return true;
    }
    for (int r = 0; r < 8; r++) {
        if (memcmp(fv->data[0] + (size_t)(ay + r) * fv->linesize[0] + (size_t)ax,
                   fv->data[0] + (size_t)(by + r) * fv->linesize[0] + (size_t)bx, 8) != 0) return false;
        if (memcmp(fv->data[1] + (size_t)(ay + r) * fv->linesize[1] + (size_t)ax,
                   fv->data[1] + (size_t)(by + r) * fv->linesize[1] + (size_t)bx, 8) != 0) return false;
        if (memcmp(fv->data[2] + (size_t)(ay + r) * fv->linesize[2] + (size_t)ax,
                   fv->data[2] + (size_t)(by + r) * fv->linesize[2] + (size_t)bx, 8) != 0) return false;
    }
    return true;
}

void logos_ibc_copy_8x8_mut(logos62_frame_mut_t *out, int dst_x, int dst_y, int src_x, int src_y) {
    if (out->fmt == LOGOS62_PIX_RGB24) {
        for (int r = 0; r < 8; r++) {
            memcpy(out->data[0] + (size_t)(dst_y + r) * out->linesize[0] + (size_t)dst_x * 3u,
                   out->data[0] + (size_t)(src_y + r) * out->linesize[0] + (size_t)src_x * 3u, 24);
        }
    } else if (out->fmt == LOGOS62_PIX_BGRX32 || out->fmt == LOGOS62_PIX_BGRA32) {
        for (int r = 0; r < 8; r++) {
            memcpy(out->data[0] + (size_t)(dst_y + r) * out->linesize[0] + (size_t)dst_x * 4u,
                   out->data[0] + (size_t)(src_y + r) * out->linesize[0] + (size_t)src_x * 4u, 32);
        }
    } else {
        for (int r = 0; r < 8; r++) {
            memcpy(out->data[0] + (size_t)(dst_y + r) * out->linesize[0] + (size_t)dst_x,
                   out->data[0] + (size_t)(src_y + r) * out->linesize[0] + (size_t)src_x, 8);
            memcpy(out->data[1] + (size_t)(dst_y + r) * out->linesize[1] + (size_t)dst_x,
                   out->data[1] + (size_t)(src_y + r) * out->linesize[1] + (size_t)src_x, 8);
            memcpy(out->data[2] + (size_t)(dst_y + r) * out->linesize[2] + (size_t)dst_x,
                   out->data[2] + (size_t)(src_y + r) * out->linesize[2] + (size_t)src_x, 8);
        }
    }
}

/* Sub-grid (% 8 != 0) kerning, character-advance, and scrolled-line candidate vectors */
static const int8_t SUBGRID_CANDS[20][2] = {
    {  9,  0}, { 10,  0}, { 11,  0}, { 12,  0}, { 13,  0}, { 14,  0}, { 15,  0}, { 18,  0},
    {  0, 17}, {  0, 18}, {  0, 19}, {  0, 20}, {  0, 21}, {  0, 22}, {  0, 25}, {  0, 28},
    {  3, 19}, { -3, 19}, {  5, 21}, { -5, 21}
};

static inline uint16_t pack_unaligned_code(int dx, int dy) {
    return (uint16_t)(0x8000u | (((uint16_t)dy & 0x7Fu) << 8) | (uint16_t)(dx + 64));
}

uint16_t logos_ibc_probe_unaligned(
    const logos62_frame_view_t *fv,
    int bx, int by, int tile_x0, int tile_y0, int N, int stripe_y0,
    bool alpha_active,
    int *last_dx, int *last_dy
) {
    int W = fv->width, H = fv->height;

    /* 1. Probe cached winning sub-grid vector first (locks onto scrolled windows in 1 check!) */
    if (*last_dx != 0 || *last_dy != 0) {
        int dx = *last_dx, dy = *last_dy;
        if (dy >= 0 && dy <= 127 && dx >= -64 && dx <= 191) {
            int rx = bx - dx, ry = by - dy;
            if (logos_ibc_is_causal(rx, ry, bx, by, tile_x0, tile_y0, N, stripe_y0, W, H) &&
                logos_ibc_equal_8x8(fv, bx, by, rx, ry, alpha_active)) {
                return pack_unaligned_code(dx, dy);
            }
        }
    }

    /* 2. Bounded 20-candidate sub-grid kerning & scroll probe */
    for (int i = 0; i < 20; i++) {
        int dx = SUBGRID_CANDS[i][0];
        int dy = SUBGRID_CANDS[i][1];
        int rx = bx - dx, ry = by - dy;
        if (logos_ibc_is_causal(rx, ry, bx, by, tile_x0, tile_y0, N, stripe_y0, W, H) &&
            logos_ibc_equal_8x8(fv, bx, by, rx, ry, alpha_active)) {
            *last_dx = dx;
            *last_dy = dy;
            return pack_unaligned_code(dx, dy);
        }
    }
    return 0u;
}

bool logos_ibc_decode_ref(
    uint16_t code, int32_t cur_b8,
    int bx, int by, int tile_x0, int tile_y0, int N, int mw, int my0, int W, int H,
    int *out_rx, int *out_ry
) {
    if (bx + 8 > W || by + 8 > H) return false;
    if ((code & 0x8000u) == 0u) {
        if (code == 0u) return false;
        int32_t ref_b8 = cur_b8 - (int32_t)code;
        if (ref_b8 < 0) return false;
        int rx, ry;
        logos_ibc_b8_to_xy(ref_b8, N, mw, my0, &rx, &ry);
        if (rx + 8 > W || ry + 8 > H) return false;
        *out_rx = rx;
        *out_ry = ry;
        return true;
    }
    int dy = (int)((code >> 8) & 0x7Fu);
    int dx = (int)(code & 0xFFu) - 64;
    int rx = bx - dx;
    int ry = by - dy;
    if (!logos_ibc_is_causal(rx, ry, bx, by, tile_x0, tile_y0, N, my0 * N, W, H)) return false;
    *out_rx = rx;
    *out_ry = ry;
    return true;
}
