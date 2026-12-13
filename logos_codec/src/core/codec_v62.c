#include "codec_v62.h"
#include "logos_codec.h"
#include "compat.h"
#include "bitstream.h"
#include "gf_math.h"
#include "predictors.h"
#include "tile_fold.h"
#include "ibc_frame.h"
#include "logos_simd.h"
#include <stdlib.h>
#include <string.h>

#if defined(_OPENMP)
#include <omp.h>
#endif

/* Delegated to unified core/predictors.h and core/bitstream.h */
#define zz8_enc    logos_zz8_enc
#define zz8_dec    logos_zz8_dec
#define clampi     logos_clampi
#define iabs       logos_iabs
#define med_p      logos_med_p
#define put_u32le  logos_put_u32le
#define get_u32le  logos_get_u32le
#define put_u16le  logos_put_u16le
#define get_u16le  logos_get_u16le

/* ============================================================================
 * PERSISTENT WORKSPACE (LAZY RING ALLOCATION — < 128 B STRUCT WHEN RING OFF!)
 * ============================================================================ */

typedef struct {
    uint8_t              *ring_slots;   /* Lazily allocated ONLY if max_ring > 0 */
    int16_t              *ring_htab;    /* Lazily allocated ONLY if max_ring > 0 */
    int32_t              *ibc_htab;     /* Up to 65536 entries (256 KB max) — ENCODER ONLY! */
    uint8_t              *ch_tiles;     /* Active N x N channel tiles */
    uint8_t              *sub8_tiles;   /* Active 8x8 missed sub-blocks from partial IBC tiles */
    uint8_t              *sub8_cts;     /* 2-bit CT for sub8 tiles */
    uint16_t             *ibc_dists;    /* 2B back-ref distances for 8x8 IBC hits */
    uint8_t              *ibc_masks;    /* 4b (N=16) or 16b (N=32) IBC hit mask per Intra tile */
    uint8_t              *sbuf;
    uint8_t              *routes;
    uint8_t              *cts;
    size_t                ch_cap, sub8_cap, sbuf_cap, routes_cap;
} ws62_t;

struct logos62_ctx_s {
    int max_width, max_height, max_threads;
    ws62_t ws[LOGOS62_MAX_THREADS];
};

logos62_ctx_t *logos62_ctx_create(int max_width, int max_height, int max_threads) {
    logos62_ctx_t *ctx = (logos62_ctx_t *)calloc(1, sizeof(logos62_ctx_t));
    if (!ctx) return NULL;
    ctx->max_width   = ((max_width + 31) / 32) * 32;
    ctx->max_height  = ((max_height + 31) / 32) * 32;
    ctx->max_threads = clampi(max_threads, 1, LOGOS62_MAX_THREADS);
    size_t max_px  = (size_t)ctx->max_width * (size_t)ctx->max_height;
    size_t max_t16 = (max_px / 256u) + 128u;
    size_t max_b8  = (max_px / 64u)  + 256u;

    for (int t = 0; t < ctx->max_threads; t++) {
        size_t div = (t == 0) ? 1u : 2u;
        size_t ch_sz = (max_px * 4u) / div + 131072u;
        size_t sb_sz = ch_sz + ch_sz / 4u + 131072u;
        size_t rt_sz = (max_t16 / div) + 512u;
        size_t b8_n  = (max_b8 / div) + 512u;
        ctx->ws[t].ibc_htab   = (int32_t *)malloc(65536u * sizeof(int32_t));
        ctx->ws[t].ch_tiles   = (uint8_t *)malloc(ch_sz); ctx->ws[t].ch_cap = ch_sz;
        ctx->ws[t].sub8_tiles = (uint8_t *)malloc(ch_sz); ctx->ws[t].sub8_cap = ch_sz;
        ctx->ws[t].sub8_cts   = (uint8_t *)malloc(b8_n);
        ctx->ws[t].ibc_dists  = (uint16_t *)malloc(b8_n * sizeof(uint16_t));
        ctx->ws[t].ibc_masks  = (uint8_t *)malloc(rt_sz * 2u);
        ctx->ws[t].sbuf       = (uint8_t *)malloc(sb_sz); ctx->ws[t].sbuf_cap = sb_sz;
        ctx->ws[t].routes     = (uint8_t *)malloc(rt_sz); ctx->ws[t].routes_cap = rt_sz;
        ctx->ws[t].cts        = (uint8_t *)malloc(rt_sz);
    }
    return ctx;
}

void logos62_ctx_destroy(logos62_ctx_t *ctx) {
    if (!ctx) return;
    for (int t = 0; t < ctx->max_threads; t++) {
        free(ctx->ws[t].ring_slots); free(ctx->ws[t].ring_htab);
        free(ctx->ws[t].ibc_htab);
        free(ctx->ws[t].ch_tiles);   free(ctx->ws[t].sub8_tiles);
        free(ctx->ws[t].sub8_cts);   free(ctx->ws[t].ibc_dists);
        free(ctx->ws[t].ibc_masks);  free(ctx->ws[t].sbuf);
        free(ctx->ws[t].routes);     free(ctx->ws[t].cts);
    }
    free(ctx);
}

size_t logos62_frame_raw_bytes(int width, int height, logos62_pixfmt_t fmt) {
    if (width <= 0 || height <= 0) return 0;
    size_t px = (size_t)width * (size_t)height;
    switch (fmt) {
        case LOGOS62_PIX_RGB24: case LOGOS62_PIX_I444: return px * 3u;
        case LOGOS62_PIX_BGRX32: case LOGOS62_PIX_BGRA32: return px * 4u;
        case LOGOS62_PIX_NV12:
        case LOGOS62_PIX_I420: {
            size_t cw = (size_t)((width + 1) / 2);
            size_t ch = (size_t)((height + 1) / 2);
            return px + 2u * cw * ch;
        }
        default: return 0;
    }
}

/* ============================================================================
 * CONFIGURABLE O(1) HASHED TILE RING + SECTIONED CLZ RICE + RLE-RICE + PAL
 * Header byte:
 *   0x00..0x3F : COLD_IDLE run (1..64)
 *   0x40..0x7F : COLD_CONST run (1..64) + 1B val
 *   0x80..0xBF : HEAT_DELTA [10 | 00 | k:3 | is_rle:1]
 *   0xC0..0xCF : RAW_SHIELD run (1..16)
 *   0xD0 / 0xD1: GF4_PALETTE / GF2_PALETTE
 *   0xDF       : EXT_RING_HIT (>32 slots) + 1B slot (0..255) -> 2B total!
 *   0xE0..0xFF : FAST_RING_HIT (slots 0..31) -> 1B total!
 * ============================================================================ */

static inline uint32_t hash_tile62(const uint8_t *tile, int n_sym, uint32_t mask) {
    uint64_t w0, w1, w2, w3; int step = n_sym >> 2;
    memcpy(&w0, tile, 8); memcpy(&w1, tile + step, 8);
    memcpy(&w2, tile + step * 2, 8); memcpy(&w3, tile + n_sym - 8, 8);
    uint64_t h = (w0 ^ (w1 * 0x9E3779B97F4A7C15ULL)) + (w2 ^ (w3 * 0xBF58476D1CE4E5B9ULL));
    h ^= h >> 30; h *= 0x94D049BB133111EBULL; h ^= h >> 27;
    return (uint32_t)(h & mask);
}

static inline uint32_t ring_htab_size_for(uint16_t max_slots) {
    if (max_slots == 0) return 0;
    uint32_t sz = 64;
    while (sz < (uint32_t)max_slots * 4u && sz < LOGOS62_MAX_RING_HTAB) sz <<= 1;
    return sz;
}

static inline bool ring_reset(ws62_t *ws, uint16_t max_slots, uint16_t *h, uint16_t *c) {
    *h = 0; *c = 0;
    if (max_slots == 0) return true;
    if (!ws->ring_slots) ws->ring_slots = (uint8_t *)malloc((size_t)LOGOS62_MAX_RING_SLOTS * 1024u);
    if (!ws->ring_htab)  ws->ring_htab  = (int16_t *)malloc((size_t)LOGOS62_MAX_RING_HTAB * sizeof(int16_t));
    if (!ws->ring_slots || !ws->ring_htab) return false;
    uint32_t hsz = ring_htab_size_for(max_slots);
    for (uint32_t i = 0; i < hsz; i++) ws->ring_htab[i] = -1;
    return true;
}

static inline void ring_push(ws62_t *ws, uint16_t max_slots, uint16_t *h, uint16_t *c, const uint8_t *t, int n_sym) {
    if (max_slots == 0) return;
    uint16_t s = *h;
    memcpy(ws->ring_slots + (size_t)s * 1024u, t, (size_t)n_sym);
    uint32_t hmask = ring_htab_size_for(max_slots) - 1u;
    ws->ring_htab[hash_tile62(t, n_sym, hmask)] = (int16_t)s;
    *h = (uint16_t)((s + 1u) & (max_slots - 1u));
    if (*c < max_slots) (*c)++;
}

static inline int ring_find(const ws62_t *ws, uint16_t max_slots, uint16_t c, const uint8_t *t, int n_sym) {
    if (max_slots == 0 || c == 0) return -1;
    uint32_t hmask = ring_htab_size_for(max_slots) - 1u;
    int16_t s = ws->ring_htab[hash_tile62(t, n_sym, hmask)];
    if (s >= 0 && s < (int16_t)c && memcmp(ws->ring_slots + (size_t)s * 1024u, t, (size_t)n_sym) == 0) return (int)s;
    return -1;
}

static inline bool tile_is_const_u64(const uint8_t *cur, int n_sym, uint8_t *c0_out) {
    uint8_t c0 = cur[0];
    uint64_t pat = (uint64_t)c0 * 0x0101010101010101ULL;
    for (int i = 0; i < n_sym; i += 8) {
        uint64_t w;
        memcpy(&w, cur + i, 8u);
        if (w != pat) return false;
    }
    *c0_out = c0;
    return true;
}

static size_t compress_tile_stream62(
    ws62_t *ws, const uint8_t *tiles, size_t n_tiles, int N, uint16_t max_ring, bool enable_gf_fold,
    uint8_t *dst, size_t dst_cap, logos62_stats_t *st
) {
    int n_sym = N * N;
    uint8_t tmp[2200], tmp_gf[400];
    const uint8_t *prev = NULL;
    uint16_t rh = 0, rc = 0;
    if (!ring_reset(ws, max_ring, &rh, &rc)) return 0;

    size_t out_pos = 0;
    int coal_type = 0, coal_cnt = 0; uint8_t coal_val = 0; size_t coal_hdr_pos = 0;

    for (size_t t = 0; t < n_tiles; t++) {
        const uint8_t *cur = tiles + t * (size_t)n_sym;
        if (prev && memcmp(cur, prev, (size_t)n_sym) == 0) {
            if (coal_type == 1 && coal_cnt < 64) { dst[coal_hdr_pos] = (uint8_t)coal_cnt; coal_cnt++; }
            else {
                if (out_pos + 1 > dst_cap) return 0;
                coal_hdr_pos = out_pos; dst[out_pos++] = 0x00u; coal_type = 1; coal_cnt = 1;
                if (st) st->header_bytes++;
            }
            continue;
        }
        uint8_t c0 = 0;
        if (tile_is_const_u64(cur, n_sym, &c0)) {
            if (coal_type == 2 && coal_val == c0 && coal_cnt < 64) { dst[coal_hdr_pos] = (uint8_t)(0x40u | (uint8_t)coal_cnt); coal_cnt++; }
            else {
                if (out_pos + 2 > dst_cap) return 0;
                coal_hdr_pos = out_pos; dst[out_pos++] = 0x40u; dst[out_pos++] = c0;
                coal_type = 2; coal_val = c0; coal_cnt = 1; if (st) st->header_bytes++;
            }
            prev = cur;
            ring_push(ws, max_ring, &rh, &rc, cur, n_sym);
            continue;
        }
        int rslot = ring_find(ws, max_ring, rc, cur, n_sym);
        if (rslot >= 0) {
            coal_type = 0;
            if (rslot < 32) {
                if (out_pos + 1 > dst_cap) return 0;
                dst[out_pos++] = (uint8_t)(0xE0u | (uint8_t)rslot);
                if (st) st->header_bytes++;
            } else {
                if (out_pos + 2 > dst_cap) return 0;
                dst[out_pos++] = 0xDFu; dst[out_pos++] = (uint8_t)rslot;
                if (st) st->header_bytes += 2;
            }
            prev = cur;
            if (st) st->ring_hits++;
            continue;
        }

        uint64_t exact_e = 0, nz_sum = 0; int n_zero = 0;
        for (int i = 1; i < n_sym; i++) {
            uint8_t v = cur[i]; exact_e += v;
            if (v == 0u) n_zero++; else nz_sum += (uint64_t)(v - 1u);
        }
        int n_body = n_sym - 1;
        size_t best_len = (size_t)n_sym; uint8_t best_hdr = 0xC0u; const uint8_t *best_ptr = cur; int best_type = 0;

        if (exact_e < (uint64_t)n_body * 82ULL) {
            if (n_zero * 100 >= n_body * 52) {
                int n_nz = n_body - n_zero;
                uint64_t sc = (n_nz > 0) ? ((nz_sum * 7ULL) / ((uint64_t)n_nz * 10ULL)) : 0ULL;
                uint8_t k = 0; while (k < 5 && ((1ULL << k) <= sc)) k++;
                size_t len = logos_enc_rle_rice_n(cur, n_sym, k, tmp, sizeof(tmp));
                if (len < best_len) { best_len = len; best_hdr = (uint8_t)(0x80u | ((k & 7u) << 1) | 1u); best_ptr = tmp; best_type = 2; }
            } else {
                uint64_t sc = (exact_e * 7ULL) / ((uint64_t)n_body * 10ULL);
                uint8_t k = 0; while (k < 5 && ((1ULL << k) <= sc)) k++;
                size_t len = logos_enc_rice_n(cur, n_sym, k, tmp, sizeof(tmp));
                if (len < best_len) { best_len = len; best_hdr = (uint8_t)(0x80u | ((k & 7u) << 1) | 0u); best_ptr = tmp; best_type = 1; }
            }
        }
        if (best_len > (size_t)(n_sym / 4 + 4)) {
            uint8_t pal[4]; int u = 0; bool ok = true;
            for (int i = 0; i < n_sym; i++) {
                uint8_t v = cur[i]; int f = -1;
                for (int j = 0; j < u; j++) if (pal[j] == v) { f = j; break; }
                if (f < 0) { if (u >= 4) { ok = false; break; } pal[u++] = v; }
            }
            if (ok && u <= 2 && (size_t)(2 + n_sym / 8) < best_len) {
                tmp[0] = pal[0]; tmp[1] = (u == 2) ? pal[1] : pal[0];
                for (int g = 0; g < n_sym / 8; g++) {
                    uint8_t m = 0;
                    for (int j = 0; j < 8; j++) m = (uint8_t)((m << 1) | (cur[g*8+j] == tmp[1] ? 1u : 0u));
                    tmp[2 + g] = m;
                }
                best_len = (size_t)(2 + n_sym / 8); best_hdr = LOGOS_TAG_PAL_GF2; best_ptr = tmp; best_type = 3;
            } else if (ok && u <= 4 && (size_t)(4 + n_sym / 4) < best_len) {
                for (int j = 0; j < 4; j++) tmp[j] = (j < u) ? pal[j] : pal[0];
                for (int g = 0; g < n_sym / 4; g++) {
                    uint8_t b = 0;
                    for (int j = 0; j < 4; j++) {
                        uint8_t v = cur[g*4+j], id = 0;
                        for (int q = 1; q < u; q++) if (pal[q] == v) { id = (uint8_t)q; break; }
                        b = (uint8_t)((b << 2) | id);
                    }
                    tmp[4 + g] = b;
                }
                best_len = (size_t)(4 + n_sym / 4); best_hdr = LOGOS_TAG_PAL_GF4; best_ptr = tmp; best_type = 3;
            }
        }
        /* Unified Quad-Adaptive 16x16 / 8x8 GF fast path (gated at best_len > 40B) */
        if (enable_gf_fold && N == 16 && best_len > 40u) {
            size_t lgf = logos_enc_quad_gf_tile16(cur, tmp_gf);
            if (lgf < best_len) {
                best_len = lgf; best_hdr = LOGOS_TAG_QUAD_GF_RAW; best_ptr = tmp_gf; best_type = 4;
            }
        }

        if (best_type == 0) {
            if (coal_type == 3 && coal_cnt < 16) {
                if (out_pos + (size_t)n_sym > dst_cap) return 0;
                dst[coal_hdr_pos] = (uint8_t)(0xC0u | (uint8_t)coal_cnt);
                memcpy(dst + out_pos, cur, (size_t)n_sym); out_pos += (size_t)n_sym; coal_cnt++;
            } else {
                if (out_pos + 1u + (size_t)n_sym > dst_cap) return 0;
                coal_hdr_pos = out_pos; dst[out_pos++] = 0xC0u;
                memcpy(dst + out_pos, cur, (size_t)n_sym); out_pos += (size_t)n_sym;
                coal_type = 3; coal_cnt = 1; if (st) st->header_bytes++;
            }
        } else {
            coal_type = 0; if (out_pos + 1u + best_len > dst_cap) return 0;
            dst[out_pos++] = best_hdr; memcpy(dst + out_pos, best_ptr, best_len); out_pos += best_len;
            if (st) {
                st->header_bytes++;
                if (best_type == 3) st->pal_hits++;
                else if (best_type == 4) st->gf_fold_hits++;
            }
        }
        prev = cur;
        ring_push(ws, max_ring, &rh, &rc, cur, n_sym);
    }
    return out_pos;
}

static bool decompress_tile_stream62(
    ws62_t *ws, const uint8_t *src, size_t src_len,
    uint8_t *tiles_out, size_t n_tiles, int N, uint16_t max_ring
) {
    static const uint8_t ZERO_TILE[1024] = {0};
    int n_sym = N * N;
    const uint8_t *prev = ZERO_TILE;
    uint16_t rh = 0, rc = 0;
    if (!ring_reset(ws, max_ring, &rh, &rc)) return false;
    size_t in_pos = 0, t = 0;
    while (t < n_tiles && in_pos < src_len) {
        uint8_t hdr = src[in_pos++], top2 = (uint8_t)(hdr >> 6);
        if (top2 == 0u) {
            int run = (int)(hdr & 0x3Fu) + 1;
            for (int r = 0; r < run && t < n_tiles; r++, t++) memcpy(tiles_out + t * (size_t)n_sym, prev, (size_t)n_sym);
        } else if (top2 == 1u) {
            if (in_pos >= src_len) return false;
            int run = (int)(hdr & 0x3Fu) + 1;
            uint8_t c0 = src[in_pos++];
            size_t avail = n_tiles - t;
            size_t cnt = ((size_t)run < avail) ? (size_t)run : avail;
            uint8_t *first_dst = tiles_out + t * (size_t)n_sym;
            memset(first_dst, c0, cnt * (size_t)n_sym);
            t += cnt;
            prev = first_dst;
            ring_push(ws, max_ring, &rh, &rc, prev, n_sym);
        } else if (top2 == 2u) {
            uint8_t k = (uint8_t)((hdr >> 1) & 7u), is_rle = (uint8_t)(hdr & 1u);
            uint8_t *dst_t = tiles_out + t * (size_t)n_sym; size_t used = 0;
            bool ok = is_rle ? logos_dec_rle_rice_n(src + in_pos, src_len - in_pos, n_sym, k, dst_t, &used)
                             : logos_dec_rice_n(src + in_pos, src_len - in_pos, n_sym, k, dst_t, &used);
            if (!ok) return false;
            in_pos += used; prev = dst_t; ring_push(ws, max_ring, &rh, &rc, dst_t, n_sym); t++;
        } else if ((hdr & 0xE0u) == 0xE0u) {
            uint16_t slot = (uint16_t)(hdr & 0x1Fu); if (slot >= rc) return false;
            uint8_t *dst_t = tiles_out + t * (size_t)n_sym;
            memcpy(dst_t, ws->ring_slots + (size_t)slot * 1024u, (size_t)n_sym); prev = dst_t; t++;
        } else if (hdr == 0xDFu) {
            if (in_pos >= src_len) return false;
            uint16_t slot = (uint16_t)src[in_pos++]; if (slot >= rc) return false;
            uint8_t *dst_t = tiles_out + t * (size_t)n_sym;
            memcpy(dst_t, ws->ring_slots + (size_t)slot * 1024u, (size_t)n_sym); prev = dst_t; t++;
        } else if ((hdr & 0xF0u) == 0xC0u) {
            int run = (int)(hdr & 0x0Fu) + 1;
            for (int r = 0; r < run && t < n_tiles; r++, t++) {
                if (in_pos + (size_t)n_sym > src_len) return false;
                uint8_t *dst_t = tiles_out + t * (size_t)n_sym;
                memcpy(dst_t, src + in_pos, (size_t)n_sym); in_pos += (size_t)n_sym;
                prev = dst_t; ring_push(ws, max_ring, &rh, &rc, dst_t, n_sym);
            }
        } else if (hdr == LOGOS_TAG_QUAD_GF_RAW) {
            if (N != 16) return false;
            size_t used = 0; uint8_t *dst_t = tiles_out + t * 256u;
            if (!logos_dec_quad_gf_tile16(src + in_pos, src_len - in_pos, dst_t, &used)) return false;
            in_pos += used; prev = dst_t; ring_push(ws, max_ring, &rh, &rc, dst_t, 256); t++;
        } else if (hdr == LOGOS_TAG_PAL_GF2) {
            if (in_pos + 2u + (size_t)(n_sym / 8) > src_len) return false;
            uint8_t p0 = src[in_pos++], p1 = src[in_pos++]; uint8_t *dst_t = tiles_out + t * (size_t)n_sym;
            for (int g = 0; g < n_sym / 8; g++) {
                uint8_t m = src[in_pos++];
                for (int j = 0; j < 8; j++) dst_t[g * 8 + j] = ((m >> (7 - j)) & 1u) ? p1 : p0;
            }
            prev = dst_t; ring_push(ws, max_ring, &rh, &rc, dst_t, n_sym); t++;
        } else if (hdr == LOGOS_TAG_PAL_GF4) {
            if (in_pos + 4u + (size_t)(n_sym / 4) > src_len) return false;
            const uint8_t *pal = src + in_pos; in_pos += 4; uint8_t *dst_t = tiles_out + t * (size_t)n_sym;
            for (int g = 0; g < n_sym / 4; g++) {
                uint8_t b = src[in_pos++];
                dst_t[4 * g + 0] = pal[(b >> 6) & 3u]; dst_t[4 * g + 1] = pal[(b >> 4) & 3u];
                dst_t[4 * g + 2] = pal[(b >> 2) & 3u]; dst_t[4 * g + 3] = pal[b & 3u];
            }
            prev = dst_t; ring_push(ws, max_ring, &rh, &rc, dst_t, n_sym); t++;
        } else {
            return false;
        }
    }
    return (t == n_tiles);
}

/* ============================================================================
 * FORMAT EXTRACTORS / WRITERS + 8x8 FRAME-MEMORY IBC HASH & COPY HELPERS
 * ============================================================================ */

static void extract_tile_444(const logos62_frame_view_t *fv, int x0, int y0, int N,
                             uint8_t *c0, uint8_t *c1, uint8_t *c2, uint8_t *ca) {
    bool fast = (x0 >= 0 && y0 >= 0 && x0 + N <= fv->width && y0 + N <= fv->height);
    if (fast && (fv->fmt == LOGOS62_PIX_BGRX32 || fv->fmt == LOGOS62_PIX_BGRA32)) {
        bool has_a = (fv->fmt == LOGOS62_PIX_BGRA32 && ca != NULL);
        if ((N & 15) == 0) {
            logos_simd_bgra_extract_tile(
                fv->data[0] + (size_t)y0 * fv->linesize[0] + (size_t)x0 * 4u,
                fv->linesize[0], N, c0, c1, c2, has_a ? ca : NULL);
            return;
        }
        for (int r = 0; r < N; r++) {
            const uint8_t *row = fv->data[0] + (size_t)(y0+r)*fv->linesize[0] + (size_t)x0*4u;
            for (int c = 0; c < N; c++) {
                int k = r*N + c; c2[k]=row[4*c+0]; c0[k]=row[4*c+1]; c1[k]=row[4*c+2];
                if (has_a) ca[k]=row[4*c+3];
            }
        }
        return;
    }
    if (fast && fv->fmt == LOGOS62_PIX_RGB24) {
        for (int r = 0; r < N; r++) {
            const uint8_t *row = fv->data[0] + (size_t)(y0+r)*fv->linesize[0] + (size_t)x0*3u;
            for (int c = 0; c < N; c++) { int k=r*N+c; c1[k]=row[3*c+0]; c0[k]=row[3*c+1]; c2[k]=row[3*c+2]; }
        }
        return;
    }
    if (fast && fv->fmt == LOGOS62_PIX_I444) {
        for (int r = 0; r < N; r++) {
            memcpy(c0+r*N, fv->data[0]+(size_t)(y0+r)*fv->linesize[0]+(size_t)x0, (size_t)N);
            memcpy(c1+r*N, fv->data[1]+(size_t)(y0+r)*fv->linesize[1]+(size_t)x0, (size_t)N);
            memcpy(c2+r*N, fv->data[2]+(size_t)(y0+r)*fv->linesize[2]+(size_t)x0, (size_t)N);
        }
        return;
    }
    for (int r = 0; r < N; r++) {
        int cy = clampi(y0+r, 0, fv->height-1);
        for (int c = 0; c < N; c++) {
            int cx = clampi(x0+c, 0, fv->width-1), k = r*N+c;
            if (fv->fmt == LOGOS62_PIX_RGB24) {
                const uint8_t *p = fv->data[0] + (size_t)cy*fv->linesize[0] + (size_t)cx*3u;
                c1[k]=p[0]; c0[k]=p[1]; c2[k]=p[2];
            } else if (fv->fmt == LOGOS62_PIX_BGRX32 || fv->fmt == LOGOS62_PIX_BGRA32) {
                const uint8_t *p = fv->data[0] + (size_t)cy*fv->linesize[0] + (size_t)cx*4u;
                c2[k]=p[0]; c0[k]=p[1]; c1[k]=p[2];
                if (ca) ca[k] = (fv->fmt == LOGOS62_PIX_BGRA32) ? p[3] : 0xFFu;
            } else {
                c0[k]=fv->data[0][(size_t)cy*fv->linesize[0]+(size_t)cx];
                c1[k]=fv->data[1][(size_t)cy*fv->linesize[1]+(size_t)cx];
                c2[k]=fv->data[2][(size_t)cy*fv->linesize[2]+(size_t)cx];
            }
        }
    }
}

static void write_tile_444(logos62_frame_mut_t *out, int x0, int y0, int N,
                           const uint8_t *c0, const uint8_t *c1, const uint8_t *c2, const uint8_t *ca) {
    int rm = (y0+N<=out->height)?N:(out->height-y0), cm = (x0+N<=out->width)?N:(out->width-x0);
    if (rm <= 0 || cm <= 0) return;
    if (out->fmt == LOGOS62_PIX_BGRX32 || out->fmt == LOGOS62_PIX_BGRA32) {
        bool has_a = (out->fmt == LOGOS62_PIX_BGRA32 && ca != NULL);
        if (rm == N && cm == N && (N & 15) == 0) {
            logos_simd_bgra_write_tile(
                out->data[0] + (size_t)y0 * out->linesize[0] + (size_t)x0 * 4u,
                out->linesize[0], N, c0, c1, c2, has_a ? ca : NULL);
            return;
        }
        for (int r = 0; r < rm; r++) {
            uint8_t *row = out->data[0] + (size_t)(y0+r)*out->linesize[0] + (size_t)x0*4u;
            for (int c = 0; c < cm; c++) { int k=r*N+c; row[4*c]=c2[k]; row[4*c+1]=c0[k]; row[4*c+2]=c1[k]; row[4*c+3]=has_a?ca[k]:0xFFu; }
        }
    } else if (out->fmt == LOGOS62_PIX_RGB24) {
        for (int r = 0; r < rm; r++) {
            uint8_t *row = out->data[0] + (size_t)(y0+r)*out->linesize[0] + (size_t)x0*3u;
            for (int c = 0; c < cm; c++) { int k=r*N+c; row[3*c]=c1[k]; row[3*c+1]=c0[k]; row[3*c+2]=c2[k]; }
        }
    } else {
        for (int r = 0; r < rm; r++) {
            memcpy(out->data[0]+(size_t)(y0+r)*out->linesize[0]+(size_t)x0, c0+r*N, (size_t)cm);
            memcpy(out->data[1]+(size_t)(y0+r)*out->linesize[1]+(size_t)x0, c1+r*N, (size_t)cm);
            memcpy(out->data[2]+(size_t)(y0+r)*out->linesize[2]+(size_t)x0, c2+r*N, (size_t)cm);
        }
    }
}



static void extract_tile_420(const logos62_frame_view_t *fv, int x0, int y0, int N,
                             uint8_t *py, uint8_t *pu, uint8_t *pv) {
    int cw=(fv->width+1)/2, ch=(fv->height+1)/2, hN=N/2;
    for (int r=0; r<N; r++) {
        const uint8_t *row = fv->data[0] + (size_t)clampi(y0+r,0,fv->height-1)*fv->linesize[0];
        if (x0>=0 && x0+N<=fv->width) memcpy(py+r*N, row+x0, (size_t)N);
        else for (int c=0; c<N; c++) py[r*N+c] = row[clampi(x0+c,0,fv->width-1)];
    }
    int cx0=x0/2, cy0=y0/2;
    if (fv->fmt == LOGOS62_PIX_NV12) {
        for (int r=0; r<hN; r++) {
            const uint8_t *uv = fv->data[1] + (size_t)clampi(cy0+r,0,ch-1)*fv->linesize[1];
            if (cx0 >= 0 && cx0 + hN <= cw) {
                const uint8_t *p = uv + (size_t)cx0 * 2u;
                for (int c=0; c<hN; c++) { pu[r*hN+c]=p[2*c]; pv[r*hN+c]=p[2*c+1]; }
            } else {
                for (int c=0; c<hN; c++) { int sx=clampi(cx0+c,0,cw-1); pu[r*hN+c]=uv[2*sx]; pv[r*hN+c]=uv[2*sx+1]; }
            }
        }
    } else {
        for (int r=0; r<hN; r++) {
            int sy = clampi(cy0+r,0,ch-1);
            const uint8_t *ur = fv->data[1]+(size_t)sy*fv->linesize[1], *vr = fv->data[2]+(size_t)sy*fv->linesize[2];
            if (cx0 >= 0 && cx0 + hN <= cw) {
                memcpy(pu + r * hN, ur + cx0, (size_t)hN);
                memcpy(pv + r * hN, vr + cx0, (size_t)hN);
            } else {
                for (int c=0; c<hN; c++) { int sx=clampi(cx0+c,0,cw-1); pu[r*hN+c]=ur[sx]; pv[r*hN+c]=vr[sx]; }
            }
        }
    }
}

/* Direct row-compare fast paths for P-frame SKIP (avoids 2x planar extract on unchanged tiles!) */
static inline bool tile_equal_444(
    const logos62_frame_view_t *c, const logos62_frame_view_t *p, int x0, int y0, int N, bool alpha_active
) {
    if (c->fmt == LOGOS62_PIX_BGRX32 || (c->fmt == LOGOS62_PIX_BGRA32 && !alpha_active)) return false;
    int rm = (y0 + N <= c->height) ? N : (c->height - y0);
    int cm = (x0 + N <= c->width)  ? N : (c->width - x0);
    if (c->fmt == LOGOS62_PIX_I444) {
        for (int ch = 0; ch < 3; ch++)
            for (int r = 0; r < rm; r++)
                if (memcmp(c->data[ch] + (size_t)(y0 + r) * c->linesize[ch] + (size_t)x0,
                           p->data[ch] + (size_t)(y0 + r) * p->linesize[ch] + (size_t)x0, (size_t)cm) != 0) return false;
        return true;
    }
    size_t bpp = (c->fmt == LOGOS62_PIX_RGB24) ? 3u : 4u;
    size_t rb = (size_t)cm * bpp;
    for (int r = 0; r < rm; r++)
        if (memcmp(c->data[0] + (size_t)(y0 + r) * c->linesize[0] + (size_t)x0 * bpp,
                   p->data[0] + (size_t)(y0 + r) * p->linesize[0] + (size_t)x0 * bpp, rb) != 0) return false;
    return true;
}

static inline bool tile_equal_420(
    const logos62_frame_view_t *c, const logos62_frame_view_t *p, int x0, int y0, int N
) {
    int rm = (y0 + N <= c->height) ? N : (c->height - y0);
    int cm = (x0 + N <= c->width)  ? N : (c->width - x0);
    for (int r = 0; r < rm; r++)
        if (memcmp(c->data[0] + (size_t)(y0 + r) * c->linesize[0] + (size_t)x0,
                   p->data[0] + (size_t)(y0 + r) * p->linesize[0] + (size_t)x0, (size_t)cm) != 0) return false;
    int cw = (c->width + 1) / 2, ch = (c->height + 1) / 2, hN = N / 2, cx0 = x0 / 2, cy0 = y0 / 2;
    int crm = (cy0 + hN <= ch) ? hN : (ch - cy0), ccm = (cx0 + hN <= cw) ? hN : (cw - cx0);
    if (c->fmt == LOGOS62_PIX_NV12) {
        for (int r = 0; r < crm; r++)
            if (memcmp(c->data[1] + (size_t)(cy0 + r) * c->linesize[1] + (size_t)cx0 * 2u,
                       p->data[1] + (size_t)(cy0 + r) * p->linesize[1] + (size_t)cx0 * 2u, (size_t)ccm * 2u) != 0) return false;
    } else {
        for (int ch_i = 1; ch_i <= 2; ch_i++)
            for (int r = 0; r < crm; r++)
                if (memcmp(c->data[ch_i] + (size_t)(cy0 + r) * c->linesize[ch_i] + (size_t)cx0,
                           p->data[ch_i] + (size_t)(cy0 + r) * p->linesize[ch_i] + (size_t)cx0, (size_t)ccm) != 0) return false;
    }
    return true;
}

/* Direct row-copy fast path for SKIP (rt==0) and interior GMV_EXACT (rt==1) — zero planar unpack/repack! */
static inline bool copy_tile_direct_444(
    logos62_frame_mut_t *out, const logos62_frame_view_t *prev, int x0, int y0, int sx0, int sy0, int N, bool alpha_active
) {
    int rm = (y0 + N <= out->height) ? N : (out->height - y0);
    int cm = (x0 + N <= out->width)  ? N : (out->width - x0);
    if (rm <= 0 || cm <= 0) return true;
    if (sx0 < 0 || sy0 < 0 || sx0 + cm > prev->width || sy0 + rm > prev->height) return false;
    if (out->fmt == LOGOS62_PIX_BGRA32 && !alpha_active) return false; /* opaque alpha writes 0xFF */
    if (out->fmt == LOGOS62_PIX_I444) {
        for (int p = 0; p < 3; p++) {
            for (int r = 0; r < rm; r++)
                memcpy(out->data[p] + (size_t)(y0 + r) * out->linesize[p] + (size_t)x0,
                       prev->data[p] + (size_t)(sy0 + r) * prev->linesize[p] + (size_t)sx0, (size_t)cm);
        }
    } else {
        size_t bpp = (out->fmt == LOGOS62_PIX_RGB24) ? 3u : 4u;
        size_t row_b = (size_t)cm * bpp;
        for (int r = 0; r < rm; r++)
            memcpy(out->data[0] + (size_t)(y0 + r) * out->linesize[0] + (size_t)x0 * bpp,
                   prev->data[0] + (size_t)(sy0 + r) * prev->linesize[0] + (size_t)sx0 * bpp, row_b);
    }
    return true;
}

static inline bool copy_tile_direct_420(
    logos62_frame_mut_t *out, const logos62_frame_view_t *prev, int x0, int y0, int sx0, int sy0, int N
) {
    int rm = (y0 + N <= out->height) ? N : (out->height - y0);
    int cm = (x0 + N <= out->width)  ? N : (out->width - x0);
    if (rm <= 0 || cm <= 0) return true;
    int cw = (out->width + 1) / 2, ch = (out->height + 1) / 2, hN = N / 2;
    int cx0 = x0 / 2, cy0 = y0 / 2, scx0 = sx0 / 2, scy0 = sy0 / 2;
    int crm = (cy0 + hN <= ch) ? hN : (ch - cy0);
    int ccm = (cx0 + hN <= cw) ? hN : (cw - cx0);
    if (sx0 < 0 || sy0 < 0 || sx0 + cm > prev->width || sy0 + rm > prev->height) return false;
    if (scx0 < 0 || scy0 < 0 || scx0 + ccm > cw || scy0 + crm > ch) return false;
    for (int r = 0; r < rm; r++)
        memcpy(out->data[0] + (size_t)(y0 + r) * out->linesize[0] + (size_t)x0,
               prev->data[0] + (size_t)(sy0 + r) * prev->linesize[0] + (size_t)sx0, (size_t)cm);
    if (out->fmt == LOGOS62_PIX_NV12) {
        for (int r = 0; r < crm; r++)
            memcpy(out->data[1] + (size_t)(cy0 + r) * out->linesize[1] + (size_t)cx0 * 2u,
                   prev->data[1] + (size_t)(scy0 + r) * prev->linesize[1] + (size_t)scx0 * 2u, (size_t)ccm * 2u);
    } else {
        for (int p = 1; p <= 2; p++)
            for (int r = 0; r < crm; r++)
                memcpy(out->data[p] + (size_t)(cy0 + r) * out->linesize[p] + (size_t)cx0,
                       prev->data[p] + (size_t)(scy0 + r) * prev->linesize[p] + (size_t)scx0, (size_t)ccm);
    }
    return true;
}

static void write_tile_420(logos62_frame_mut_t *out, int x0, int y0, int N,
                           const uint8_t *py, const uint8_t *pu, const uint8_t *pv) {
    int rm=(y0+N<=out->height)?N:(out->height-y0), cm=(x0+N<=out->width)?N:(out->width-x0);
    for (int r=0; r<rm; r++) memcpy(out->data[0]+(size_t)(y0+r)*out->linesize[0]+(size_t)x0, py+r*N, (size_t)cm);
    int cw=(out->width+1)/2, ch=(out->height+1)/2, hN=N/2, cx0=x0/2, cy0=y0/2;
    int crm=(cy0+hN<=ch)?hN:(ch-cy0), ccm=(cx0+hN<=cw)?hN:(cw-cx0);
    if (out->fmt == LOGOS62_PIX_NV12) {
        for (int r=0; r<crm; r++) {
            uint8_t *uv = out->data[1]+(size_t)(cy0+r)*out->linesize[1]+(size_t)cx0*2u;
            for (int c=0; c<ccm; c++) { uv[2*c]=pu[r*hN+c]; uv[2*c+1]=pv[r*hN+c]; }
        }
    } else {
        for (int r=0; r<crm; r++) {
            memcpy(out->data[1]+(size_t)(cy0+r)*out->linesize[1]+(size_t)cx0, pu+r*hN, (size_t)ccm);
            memcpy(out->data[2]+(size_t)(cy0+r)*out->linesize[2]+(size_t)cx0, pv+r*hN, (size_t)ccm);
        }
    }
}

static void plane_med_raw_e(const uint8_t *in, int N, uint8_t *e_out) {
    e_out[0] = in[0];
    for (int c = 1; c < N; c++) e_out[c] = (uint8_t)(in[c] - in[c - 1]);
    for (int r = 1; r < N; r++) {
        int r0 = r * N, p0 = (r - 1) * N;
        e_out[r0] = (uint8_t)(in[r0] - in[p0]);
        for (int c = 1; c < N; c++) e_out[r0+c] = (uint8_t)(in[r0+c] - med_p(in[r0+c-1], in[p0+c], in[p0+c-1]));
    }
}

#define plane_med_fwd(in, N, out) logos_med_encode_tile((in), (out), (N))
#define plane_med_inv(in, N, out) logos_med_decode_tile((in), (out), (N))

static uint8_t best_ct_pack(
    const uint8_t *e0, const uint8_t *e1, const uint8_t *e2, int n_sym, bool is_intra,
    uint8_t *o0, uint8_t *o1, uint8_t *o2, uint64_t *best_e_out
) {
    uint64_t sg=0, sr=0, sb=0, sn=0;
    int start = is_intra ? 1 : 0;
    for (int i = start; i < n_sym; i++) {
        uint8_t g=e0[i], r=e1[i], b=e2[i];
        uint8_t zg=zz8_enc(g), zr=zz8_enc(r), zb=zz8_enc(b);
        sg += (uint64_t)zg + zz8_enc((uint8_t)(r-g)) + zz8_enc((uint8_t)(b-g));
        sr += (uint64_t)zr + zz8_enc((uint8_t)(g-r)) + zz8_enc((uint8_t)(b-r));
        sb += (uint64_t)zb + zz8_enc((uint8_t)(g-b)) + zz8_enc((uint8_t)(r-b));
        sn += (uint64_t)zg + zr + zb;
    }
    uint8_t ct = 0; uint64_t be = sg;
    if (sr < be) { be = sr; ct = 1; }
    if (sb < be) { be = sb; ct = 2; }
    if (sn < be) { be = sn; ct = 3; }
    *best_e_out = be;

    const uint8_t *ea[3] = { e0, e1, e2 };
    uint8_t *oa[3] = { o0, o1, o2 };
    if (ct < 3u) {
        int a = (int)ct, b = (a + 1) % 3, c = (a + 2) % 3;
        const uint8_t *pa = ea[a], *pb = ea[b], *pc = ea[c];
        uint8_t *qa = oa[a], *qb = oa[b], *qc = oa[c];
        if (is_intra) { qa[0] = pa[0]; qb[0] = zz8_enc((uint8_t)(pb[0] - pa[0])); qc[0] = zz8_enc((uint8_t)(pc[0] - pa[0])); }
        for (int i = start; i < n_sym; i++) {
            uint8_t v = pa[i];
            qa[i] = zz8_enc(v); qb[i] = zz8_enc((uint8_t)(pb[i] - v)); qc[i] = zz8_enc((uint8_t)(pc[i] - v));
        }
    } else {
        if (is_intra) { o0[0] = e0[0]; o1[0] = e1[0]; o2[0] = e2[0]; }
        for (int i = start; i < n_sym; i++) { o0[i] = zz8_enc(e0[i]); o1[i] = zz8_enc(e1[i]); o2[i] = zz8_enc(e2[i]); }
    }
    return ct;
}

static void best_ct_spatial_inv(const uint8_t *i0, const uint8_t *i1, const uint8_t *i2, int N, uint8_t ct,
                                uint8_t *g, uint8_t *r, uint8_t *b) {
    if (ct == 3) { plane_med_inv(i0, N, g); plane_med_inv(i1, N, r); plane_med_inv(i2, N, b); return; }
    int n_sym = N * N;
    uint8_t eg[1024], er[1024], eb[1024];
    const uint8_t *ia[3] = { i0, i1, i2 };
    uint8_t *da[3] = { g, r, b }, *ea[3] = { eg, er, eb };
    int a = (int)ct, ch1 = (a + 1) % 3, ch2 = (a + 2) % 3;
    const uint8_t *pa = ia[a], *pb = ia[ch1], *pc = ia[ch2];
    uint8_t *qa = ea[a], *qb = ea[ch1], *qc = ea[ch2];
    da[a][0] = pa[0];
    da[ch1][0] = (uint8_t)(pa[0] + zz8_dec(pb[0]));
    da[ch2][0] = (uint8_t)(pa[0] + zz8_dec(pc[0]));
    for (int i = 1; i < n_sym; i++) {
        uint8_t v = zz8_dec(pa[i]);
        qa[i] = v; qb[i] = (uint8_t)(v + zz8_dec(pb[i])); qc[i] = (uint8_t)(v + zz8_dec(pc[i]));
    }
    for (int c = 1; c < N; c++) { g[c]=(uint8_t)(g[c-1]+eg[c]); r[c]=(uint8_t)(r[c-1]+er[c]); b[c]=(uint8_t)(b[c-1]+eb[c]); }
    for (int row = 1; row < N; row++) {
        int r0 = row*N, p0 = (row-1)*N;
        g[r0]=(uint8_t)(g[p0]+eg[r0]); r[r0]=(uint8_t)(r[p0]+er[r0]); b[r0]=(uint8_t)(b[p0]+eb[r0]);
        for (int c = 1; c < N; c++) {
            int k = r0 + c;
            g[k]=(uint8_t)(med_p(g[k-1], g[p0+c], g[p0+c-1]) + eg[k]);
            r[k]=(uint8_t)(med_p(r[k-1], r[p0+c], r[p0+c-1]) + er[k]);
            b[k]=(uint8_t)(med_p(b[k-1], b[p0+c], b[p0+c-1]) + eb[k]);
        }
    }
}

static inline uint8_t sample_luma62(const logos62_frame_view_t *fv, int x, int y) {
    int cx = clampi(x, 0, fv->width - 1), cy = clampi(y, 0, fv->height - 1);
    if (fv->fmt == LOGOS62_PIX_NV12 || fv->fmt == LOGOS62_PIX_I420 || fv->fmt == LOGOS62_PIX_I444)
        return fv->data[0][(size_t)cy * fv->linesize[0] + (size_t)cx];
    if (fv->fmt == LOGOS62_PIX_RGB24) return fv->data[0][(size_t)cy * fv->linesize[0] + (size_t)cx*3u + 1u];
    return fv->data[0][(size_t)cy * fv->linesize[0] + (size_t)cx*4u + 1u];
}

static uint64_t gmv_sad62(const logos62_frame_view_t *c, const logos62_frame_view_t *p, int dx, int dy) {
    uint64_t sad = 0;
    int y0 = (c->height >= 256) ? 80 : 16, y1 = (c->height >= 256) ? (c->height - 80) : (c->height - 16);
    int x0 = 32, x1 = c->width - 32;
    for (int y = y0; y < y1; y += 16)
        for (int x = x0; x < x1; x += 16) sad += (uint64_t)iabs((int)sample_luma62(c, x, y) - (int)sample_luma62(p, x+dx, y+dy));
    return sad;
}

static void estimate_gmv62(const logos62_frame_view_t *c, const logos62_frame_view_t *p, int8_t *gdx, int8_t *gdy) {
    int bx = 0, by = 0; uint64_t best = gmv_sad62(c, p, 0, 0);
    if (best == 0) { *gdx = 0; *gdy = 0; return; }
    for (int dy=-12; dy<=12; dy+=2) for (int dx=-12; dx<=12; dx+=2) {
        if (dx==0 && dy==0) continue;
        uint64_t s = gmv_sad62(c, p, dx, dy); if (s < best) { best = s; bx = dx; by = dy; }
    }
    int cx = bx, cy = by;
    for (int dy=cy-2; dy<=cy+2; dy++) for (int dx=cx-2; dx<=cx+2; dx++) {
        if (dx<-14||dx>14||dy<-14||dy>14) continue;
        uint64_t s = gmv_sad62(c, p, dx, dy); if (s < best) { best = s; bx = dx; by = dy; }
    }
    if (c->fmt == LOGOS62_PIX_NV12 || c->fmt == LOGOS62_PIX_I420) { bx &= ~1; by &= ~1; }
    *gdx = (int8_t)bx; *gdy = (int8_t)by;
}

/* ============================================================================
 * PUBLIC API: LOGOS v6.2.1 COMPRESS & DECOMPRESS (WITH 8x8 FRAME-MEMORY IBC!)
 *
 * Frame Header (12 bytes + T * 4B slice table):
 *   [0] : flags (bit 0: is_p, bit 1: alpha_active, bit 2: has_ibc8)
 *   [1] : pix_fmt (0..5)
 *   [2] : kernel_N (16 or 32)
 *   [3] : num_slices (1..16)
 *   [4..5] : uint16_t width
 *   [6..7] : uint16_t height
 *   [8] : global_dx (int8)
 *   [9] : global_dy (int8)
 *   [10]: version tag 0x64 (v6.2.1 with 8x8 IBC + Ring config)
 *   [11]: ring_log2 (0=0 slots, 4=16, 5=32, 6=64, 7=128, 8=256)
 * ============================================================================ */

static uint8_t ring_slots_to_log2(uint16_t rs) {
    if (rs == 0) return 0;
    if (rs <= 16) return 4;
    if (rs <= 32) return 5;
    if (rs <= 64) return 6;
    if (rs <= 128) return 7;
    return 8;
}

size_t logos62_compress_frame_ex(
    logos62_ctx_t *ctx,
    const logos62_frame_view_t *curr,
    const logos62_frame_view_t *prev,
    const logos62_cfg_t *cfg_in,
    uint8_t *dst, size_t dst_cap,
    logos62_stats_t *stats_out
) {
    logos62_cfg_t cfg = cfg_in ? *cfg_in : logos62_default_cfg(32, 4);
    int N = (cfg.kernel_N == 32) ? 32 : 16;
    int mw = (curr->width + N - 1) / N, mh = (curr->height + N - 1) / N;
    int T  = clampi(cfg.num_threads, 1, ctx->max_threads);
    if (T > mh) T = mh;

    uint8_t  ring_l2  = ring_slots_to_log2(cfg.ring_slots);
    uint16_t max_ring = (ring_l2 == 0) ? 0u : (uint16_t)(1u << ring_l2);

    bool is_p   = (prev != NULL);
    bool is_420 = (curr->fmt == LOGOS62_PIX_NV12 || curr->fmt == LOGOS62_PIX_I420);
    bool is_rgb = (curr->fmt == LOGOS62_PIX_RGB24 || curr->fmt == LOGOS62_PIX_BGRX32 || curr->fmt == LOGOS62_PIX_BGRA32);

    /* Enable 8x8 Frame-Memory IBC on 4:4:4 formats when ibc_htab_pow2 >= 8 */
    bool use_ibc = (!is_420 && cfg.ibc_htab_pow2 >= 8 && cfg.ibc_htab_pow2 <= 16);
    uint32_t ibc_entries = use_ibc ? (1u << cfg.ibc_htab_pow2) : 0u;
    uint8_t  ibc_ways    = (cfg.ibc_ways >= 2) ? 2u : 1u;
    uint32_t ibc_buckets = use_ibc ? (ibc_entries / ibc_ways) : 0u;
    uint32_t ibc_bmask   = use_ibc ? (ibc_buckets - 1u) : 0u;

    bool alpha_active = false;
    if (curr->fmt == LOGOS62_PIX_BGRA32) {
        alpha_active = !logos_simd_bgra_is_opaque(curr->data[0], curr->width, curr->height, curr->linesize[0]);
    }

    int8_t gdx = 0, gdy = 0;
    if (is_p) estimate_gmv62(curr, prev, &gdx, &gdy);

    size_t slens[LOGOS62_MAX_THREADS] = {0};
    logos62_stats_t sst[LOGOS62_MAX_THREADS];
    memset(sst, 0, sizeof(sst));
    int n_sym = N * N, hN = N / 2, c_sym = hN * hN;
    int sub_side = N / 8;            /* 2 for N=16, 4 for N=32 */
    int sub_cnt  = sub_side * sub_side; /* 4 for N=16, 16 for N=32 */

    int s;
    #if defined(_OPENMP)
    #pragma omp parallel for schedule(static, 1) num_threads(T)
    #endif
    for (s = 0; s < T; s++) {
        ws62_t *ws = &ctx->ws[s];
        int my0 = (s * mh) / T, my1 = ((s + 1) * mh) / T;
        int rows_s = my1 - my0;
        size_t nt = (size_t)rows_s * (size_t)mw;
        logos62_stats_t lst; memset(&lst, 0, sizeof(lst));
        uint8_t *routes = ws->routes;
        uint8_t *cts    = ws->cts;

        if (is_420) {
            uint8_t *act_y = ws->ch_tiles;
            uint8_t *act_u = ws->ch_tiles + nt * (size_t)n_sym;
            uint8_t *act_v = act_u + nt * (size_t)c_sym;
            uint8_t cy[1024], cu[256], cv[256], py[1024], pu[256], pv[256];
            uint8_t dy[1024], du[256], dv[256], iy[1024], iu[256], iv[256];
            size_t n_act = 0;

            for (int ly = 0; ly < rows_s; ly++) {
                int y0 = (my0 + ly) * N;
                for (int mx = 0; mx < mw; mx++) {
                    int x0 = mx * N; size_t li = (size_t)ly * (size_t)mw + (size_t)mx;
                    if (is_p && tile_equal_420(curr, prev, x0, y0, N)) {
                        routes[li] = 0; lst.skip_tiles++; continue;
                    }
                    extract_tile_420(curr, x0, y0, N, cy, cu, cv);
                    if (!is_p) {
                        routes[li] = 3;
                        plane_med_fwd(cy, N, act_y + n_act*(size_t)n_sym);
                        plane_med_fwd(cu, hN, act_u + n_act*(size_t)c_sym);
                        plane_med_fwd(cv, hN, act_v + n_act*(size_t)c_sym);
                        n_act++; lst.intra_tiles++; continue;
                    }
                    extract_tile_420(prev, x0+gdx, y0+gdy, N, py, pu, pv);
                    uint64_t e_gmv = 0;
                    for (int i=0; i<n_sym; i++) { dy[i]=zz8_enc((uint8_t)(cy[i]-py[i])); e_gmv+=dy[i]; }
                    for (int i=0; i<c_sym; i++) { du[i]=zz8_enc((uint8_t)(cu[i]-pu[i])); dv[i]=zz8_enc((uint8_t)(cv[i]-pv[i])); e_gmv+=(uint64_t)du[i]+dv[i]; }
                    if (e_gmv == 0ULL) { routes[li] = 1; lst.gmv_exact_tiles++; continue; }

                    if (e_gmv <= (uint64_t)(n_sym + 2*c_sym) * 6ULL) {
                        routes[li] = 2;
                        memcpy(act_y+n_act*(size_t)n_sym, dy, (size_t)n_sym);
                        memcpy(act_u+n_act*(size_t)c_sym, du, (size_t)c_sym);
                        memcpy(act_v+n_act*(size_t)c_sym, dv, (size_t)c_sym);
                        n_act++; lst.gmv_delta_tiles++;
                    } else {
                        plane_med_fwd(cy, N, iy); plane_med_fwd(cu, hN, iu); plane_med_fwd(cv, hN, iv);
                        uint64_t e_int = 0;
                        for (int i=1; i<n_sym; i++) e_int += iy[i];
                        for (int i=1; i<c_sym; i++) e_int += (uint64_t)iu[i] + iv[i];
                        if (e_gmv <= e_int) {
                            routes[li] = 2;
                            memcpy(act_y+n_act*(size_t)n_sym, dy, (size_t)n_sym);
                            memcpy(act_u+n_act*(size_t)c_sym, du, (size_t)c_sym);
                            memcpy(act_v+n_act*(size_t)c_sym, dv, (size_t)c_sym);
                            lst.gmv_delta_tiles++;
                        } else {
                            routes[li] = 3;
                            memcpy(act_y+n_act*(size_t)n_sym, iy, (size_t)n_sym);
                            memcpy(act_u+n_act*(size_t)c_sym, iu, (size_t)c_sym);
                            memcpy(act_v+n_act*(size_t)c_sym, iv, (size_t)c_sym);
                            lst.intra_tiles++;
                        }
                        n_act++;
                    }
                }
            }
            size_t spos = 0;
            if (is_p) {
                size_t rb = (nt * 2u + 7u) / 8u; memset(ws->sbuf, 0, rb);
                for (size_t i=0; i<nt; i++) ws->sbuf[i>>2] |= (uint8_t)((routes[i]&3u)<<(6-2*(i&3u)));
                spos += rb; lst.header_bytes += rb;
            }
            if (n_act > 0) {
                size_t yl_pos = spos; spos += 4;
                size_t yl = compress_tile_stream62(ws, act_y, n_act, N, max_ring, cfg.enable_gf_fold, ws->sbuf + spos, ws->sbuf_cap - spos, &lst);
                put_u32le(ws->sbuf + yl_pos, (uint32_t)yl); spos += yl;
                if (n_act < nt) memmove(act_u + n_act*(size_t)c_sym, act_v, n_act*(size_t)c_sym);
                spos += compress_tile_stream62(ws, act_u, n_act*2u, hN, max_ring, cfg.enable_gf_fold, ws->sbuf + spos, ws->sbuf_cap - spos, &lst);
            }
            slens[s] = spos; sst[s] = lst;
        } else {
            /* 4:4:4 Path: 8x8 Frame-Memory IBC + 2-bit Best-CT + Sectioned CLZ Rice + Ring/Pal */
            int n_ch = alpha_active ? 4 : 3;
            uint8_t *act0 = ws->ch_tiles;
            uint8_t *act1 = act0 + nt * (size_t)n_sym;
            uint8_t *act2 = act1 + nt * (size_t)n_sym;
            uint8_t *act3 = act2 + nt * (size_t)n_sym;

            size_t max_sub8 = nt * (size_t)sub_cnt;
            uint8_t *s8_0 = ws->sub8_tiles;
            uint8_t *s8_1 = s8_0 + max_sub8 * 64u;
            uint8_t *s8_2 = s8_1 + max_sub8 * 64u;
            uint8_t *s8_3 = s8_2 + max_sub8 * 64u;

            if (use_ibc) memset(ws->ibc_htab, 0xFF, (size_t)ibc_entries * sizeof(int32_t));
            int last_ibc_dx = 0, last_ibc_dy = 0;

            uint8_t c0[1024], c1[1024], c2[1024], ca[1024];
            uint8_t p0[1024], p1[1024], p2[1024], pa[1024];
            uint8_t e0[1024], e1[1024], e2[1024];
            uint8_t d0[1024], d1[1024], d2[1024], da[1024];
            uint8_t i0[1024], i1[1024], i2[1024], ia[1024];

            size_t n_act = 0;       /* Active full N x N tiles (GMV_DELTA or non-IBC INTRA) */
            size_t n_ibc_intra = 0; /* Number of Intra tiles emitting IBC masks */
            size_t n_ibc_hits  = 0; /* Total 8x8 IBC hit back-references */
            size_t n_sub8      = 0; /* Missed 8x8 sub-blocks inside partial-IBC Intra tiles */

            for (int ly = 0; ly < rows_s; ly++) {
                int y0 = (my0 + ly) * N;
                for (int mx = 0; mx < mw; mx++) {
                    int x0 = mx * N;
                    size_t li = (size_t)ly * (size_t)mw + (size_t)mx;
                    int32_t base_b8 = (int32_t)(li * (size_t)sub_cnt);

                    /* Decide route (SKIP=0, GMV_EXACT=1, GMV_DELTA=2, INTRA=3) */
                    uint8_t rt = 3;
                    uint8_t gmv_ct = 3, int_ct = 3;
                    uint64_t e_gmv = 0, e_int = 0;
                    bool extracted_curr = false;

                    if (is_p) {
                        if (tile_equal_444(curr, prev, x0, y0, N, alpha_active)) {
                            rt = 0; lst.skip_tiles++;
                        } else {
                            extract_tile_444(curr, x0, y0, N, c0, c1, c2, alpha_active ? ca : NULL);
                            extracted_curr = true;
                            extract_tile_444(prev, x0, y0, N, p0, p1, p2, alpha_active ? pa : NULL);
                            if (memcmp(c0,p0,(size_t)n_sym)==0 && memcmp(c1,p1,(size_t)n_sym)==0 &&
                                memcmp(c2,p2,(size_t)n_sym)==0 && (!alpha_active || memcmp(ca,pa,(size_t)n_sym)==0)) {
                                rt = 0; lst.skip_tiles++;
                            } else {
                                if (gdx != 0 || gdy != 0) extract_tile_444(prev, x0+gdx, y0+gdy, N, p0, p1, p2, alpha_active ? pa : NULL);
                                if (is_rgb) {
                                    uint8_t rd0[1024], rd1[1024], rd2[1024];
                                    for (int i=0; i<n_sym; i++) { rd0[i]=(uint8_t)(c0[i]-p0[i]); rd1[i]=(uint8_t)(c1[i]-p1[i]); rd2[i]=(uint8_t)(c2[i]-p2[i]); }
                                    gmv_ct = best_ct_pack(rd0, rd1, rd2, n_sym, false, d0, d1, d2, &e_gmv);
                                } else {
                                    for (int i=0; i<n_sym; i++) {
                                        d0[i]=zz8_enc((uint8_t)(c0[i]-p0[i])); d1[i]=zz8_enc((uint8_t)(c1[i]-p1[i])); d2[i]=zz8_enc((uint8_t)(c2[i]-p2[i]));
                                        e_gmv += (uint64_t)d0[i]+d1[i]+d2[i];
                                    }
                                }
                                if (alpha_active) for (int i=0; i<n_sym; i++) { da[i]=zz8_enc((uint8_t)(ca[i]-pa[i])); e_gmv+=da[i]; }
                                if (e_gmv == 0ULL) { rt = 1; lst.gmv_exact_tiles++; }
                                else if (e_gmv <= (uint64_t)(n_sym * n_ch) * 6ULL) { rt = 2; }
                                else {
                                    if (is_rgb) {
                                        plane_med_raw_e(c0, N, e0); plane_med_raw_e(c1, N, e1); plane_med_raw_e(c2, N, e2);
                                        int_ct = best_ct_pack(e0, e1, e2, n_sym, true, i0, i1, i2, &e_int);
                                    } else {
                                        plane_med_fwd(c0, N, i0); plane_med_fwd(c1, N, i1); plane_med_fwd(c2, N, i2);
                                        for (int i=1; i<n_sym; i++) e_int += (uint64_t)i0[i]+i1[i]+i2[i];
                                    }
                                    if (alpha_active) { plane_med_fwd(ca, N, ia); for (int i=1; i<n_sym; i++) e_int += ia[i]; }
                                    rt = (e_gmv <= e_int) ? 2 : 3;
                                }
                            }
                        }
                    }

                    routes[li] = rt;

                    /* Always register interior 8x8 blocks into encoder IBC hash table so future Intra tiles can reference them! */
                    uint16_t mask_ibc = 0;
                    uint16_t local_dists[16];
                    int local_hits = 0;

                    if (use_ibc) {
                        for (int q = 0; q < sub_cnt; q++) {
                            int sy = q / sub_side, sx = q % sub_side;
                            int bx = x0 + sx * 8, by = y0 + sy * 8;
                            int32_t cur_b8 = base_b8 + q;
                            if (bx + 8 > curr->width || by + 8 > curr->height) continue;
                            if (logos_ibc_is_const_8x8(curr, bx, by, alpha_active)) continue;

                            uint32_t h = logos_ibc_hash_8x8(curr, bx, by, alpha_active);
                            uint32_t bkt = (h & ibc_bmask) * ibc_ways;

                            if (rt == 3) {
                                lst.ibc_sub8_total++;
                                /* Probe 1 or 2 ways for exact match within 32767 blocks (bit 15 == 0) */
                                int32_t found_ref = -1;
                                for (uint32_t w_i = 0; w_i < ibc_ways; w_i++) {
                                    int32_t ref_b8 = ws->ibc_htab[bkt + w_i];
                                    if (ref_b8 >= 0 && (cur_b8 - ref_b8) <= 32767) {
                                        int rx, ry;
                                        logos_ibc_b8_to_xy(ref_b8, N, mw, my0, &rx, &ry);
                                        if (logos_ibc_equal_8x8(curr, bx, by, rx, ry, alpha_active)) {
                                            found_ref = ref_b8;
                                            break;
                                        }
                                    }
                                }
                                if (found_ref >= 0) {
                                    mask_ibc |= (uint16_t)(1u << q);
                                    local_dists[local_hits++] = (uint16_t)(cur_b8 - found_ref);
                                } else {
                                    uint16_t ucode = logos_ibc_probe_unaligned(
                                        curr, bx, by, x0, y0, N, my0 * N, alpha_active, &last_ibc_dx, &last_ibc_dy);
                                    if (ucode != 0u) {
                                        mask_ibc |= (uint16_t)(1u << q);
                                        local_dists[local_hits++] = ucode;
                                    }
                                }
                            }
                            /* Update hash bucket (LRU-style shift for 2-way) */
                            if (ibc_ways == 2) ws->ibc_htab[bkt + 1] = ws->ibc_htab[bkt];
                            ws->ibc_htab[bkt] = cur_b8;
                        }
                    }

                    if (rt == 0 || rt == 1) continue;

                    if (rt == 2) {
                        cts[n_act] = gmv_ct; if (is_rgb) lst.ct_hist[gmv_ct]++;
                        memcpy(act0+n_act*(size_t)n_sym, d0, (size_t)n_sym);
                        memcpy(act1+n_act*(size_t)n_sym, d1, (size_t)n_sym);
                        memcpy(act2+n_act*(size_t)n_sym, d2, (size_t)n_sym);
                        if (alpha_active) memcpy(act3+n_act*(size_t)n_sym, da, (size_t)n_sym);
                        n_act++; lst.gmv_delta_tiles++;
                        continue;
                    }

                    /* rt == 3 (INTRA): record IBC mask if IBC is active */
                    lst.intra_tiles++;
                    if (use_ibc) {
                        /* Only accept partial IBC if at least 1 hit (for N=16) or >=4 hits (for N=32) to avoid fragmenting dense blocks */
                        int min_hits = (N == 16) ? 1 : 4;
                        if (local_hits < min_hits) { mask_ibc = 0; local_hits = 0; }

                        if (N == 16) {
                            if ((n_ibc_intra & 1u) == 0u) ws->ibc_masks[n_ibc_intra >> 1] = (uint8_t)(mask_ibc << 4);
                            else                           ws->ibc_masks[n_ibc_intra >> 1] |= (uint8_t)(mask_ibc & 0x0Fu);
                        } else {
                            put_u16le(ws->ibc_masks + n_ibc_intra * 2u, mask_ibc);
                        }
                        n_ibc_intra++;

                        if (mask_ibc != 0) {
                            for (int h_i = 0; h_i < local_hits; h_i++) ws->ibc_dists[n_ibc_hits++] = local_dists[h_i];
                            lst.ibc_sub8_hits += (uint64_t)local_hits;

                            /* Encode any MISSED 8x8 sub-blocks via 8x8 Best-CT + CLZ Rice */
                            uint8_t sc0[64], sc1[64], sc2[64], sca[64], se0[64], se1[64], se2[64];
                            for (int q = 0; q < sub_cnt; q++) {
                                if ((mask_ibc >> q) & 1u) continue;
                                int sy = q / sub_side, sx = q % sub_side;
                                extract_tile_444(curr, x0 + sx * 8, y0 + sy * 8, 8, sc0, sc1, sc2, alpha_active ? sca : NULL);
                                if (is_rgb) {
                                    plane_med_raw_e(sc0, 8, se0); plane_med_raw_e(sc1, 8, se1); plane_med_raw_e(sc2, 8, se2);
                                    uint64_t dm;
                                    uint8_t sct = best_ct_pack(se0, se1, se2, 64, true,
                                                               s8_0 + n_sub8*64u, s8_1 + n_sub8*64u, s8_2 + n_sub8*64u, &dm);
                                    ws->sub8_cts[n_sub8] = sct; lst.ct_hist[sct]++;
                                } else {
                                    plane_med_fwd(sc0, 8, s8_0 + n_sub8*64u);
                                    plane_med_fwd(sc1, 8, s8_1 + n_sub8*64u);
                                    plane_med_fwd(sc2, 8, s8_2 + n_sub8*64u);
                                    ws->sub8_cts[n_sub8] = 3;
                                }
                                if (alpha_active) plane_med_fwd(sca, 8, s8_3 + n_sub8*64u);
                                n_sub8++;
                            }
                            continue; /* Tile fully handled by IBC + sub8! */
                        }
                    }

                    /* Normal full N x N Intra tile (zero IBC hits) */
                    if (!extracted_curr) {
                        extract_tile_444(curr, x0, y0, N, c0, c1, c2, alpha_active ? ca : NULL);
                        if (is_rgb) {
                            plane_med_raw_e(c0, N, e0); plane_med_raw_e(c1, N, e1); plane_med_raw_e(c2, N, e2);
                            int_ct = best_ct_pack(e0, e1, e2, n_sym, true, i0, i1, i2, &e_int);
                        } else {
                            plane_med_fwd(c0, N, i0); plane_med_fwd(c1, N, i1); plane_med_fwd(c2, N, i2);
                            int_ct = 3;
                        }
                        if (alpha_active) plane_med_fwd(ca, N, ia);
                    }
                    cts[n_act] = int_ct; if (is_rgb) lst.ct_hist[int_ct]++;
                    memcpy(act0+n_act*(size_t)n_sym, i0, (size_t)n_sym);
                    memcpy(act1+n_act*(size_t)n_sym, i1, (size_t)n_sym);
                    memcpy(act2+n_act*(size_t)n_sym, i2, (size_t)n_sym);
                    if (alpha_active) memcpy(act3+n_act*(size_t)n_sym, ia, (size_t)n_sym);
                    n_act++;
                }
            }

            /* Serialize stripe:
             *   [route_map if is_p]
             *   [ibc_masks + ibc_dists if use_ibc]
             *   [4B main_len | main_ct_map + main_tile_stream (N x N)]
             *   [sub8_ct_map + sub8_tile_stream (8 x 8) if n_sub8 > 0] */
            size_t spos = 0;
            if (is_p) {
                size_t rb = (nt * 2u + 7u) / 8u; memset(ws->sbuf, 0, rb);
                for (size_t i=0; i<nt; i++) ws->sbuf[i>>2] |= (uint8_t)((routes[i]&3u)<<(6-2*(i&3u)));
                spos += rb; lst.header_bytes += rb;
            }
            if (use_ibc && n_ibc_intra > 0) {
                size_t mbytes = (N == 16) ? ((n_ibc_intra + 1u) / 2u) : (n_ibc_intra * 2u);
                memcpy(ws->sbuf + spos, ws->ibc_masks, mbytes); spos += mbytes; lst.header_bytes += mbytes;
                for (size_t i = 0; i < n_ibc_hits; i++) {
                    put_u16le(ws->sbuf + spos, ws->ibc_dists[i]); spos += 2;
                }
            }
            if (n_act > 0) {
                if (is_rgb) {
                    size_t ctb = (n_act * 2u + 7u) / 8u; memset(ws->sbuf + spos, 0, ctb);
                    for (size_t i=0; i<n_act; i++) ws->sbuf[spos + (i>>2)] |= (uint8_t)((cts[i]&3u)<<(6-2*(i&3u)));
                    spos += ctb; lst.header_bytes += ctb;
                }
                size_t ch_b = n_act * (size_t)n_sym;
                if (n_act < nt) {
                    memmove(ws->ch_tiles + ch_b,      act1, ch_b);
                    memmove(ws->ch_tiles + 2u * ch_b, act2, ch_b);
                    if (alpha_active) memmove(ws->ch_tiles + 3u * ch_b, act3, ch_b);
                }
                size_t mlen_pos = spos; spos += 4;
                size_t mlen = compress_tile_stream62(ws, ws->ch_tiles, n_act*(size_t)n_ch, N, max_ring, cfg.enable_gf_fold,
                                                     ws->sbuf + spos, ws->sbuf_cap - spos, &lst);
                put_u32le(ws->sbuf + mlen_pos, (uint32_t)mlen);
                spos += mlen;
            }
            if (n_sub8 > 0) {
                if (is_rgb) {
                    size_t ctb = (n_sub8 * 2u + 7u) / 8u; memset(ws->sbuf + spos, 0, ctb);
                    for (size_t i=0; i<n_sub8; i++) ws->sbuf[spos + (i>>2)] |= (uint8_t)((ws->sub8_cts[i]&3u)<<(6-2*(i&3u)));
                    spos += ctb; lst.header_bytes += ctb;
                }
                size_t ch8_b = n_sub8 * 64u;
                if (n_sub8 < max_sub8) {
                    memmove(ws->sub8_tiles + ch8_b,      s8_1, ch8_b);
                    memmove(ws->sub8_tiles + 2u * ch8_b, s8_2, ch8_b);
                    if (alpha_active) memmove(ws->sub8_tiles + 3u * ch8_b, s8_3, ch8_b);
                }
                spos += compress_tile_stream62(ws, ws->sub8_tiles, n_sub8*(size_t)n_ch, 8, max_ring, false,
                                               ws->sbuf + spos, ws->sbuf_cap - spos, &lst);
            }
            slens[s] = spos; sst[s] = lst;
        }
    }

    size_t hdr_base = 12u + (size_t)T * 4u;
    size_t total = hdr_base;
    for (s = 0; s < T; s++) total += slens[s];
    if (total > dst_cap) return 0;

    dst[0] = (uint8_t)((is_p ? 1u : 0u) | (alpha_active ? 2u : 0u) | (use_ibc ? 4u : 0u));
    dst[1] = (uint8_t)curr->fmt; dst[2] = (uint8_t)N; dst[3] = (uint8_t)T;
    put_u16le(dst + 4, (uint16_t)curr->width); put_u16le(dst + 6, (uint16_t)curr->height);
    dst[8] = (uint8_t)gdx; dst[9] = (uint8_t)gdy; dst[10] = 0x64u; dst[11] = ring_l2;
    for (s = 0; s < T; s++) put_u32le(dst + 12u + (size_t)s * 4u, (uint32_t)slens[s]);

    size_t pos = hdr_base;
    logos62_stats_t agg; memset(&agg, 0, sizeof(agg));
    agg.raw_bytes = logos62_frame_raw_bytes(curr->width, curr->height, curr->fmt);
    agg.total_tiles = (uint64_t)mw * (uint64_t)mh; agg.header_bytes = hdr_base;
    for (s = 0; s < T; s++) {
        memcpy(dst + pos, ctx->ws[s].sbuf, slens[s]); pos += slens[s];
        agg.header_bytes    += sst[s].header_bytes;
        agg.skip_tiles      += sst[s].skip_tiles;
        agg.gmv_exact_tiles += sst[s].gmv_exact_tiles;
        agg.gmv_delta_tiles += sst[s].gmv_delta_tiles;
        agg.intra_tiles     += sst[s].intra_tiles;
        agg.ibc_sub8_hits   += sst[s].ibc_sub8_hits;
        agg.ibc_sub8_total  += sst[s].ibc_sub8_total;
        agg.ring_hits       += sst[s].ring_hits;
        agg.pal_hits        += sst[s].pal_hits;
        agg.gf_fold_hits    += sst[s].gf_fold_hits;
        for (int k = 0; k < 4; k++) agg.ct_hist[k] += sst[s].ct_hist[k];
    }
    agg.comp_bytes = pos;
    agg.enc_lut_bytes_per_thread = (uint64_t)max_ring * (uint64_t)n_sym + (uint64_t)ibc_entries * 4ULL;
    agg.dec_lut_bytes_per_thread = (uint64_t)max_ring * (uint64_t)n_sym; /* ZERO IBC LUT on decoder! */
    agg.alpha_opaque = (curr->fmt == LOGOS62_PIX_BGRA32 && !alpha_active) ? 1u : 0u;
    agg.global_dx = gdx; agg.global_dy = gdy;
    agg.kernel_N = (uint8_t)N; agg.pix_fmt = (uint8_t)curr->fmt;
    agg.num_slices = (uint8_t)T; agg.is_keyframe = is_p ? 0u : 1u;
    if (stats_out) *stats_out = agg;
    return pos;
}

size_t logos62_decompress_frame(
    logos62_ctx_t *ctx,
    const uint8_t *src, size_t src_len,
    const logos62_frame_view_t *prev,
    logos62_frame_mut_t *out,
    int num_threads
) {
    if (src_len < 12 || src[10] != 0x64u) return 0;
    bool is_p = (src[0] & 1u) != 0u, alpha_active = (src[0] & 2u) != 0u, use_ibc = (src[0] & 4u) != 0u;
    logos62_pixfmt_t fmt = (logos62_pixfmt_t)src[1];
    int N = (int)src[2], T = (int)src[3];
    int W = (int)get_u16le(src + 4), H = (int)get_u16le(src + 6);
    int8_t gdx = (int8_t)src[8], gdy = (int8_t)src[9];
    uint8_t ring_l2 = src[11];
    uint16_t max_ring = (ring_l2 == 0) ? 0u : (uint16_t)(1u << ring_l2);

    if ((N != 16 && N != 32) || T < 1 || T > ctx->max_threads || W != out->width || H != out->height || fmt != out->fmt) return 0;
    if (is_p && !prev) return 0;
    if (12u + (size_t)T * 4u > src_len) return 0;

    size_t soffs[LOGOS62_MAX_THREADS], slens[LOGOS62_MAX_THREADS];
    size_t off = 12u + (size_t)T * 4u;
    for (int s = 0; s < T; s++) {
        soffs[s] = off; slens[s] = (size_t)get_u32le(src + 12u + (size_t)s * 4u);
        if (off + slens[s] > src_len) return 0;
        off += slens[s];
    }

    int mw = (W + N - 1) / N, mh = (H + N - 1) / N;
    int n_sym = N * N, hN = N / 2, c_sym = hN * hN;
    int sub_side = N / 8, sub_cnt = sub_side * sub_side;
    bool is_420 = (fmt == LOGOS62_PIX_NV12 || fmt == LOGOS62_PIX_I420);
    bool is_rgb = (fmt == LOGOS62_PIX_RGB24 || fmt == LOGOS62_PIX_BGRX32 || fmt == LOGOS62_PIX_BGRA32);
    int use_t = clampi(num_threads, 1, T);
    int err_flag = 0;

    int s;
    #if defined(_OPENMP)
    #pragma omp parallel for schedule(static, 1) reduction(|:err_flag) num_threads(use_t)
    #endif
    for (s = 0; s < T; s++) {
        ws62_t *ws = &ctx->ws[s];
        int my0 = (s * mh) / T, my1 = ((s + 1) * mh) / T;
        int rows_s = my1 - my0; size_t nt = (size_t)rows_s * (size_t)mw;
        const uint8_t *sptr = src + soffs[s]; size_t slen = slens[s], spos = 0;
        uint8_t *routes = ws->routes;

        size_t n_intra = 0, n_gdl = 0;
        if (!is_p) { memset(routes, 3, nt); n_intra = nt; }
        else {
            size_t rb = (nt * 2u + 7u) / 8u; if (rb > slen) { err_flag = 1; continue; }
            for (size_t i=0; i<nt; i++) {
                uint8_t r = (uint8_t)((sptr[i>>2]>>(6-2*(i&3u)))&3u);
                routes[i] = r;
                if (r == 2u) n_gdl++; else if (r == 3u) n_intra++;
            }
            spos += rb;
        }

        if (is_420) {
            size_t n_act = n_gdl + n_intra;
            uint8_t *ay = ws->ch_tiles, *au = ay + n_act*(size_t)n_sym, *av = au + n_act*(size_t)c_sym;
            if (n_act > 0) {
                if (spos + 4 > slen) { err_flag = 1; continue; }
                uint32_t yl = get_u32le(sptr + spos); spos += 4;
                if (spos + yl > slen) { err_flag = 1; continue; }
                if (!decompress_tile_stream62(ws, sptr + spos, yl, ay, n_act, N, max_ring)) { err_flag = 1; continue; }
                spos += yl;
                if (!decompress_tile_stream62(ws, sptr + spos, slen - spos, au, n_act*2u, hN, max_ring)) { err_flag = 1; continue; }
            }
            size_t ai = 0; uint8_t py[1024], pu[256], pv[256], ry[1024], ru[256], rv[256];
            for (int ly = 0; ly < rows_s; ly++) {
                int y0 = (my0 + ly) * N;
                for (int mx = 0; mx < mw; mx++) {
                    int x0 = mx * N; uint8_t rt = routes[(size_t)ly*(size_t)mw + (size_t)mx];
                    if (rt == 0) {
                        if (copy_tile_direct_420(out, prev, x0, y0, x0, y0, N)) continue;
                        extract_tile_420(prev, x0, y0, N, ry, ru, rv);
                    } else if (rt == 1) {
                        if (copy_tile_direct_420(out, prev, x0, y0, x0 + gdx, y0 + gdy, N)) continue;
                        extract_tile_420(prev, x0+gdx, y0+gdy, N, ry, ru, rv);
                    } else if (rt == 2) {
                        extract_tile_420(prev, x0+gdx, y0+gdy, N, py, pu, pv);
                        const uint8_t *dy=ay+ai*(size_t)n_sym, *du=au+ai*(size_t)c_sym, *dv=av+ai*(size_t)c_sym;
                        logos_simd_gmv_delta_1ch_inv(py, dy, ry, (size_t)n_sym);
                        logos_simd_gmv_delta_1ch_inv(pu, du, ru, (size_t)c_sym);
                        logos_simd_gmv_delta_1ch_inv(pv, dv, rv, (size_t)c_sym);
                        ai++;
                    } else {
                        plane_med_inv(ay+ai*(size_t)n_sym, N, ry);
                        plane_med_inv(au+ai*(size_t)c_sym, hN, ru);
                        plane_med_inv(av+ai*(size_t)c_sym, hN, rv);
                        ai++;
                    }
                    write_tile_420(out, x0, y0, N, ry, ru, rv);
                }
            }
        } else {
            int n_ch = alpha_active ? 4 : 3;
            const uint8_t *ibc_mptr = NULL;
            const uint8_t *ibc_dptr = NULL;
            size_t n_act = n_gdl;
            size_t n_sub8 = 0, n_hits = 0;

            if (use_ibc && n_intra > 0) {
                size_t mbytes = (N == 16) ? ((n_intra + 1u) / 2u) : (n_intra * 2u);
                if (spos + mbytes > slen) { err_flag = 1; continue; }
                ibc_mptr = sptr + spos; spos += mbytes;
                for (size_t i = 0; i < n_intra; i++) {
                    uint16_t m = (N == 16)
                        ? (uint16_t)(((i & 1u) == 0u) ? (ibc_mptr[i>>1] >> 4) : (ibc_mptr[i>>1] & 0x0Fu))
                        : get_u16le(ibc_mptr + i * 2u);
                    if (m == 0) {
                        n_act++;
                    } else {
                        int pc = logos_popcount32((uint32_t)m);
                        n_hits += (size_t)pc;
                        n_sub8 += (size_t)(sub_cnt - pc);
                    }
                }
                if (spos + n_hits * 2u > slen) { err_flag = 1; continue; }
                ibc_dptr = sptr + spos; spos += n_hits * 2u;
            } else {
                n_act += n_intra;
            }

            uint8_t *cts = ws->cts;
            if (n_act > 0) {
                if (is_rgb) {
                    size_t ctb = (n_act * 2u + 7u) / 8u;
                    if (spos + ctb > slen) { err_flag = 1; continue; }
                    for (size_t i=0; i<n_act; i++) cts[i] = (uint8_t)((sptr[spos+(i>>2)]>>(6-2*(i&3u)))&3u);
                    spos += ctb;
                } else {
                    memset(cts, 3, n_act);
                }
                if (spos + 4 > slen) { err_flag = 1; continue; }
                uint32_t mlen = get_u32le(sptr + spos); spos += 4;
                if (spos + mlen > slen) { err_flag = 1; continue; }
                if (!decompress_tile_stream62(ws, sptr + spos, mlen, ws->ch_tiles, n_act*(size_t)n_ch, N, max_ring)) {
                    err_flag = 1; continue;
                }
                spos += mlen;
            }

            if (n_sub8 > 0) {
                if (is_rgb) {
                    size_t ctb = (n_sub8 * 2u + 7u) / 8u;
                    if (spos + ctb > slen) { err_flag = 1; continue; }
                    for (size_t i=0; i<n_sub8; i++) ws->sub8_cts[i] = (uint8_t)((sptr[spos+(i>>2)]>>(6-2*(i&3u)))&3u);
                    spos += ctb;
                } else {
                    memset(ws->sub8_cts, 3, n_sub8);
                }
                if (!decompress_tile_stream62(ws, sptr + spos, slen - spos, ws->sub8_tiles, n_sub8*(size_t)n_ch, 8, max_ring)) {
                    err_flag = 1; continue;
                }
            }

            size_t ch_b  = n_act * (size_t)n_sym;
            const uint8_t *a0=ws->ch_tiles, *a1=a0+ch_b, *a2=a1+ch_b, *a3=a2+ch_b;
            size_t ch8_b = n_sub8 * 64u;
            const uint8_t *s8_0=ws->sub8_tiles, *s8_1=s8_0+ch8_b, *s8_2=s8_1+ch8_b, *s8_3=s8_2+ch8_b;

            size_t ai = 0, intra_i = 0, hit_i = 0, sub8_i = 0;
            uint8_t p0[1024], p1[1024], p2[1024], pa[1024], r0[1024], r1[1024], r2[1024], ra[1024];

            for (int ly = 0; ly < rows_s && !err_flag; ly++) {
                int y0 = (my0 + ly) * N;
                for (int mx = 0; mx < mw; mx++) {
                    int x0 = mx * N;
                    size_t li = (size_t)ly * (size_t)mw + (size_t)mx;
                    int32_t base_b8 = (int32_t)(li * (size_t)sub_cnt);
                    uint8_t rt = routes[li];

                    if (rt == 0) {
                        if (!copy_tile_direct_444(out, prev, x0, y0, x0, y0, N, alpha_active)) {
                            extract_tile_444(prev, x0, y0, N, r0, r1, r2, alpha_active ? ra : NULL);
                            write_tile_444(out, x0, y0, N, r0, r1, r2, alpha_active ? ra : NULL);
                        }
                    } else if (rt == 1) {
                        if (!copy_tile_direct_444(out, prev, x0, y0, x0 + gdx, y0 + gdy, N, alpha_active)) {
                            extract_tile_444(prev, x0+gdx, y0+gdy, N, r0, r1, r2, alpha_active ? ra : NULL);
                            write_tile_444(out, x0, y0, N, r0, r1, r2, alpha_active ? ra : NULL);
                        }
                    } else if (rt == 2) {
                        uint8_t ct = cts[ai];
                        extract_tile_444(prev, x0+gdx, y0+gdy, N, p0, p1, p2, alpha_active ? pa : NULL);
                        const uint8_t *t0=a0+ai*(size_t)n_sym, *t1=a1+ai*(size_t)n_sym, *t2=a2+ai*(size_t)n_sym;
                        logos_simd_gmv_delta_ct_inv(p0, p1, p2, t0, t1, t2, r0, r1, r2, (size_t)n_sym, ct);
                        if (alpha_active) logos_simd_gmv_delta_1ch_inv(pa, a3+ai*(size_t)n_sym, ra, (size_t)n_sym);
                        ai++;
                        write_tile_444(out, x0, y0, N, r0, r1, r2, alpha_active ? ra : NULL);
                    } else { /* INTRA */
                        uint16_t m_ibc = 0;
                        if (use_ibc) {
                            m_ibc = (N == 16)
                                ? (uint16_t)(((intra_i & 1u) == 0u) ? (ibc_mptr[intra_i>>1] >> 4) : (ibc_mptr[intra_i>>1] & 0x0Fu))
                                : get_u16le(ibc_mptr + intra_i * 2u);
                            intra_i++;
                        }
                        if (m_ibc == 0) {
                            uint8_t ct = cts[ai];
                            best_ct_spatial_inv(a0+ai*(size_t)n_sym, a1+ai*(size_t)n_sym, a2+ai*(size_t)n_sym, N, ct, r0, r1, r2);
                            if (alpha_active) plane_med_inv(a3+ai*(size_t)n_sym, N, ra);
                            ai++;
                            write_tile_444(out, x0, y0, N, r0, r1, r2, alpha_active ? ra : NULL);
                        } else {
                            /* Reconstruct each 8x8 sub-block via zero-LUT frame-memory copy OR 8x8 Best-CT! */
                            uint8_t sr0[64], sr1[64], sr2[64], sra[64];
                            for (int q = 0; q < sub_cnt; q++) {
                                int sy = q / sub_side, sx = q % sub_side;
                                int bx = x0 + sx * 8, by = y0 + sy * 8;
                                if ((m_ibc >> q) & 1u) {
                                    uint16_t code = get_u16le(ibc_dptr + hit_i * 2u); hit_i++;
                                    int rx, ry;
                                    if (!logos_ibc_decode_ref(code, base_b8 + q, bx, by, x0, y0, N, mw, my0, W, H, &rx, &ry)) {
                                        err_flag = 1; break;
                                    }
                                    logos_ibc_copy_8x8_mut(out, bx, by, rx, ry);
                                } else {
                                    uint8_t sct = ws->sub8_cts[sub8_i];
                                    best_ct_spatial_inv(s8_0+sub8_i*64u, s8_1+sub8_i*64u, s8_2+sub8_i*64u, 8, sct, sr0, sr1, sr2);
                                    if (alpha_active) plane_med_inv(s8_3+sub8_i*64u, 8, sra);
                                    sub8_i++;
                                    write_tile_444(out, bx, by, 8, sr0, sr1, sr2, alpha_active ? sra : NULL);
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    return err_flag ? 0u : logos62_frame_raw_bytes(W, H, fmt);
}

/* ============================================================================
 * PUBLIC `logos_codec.h` BRIDGE (Unified Standalone Frame API)
 * ============================================================================ */

void logos_codec_init(void) {
    logos_gf_init();
}

logos_ctx_t *logos_ctx_create(int max_width, int max_height, int max_threads) {
    logos_gf_init();
    return (logos_ctx_t *)logos62_ctx_create(max_width, max_height, max_threads);
}

void logos_ctx_destroy(logos_ctx_t *ctx) {
    logos62_ctx_destroy((logos62_ctx_t *)ctx);
}

size_t logos_frame_raw_bytes(int width, int height, logos_pixfmt_t fmt) {
    return logos62_frame_raw_bytes(width, height, (logos62_pixfmt_t)fmt);
}

static inline logos62_frame_view_t to_v62_view(const logos_frame_view_t *v) {
    logos62_frame_view_t r;
    for (int i = 0; i < 4; i++) { r.data[i] = v->data[i]; r.linesize[i] = v->linesize[i]; }
    r.width = v->width; r.height = v->height; r.fmt = (logos62_pixfmt_t)v->fmt;
    return r;
}

size_t logos_compress_frame(
    logos_ctx_t *ctx,
    const logos_frame_view_t *curr,
    const logos_frame_view_t *prev,
    const logos_codec_cfg_t *cfg,
    uint8_t *dst, size_t dst_cap,
    logos_frame_stats_t *stats_out
) {
    logos62_frame_view_t c62 = to_v62_view(curr), p62;
    if (prev) p62 = to_v62_view(prev);

    logos_codec_cfg_t dcfg = cfg ? *cfg : logos_profile_cfg(LOGOS_PROFILE_BALANCED, 4);
    bool is_420_fmt = (curr->fmt == LOGOS_PIX_NV12 || curr->fmt == LOGOS_PIX_I420);
    logos62_cfg_t cfg62;
    cfg62.kernel_N       = (dcfg.kernel_N == 16) ? 16 : 32;
    cfg62.num_threads    = dcfg.num_threads;
    cfg62.ibc_htab_pow2  = dcfg.ibc_htab_pow2;
    cfg62.ibc_ways       = dcfg.ibc_ways ? dcfg.ibc_ways : 2u;
    /* Drop symmetric tile ring whenever 8x8 IBC is active on 4:4:4/RGB; keep compact 16-slot ring on 4:2:0 */
    cfg62.ring_slots     = (dcfg.profile == LOGOS_PROFILE_ULTRA_FAST_VIDEO) ? 0u
                         : (is_420_fmt ? 16u : ((dcfg.ibc_htab_pow2 > 0u) ? 0u : 32u));
    cfg62.enable_gf_fold = dcfg.enable_gf_fold;

    logos62_stats_t st62;
    size_t out_len = logos62_compress_frame_ex(
        (logos62_ctx_t *)ctx, &c62, prev ? &p62 : NULL, &cfg62, dst, dst_cap, stats_out ? &st62 : NULL
    );
    if (stats_out && out_len > 0) {
        memset(stats_out, 0, sizeof(*stats_out));
        stats_out->raw_bytes       = st62.raw_bytes;
        stats_out->comp_bytes      = st62.comp_bytes;
        stats_out->header_bytes    = st62.header_bytes;
        stats_out->total_tiles     = st62.total_tiles;
        stats_out->skip_tiles      = st62.skip_tiles;
        stats_out->gmv_exact_tiles = st62.gmv_exact_tiles;
        stats_out->gmv_delta_tiles = st62.gmv_delta_tiles;
        stats_out->intra_tiles     = st62.intra_tiles;
        stats_out->ibc_sub8_hits   = st62.ibc_sub8_hits;
        stats_out->ibc_sub8_total  = st62.ibc_sub8_total;
        stats_out->gf_fold_hits    = st62.gf_fold_hits;
        stats_out->pal_hits        = st62.pal_hits;
        for (int i = 0; i < 4; i++) stats_out->ct_hist[i] = st62.ct_hist[i];
        stats_out->global_dx       = st62.global_dx;
        stats_out->global_dy       = st62.global_dy;
        stats_out->alpha_opaque    = st62.alpha_opaque;
        stats_out->kernel_N        = st62.kernel_N;
        stats_out->pix_fmt         = st62.pix_fmt;
        stats_out->num_slices      = st62.num_slices;
        stats_out->is_keyframe     = st62.is_keyframe;
    }
    return out_len;
}

size_t logos_decompress_frame(
    logos_ctx_t *ctx,
    const uint8_t *src, size_t src_len,
    const logos_frame_view_t *prev,
    logos_frame_mut_t *out,
    int num_threads
) {
    logos62_frame_view_t p62;
    if (prev) p62 = to_v62_view(prev);
    logos62_frame_mut_t m62;
    for (int i = 0; i < 4; i++) { m62.data[i] = out->data[i]; m62.linesize[i] = out->linesize[i]; }
    m62.width = out->width; m62.height = out->height; m62.fmt = (logos62_pixfmt_t)out->fmt;

    return logos62_decompress_frame((logos62_ctx_t *)ctx, src, src_len, prev ? &p62 : NULL, &m62, num_threads);
}
