#ifndef LOGOS_CODEC_H
#define LOGOS_CODEC_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * LOGOS Standalone Codec Public API (v1.0 Bitstream / v6.3 Engine)
 *
 * Strict Zero-I/O Core Library:
 *   - Multi-format video & still frames (RGB24, BGRX32, BGRA32, NV12, I420, I444)
 *   - 2D spatial byte planes (masks, alpha, grayscale, depth slices)
 *   - Auto-routed 1D & structured buffers (1D, STRIDE2, STRIDE4, STRIDE16)
 *   - Lossless stereo/mono 16-bit PCM audio (Mid/Side + 2nd-order LPC + CLZ Rice)
 *
 * L1D Cache Budget:
 *   - 384 B static algebraic GF LUTs (GF8, GF8_PAR_OUT, GF16) + 16 B GF16_INV
 *   - 0 B SWAR 4xGF(2) & bit-sliced GF(4)xGF(4) decode kernels
 *   - 16 KB 2-way encoder-only 8x8 Frame-Memory IBC table (0 B decoder RAM)
 * ============================================================================ */

#define LOGOS_MAX_THREADS 16

/* ---- Pixel Formats ---- */
typedef enum {
    LOGOS_PIX_RGB24  = 0,
    LOGOS_PIX_BGRX32 = 1,
    LOGOS_PIX_BGRA32 = 2,
    LOGOS_PIX_NV12   = 3,
    LOGOS_PIX_I420   = 4,
    LOGOS_PIX_I444   = 5
} logos_pixfmt_t;

/* ---- Structured Buffer Layouts (Auto-Router) ---- */
typedef enum {
    LOGOS_LAYOUT_AUTO      = 0, /* Auto-probes 1D, LZ-Lite, Stride-2, Stride-4, Stride-16 */
    LOGOS_LAYOUT_2D_PLANE  = 1, /* 2D spatial image / depth / mask plane */
    LOGOS_LAYOUT_1D_LINEAR = 2, /* Raw 1D byte stream */
    LOGOS_LAYOUT_STRIDE2   = 3, /* 16-bit elements (16-bit HDR/depth, sensors) */
    LOGOS_LAYOUT_STRIDE4   = 4, /* 32-bit elements (IEEE-754 float32, packed RGBA/words) */
    LOGOS_LAYOUT_STRIDE16  = 5, /* 16-byte packed telemetry / network structs */
    LOGOS_LAYOUT_LZ_LITE   = 6  /* Zero-Dec-LUT LZ-Lite (16KB enc hash, 0B dec RAM: text/code/JSON) */
} logos_layout_t;

/* ---- Unified Codec Tuning Profiles ---- */
typedef enum {
    LOGOS_PROFILE_ULTRA_FAST_VIDEO = 0, /* 32x32 macro-tiles, CLZ Rice + SKIP/GMV, 0B ring */
    LOGOS_PROFILE_BALANCED         = 1, /* 32x32 macro-tiles, 16KB 8x8 IBC + Best-CT + CLZ Rice */
    LOGOS_PROFILE_MAX_RATIO_UI     = 2, /* 16x16 macro-tiles, 16KB 8x8 IBC + Quad-GF + Palettes */
    LOGOS_PROFILE_STRUCTURED_DATA  = 3  /* 16x16 tiles, Auto-Stride + Quad-GF (SWAR GF2/GF4 + GF8/16) */
} logos_profile_t;

/* ---- Unified Wire Tile-Tag Constants (v1.0 Spec) ---- */
#define LOGOS_TAG_IDLE_BASE       0x00u /* 0x00..0x3F: Coalesced IDLE run (1..64 tiles) */
#define LOGOS_TAG_CONST_BASE      0x40u /* 0x40..0x7F: Coalesced CONST run (1..64 tiles) + 1B val */
#define LOGOS_TAG_RICE_BASE       0x80u /* 0x80..0xBF: CLZ Rice / RLE-Rice [10|00|k:3|rle:1] */
#define LOGOS_TAG_RAW_SHIELD_BASE 0xC0u /* 0xC0..0xCF: Coalesced RAW_SHIELD bypass (1..16 tiles) */
#define LOGOS_TAG_QUAD_GF_RAW     0xD1u /* 0xD1: Quad-Adaptive 16x16/8x8 GF on raw tile */
#define LOGOS_TAG_QUAD_GF_PRED    0xD2u /* 0xD2: Quad-Adaptive 16x16/8x8 GF on MED residuals */
#define LOGOS_TAG_PAL_GF2         0xD3u /* 0xD3: Local 2-color (1-bit) tile palette */
#define LOGOS_TAG_PAL_GF4         0xD4u /* 0xD4: Local 4-color (2-bit) tile palette */
#define LOGOS_TAG_RICE_HO         0xD5u /* 0xD5: Higher-Order Delta2/Delta3 Rice/RLE-Rice */

/* ---- Stride-Aware Frame Descriptors ---- */
typedef struct {
    const uint8_t *data[4];
    uint32_t       linesize[4];
    int            width;
    int            height;
    logos_pixfmt_t fmt;
} logos_frame_view_t;

typedef struct {
    uint8_t       *data[4];
    uint32_t       linesize[4];
    int            width;
    int            height;
    logos_pixfmt_t fmt;
} logos_frame_mut_t;

/* ---- Runtime Codec Configuration ---- */
typedef struct {
    logos_profile_t profile;
    int             kernel_N;          /* 16 or 32 */
    int             num_threads;       /* 1..16 intra-frame wave stripes */
    uint8_t         ibc_htab_pow2;     /* 0=OFF, 10=4KB, 12=16KB (L1D default), 14=64KB */
    uint8_t         ibc_ways;          /* 1 or 2 (2-way default) */
    bool            enable_gf_fold;    /* Enable Quad-Adaptive GF cascade (gated at best_len > 40B) */
    bool            enable_best_ct;    /* Enable 2-bit per-tile Best-CT (G/R/B/None) */
    bool            fast_entropy_gate; /* Bypass incompressible noise via RAW_SHIELD */
} logos_codec_cfg_t;

typedef struct {
    uint64_t raw_bytes;
    uint64_t comp_bytes;
    uint64_t header_bytes;
    uint64_t total_tiles;
    uint64_t skip_tiles;
    uint64_t gmv_exact_tiles;
    uint64_t gmv_delta_tiles;
    uint64_t intra_tiles;
    uint64_t ibc_sub8_hits;
    uint64_t ibc_sub8_total;
    uint64_t gf_fold_hits;
    uint64_t pal_hits;
    uint64_t ct_hist[4];
    int8_t   global_dx;
    int8_t   global_dy;
    uint8_t  alpha_opaque;
    uint8_t  kernel_N;
    uint8_t  pix_fmt;
    uint8_t  num_slices;
    uint8_t  is_keyframe;
} logos_frame_stats_t;

typedef struct {
    uint64_t raw_bytes;
    uint64_t comp_bytes;
    uint64_t total_tiles;
    uint64_t idle_const_tiles;
    uint64_t rice_tiles;
    uint64_t pal_tiles;
    uint64_t gf_tiles;
    uint64_t raw_shield_tiles;
    uint8_t  chosen_layout;
} logos_buffer_stats_t;

typedef struct logos_ctx_s logos_ctx_t;

/* ---- Preset Configuration Builder ---- */
static inline logos_codec_cfg_t logos_profile_cfg(logos_profile_t profile, int threads) {
    logos_codec_cfg_t c;
    c.profile           = profile;
    c.num_threads       = (threads < 1) ? 4 : ((threads > LOGOS_MAX_THREADS) ? LOGOS_MAX_THREADS : threads);
    c.ibc_ways          = 2;
    c.enable_best_ct    = true;
    c.fast_entropy_gate = true;
    switch (profile) {
        case LOGOS_PROFILE_ULTRA_FAST_VIDEO:
            c.kernel_N       = 32;
            c.ibc_htab_pow2  = 0;
            c.enable_gf_fold = false;
            break;
        case LOGOS_PROFILE_MAX_RATIO_UI:
            c.kernel_N       = 16;
            c.ibc_htab_pow2  = 12; /* 16 KB L1D enc LUT, 0 B dec LUT */
            c.enable_gf_fold = true;
            break;
        case LOGOS_PROFILE_STRUCTURED_DATA:
            c.kernel_N       = 16;
            c.ibc_htab_pow2  = 10;
            c.enable_gf_fold = true;
            break;
        case LOGOS_PROFILE_BALANCED:
        default:
            c.kernel_N       = 32;
            c.ibc_htab_pow2  = 12;
            c.enable_gf_fold = false;
            break;
    }
    return c;
}

/* ---- Global One-Time LUT Init (idempotent) ---- */
void logos_codec_init(void);

/* ---- Frame Engine API ---- */
logos_ctx_t *logos_ctx_create(int max_width, int max_height, int max_threads);
void         logos_ctx_destroy(logos_ctx_t *ctx);
size_t       logos_frame_raw_bytes(int width, int height, logos_pixfmt_t fmt);

size_t logos_compress_frame(
    logos_ctx_t *ctx,
    const logos_frame_view_t *curr,
    const logos_frame_view_t *prev,
    const logos_codec_cfg_t *cfg,
    uint8_t *dst, size_t dst_cap,
    logos_frame_stats_t *stats_out
);

size_t logos_decompress_frame(
    logos_ctx_t *ctx,
    const uint8_t *src, size_t src_len,
    const logos_frame_view_t *prev,
    logos_frame_mut_t *out,
    int num_threads
);

/* ---- 2D Plane & Structured Buffer API (Step 2 Target) ---- */
size_t logos_compress_plane(
    const uint8_t *src, int width, int height, int stride,
    const logos_codec_cfg_t *cfg,
    uint8_t *dst, size_t dst_cap,
    logos_buffer_stats_t *stats_out
);

size_t logos_decompress_plane(
    const uint8_t *src, size_t src_len,
    uint8_t *dst, int width, int height, int stride
);

size_t logos_compress_buffer(
    const uint8_t *src, size_t len,
    logos_layout_t layout,
    const logos_codec_cfg_t *cfg,
    uint8_t *dst, size_t dst_cap,
    logos_buffer_stats_t *stats_out
);

size_t logos_decompress_buffer(
    const uint8_t *src, size_t src_len,
    uint8_t *dst, size_t dst_cap
);

/* ---- Dedicated Lossless Stereo/Mono PCM16 Audio API (Step 2 Target) ---- */
size_t logos_compress_pcm16(
    const int16_t *samples, size_t num_frames, int channels,
    uint8_t *dst, size_t dst_cap
);

size_t logos_decompress_pcm16(
    const uint8_t *src, size_t src_len,
    int16_t *samples_out, size_t max_frames, int *channels_out
);

/* ---- 1D Adaptive D0-D3 + Truncated Bitplane Differential API ('DF') ---- */
size_t logos_diff1d_compress_bp(
    const uint8_t *src, size_t n_samples, int sample_bytes,
    uint8_t *dst, size_t dst_cap
);

size_t logos_diff1d_decompress_bp(
    const uint8_t *src, size_t src_len,
    uint8_t *dst, size_t dst_cap, int *sample_bytes_out
);

#ifdef __cplusplus
}
#endif

#endif /* LOGOS_CODEC_H */
