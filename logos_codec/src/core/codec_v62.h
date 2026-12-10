#ifndef LOGOS_CODEC_V62_H
#define LOGOS_CODEC_V62_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * LOGOS v6.2.1 — 8x8 Frame-Memory IBC + 2-bit Best-CT + Configurable LUT
 *                Real-World OBS Multi-Format Lossless Video & Still Codec
 *
 * Key Capabilities:
 *   1. 8x8 Frame-Memory Intra Block Copy (IBC):
 *      - Encoder uses configurable pointer hash table (0 B, 4 KB, 16 KB, 64 KB,
 *        256 KB per thread; 1-way or 2-way associative) pointing directly into
 *        already-encoded stripe memory (ZERO duplicate pixel storage!).
 *      - Emits 2-byte relative block distance (covers up to 4.19M px = 2x 1080p!).
 *      - Decoder needs 0 BYTES of IBC LUT — copies 8x8 blocks directly out of
 *        its own already-reconstructed output frame buffer!
 *   2. 2-Bit Per-Tile Adaptive Color Transform (Best-CT: G / R / B / None)
 *   3. Configurable L1D/L2 Tile Ring (0..256 slots) + GF2/GF4 Local Palettes
 *   4. Native Stride-Aware Ingest: RGB24, BGRX32, BGRA32 (0B opaque skip),
 *      NV12, I420, I444 + Exact Arbitrary WxH (1920x1080, 1366x645, etc.).
 * ============================================================================ */

#define LOGOS62_MAX_THREADS    16
#define LOGOS62_MAX_RING_SLOTS 256
#define LOGOS62_MAX_RING_HTAB  1024

typedef enum {
    LOGOS62_PIX_RGB24  = 0,
    LOGOS62_PIX_BGRX32 = 1,
    LOGOS62_PIX_BGRA32 = 2,
    LOGOS62_PIX_NV12   = 3,
    LOGOS62_PIX_I420   = 4,
    LOGOS62_PIX_I444   = 5
} logos62_pixfmt_t;

typedef struct {
    const uint8_t   *data[4];
    uint32_t         linesize[4];
    int              width;
    int              height;
    logos62_pixfmt_t fmt;
} logos62_frame_view_t;

typedef struct {
    uint8_t         *data[4];
    uint32_t         linesize[4];
    int              width;
    int              height;
    logos62_pixfmt_t fmt;
} logos62_frame_mut_t;

/* Runtime LUT & Codec Tuning Profile */
typedef struct {
    int      kernel_N;       /* 16 (stills/UI) or 32 (high-throughput video) */
    int      num_threads;    /* 1..16 OpenMP wave-stripes */
    uint8_t  ibc_htab_pow2;  /* 0=OFF, 10=4KB, 12=16KB, 14=64KB, 16=256KB (enc-only!) */
    uint8_t  ibc_ways;       /* 1=direct-mapped, 2=2-way set-associative */
    uint16_t ring_slots;     /* 0, 16, 32 (default), 64, 128, 256 (0B..64KB @ N=16) */
    bool     enable_gf_fold; /* Enable Quad-Adaptive GF(16)/GF(8)/SWAR GF(4)/GF(2) @ N=16 */
} logos62_cfg_t;

typedef struct {
    uint64_t raw_bytes;
    uint64_t comp_bytes;
    uint64_t header_bytes;
    uint64_t total_tiles;
    uint64_t skip_tiles;
    uint64_t gmv_exact_tiles;
    uint64_t gmv_delta_tiles;
    uint64_t intra_tiles;
    uint64_t ibc_sub8_hits;   /* Exact 8x8 Frame-Memory IBC hits */
    uint64_t ibc_sub8_total;  /* Total 8x8 Intra sub-blocks tested */
    uint64_t ring_hits;
    uint64_t pal_hits;
    uint64_t gf_fold_hits;
    uint64_t ct_hist[4];
    uint64_t enc_lut_bytes_per_thread;
    uint64_t dec_lut_bytes_per_thread;
    uint8_t  alpha_opaque;
    int8_t   global_dx;
    int8_t   global_dy;
    uint8_t  kernel_N;
    uint8_t  pix_fmt;
    uint8_t  num_slices;
    uint8_t  is_keyframe;
} logos62_stats_t;

typedef struct logos62_ctx_s logos62_ctx_t;

logos62_ctx_t *logos62_ctx_create(int max_width, int max_height, int max_threads);
void           logos62_ctx_destroy(logos62_ctx_t *ctx);
size_t         logos62_frame_raw_bytes(int width, int height, logos62_pixfmt_t fmt);

static inline logos62_cfg_t logos62_default_cfg(int kernel_N, int threads) {
    logos62_cfg_t c;
    c.kernel_N      = (kernel_N == 32) ? 32 : 16;
    c.num_threads   = (threads < 1) ? 4 : threads;
    c.ibc_htab_pow2 = 12; /* 16 KB encoder-only pointer LUT (L1D fit), 0 B decoder LUT! */
    c.ibc_ways      = 2;
    c.ring_slots    = 32; /* 8 KB @ 16x16 */
    c.enable_gf_fold = false;
    return c;
}

size_t logos62_compress_frame_ex(
    logos62_ctx_t *ctx,
    const logos62_frame_view_t *curr,
    const logos62_frame_view_t *prev,
    const logos62_cfg_t *cfg,
    uint8_t *dst, size_t dst_cap,
    logos62_stats_t *stats_out
);

/* Convenience wrapper using default optimal LUT config */
size_t logos62_compress_frame(
    logos62_ctx_t *ctx,
    const logos62_frame_view_t *curr,
    const logos62_frame_view_t *prev,
    int kernel_N, int num_threads,
    uint8_t *dst, size_t dst_cap,
    logos62_stats_t *stats_out
);

size_t logos62_decompress_frame(
    logos62_ctx_t *ctx,
    const uint8_t *src, size_t src_len,
    const logos62_frame_view_t *prev,
    logos62_frame_mut_t *out,
    int num_threads
);

#ifdef __cplusplus
}
#endif

#endif /* LOGOS_CODEC_V62_H */
