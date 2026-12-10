#ifndef LOGOS_CORE_IBC_FRAME_H
#define LOGOS_CORE_IBC_FRAME_H

#include "codec_v62.h"
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * LOGOS 8x8 Frame-Memory Intra Block Copy (Grid-Aligned Hash + Sub-Grid Probes)
 *
 * Decoder RAM = 0 BYTES (copies 8x8 blocks directly out of already-decoded
 * `out` frame memory).
 *
 * 16-Bit Hybrid Wire Descriptor (`uint16_t code`):
 *   - Bit 15 == 0 (`0x0001..0x7FFF`): Grid-aligned 8x8 block distance `1..32767`
 *   - Bit 15 == 1 (`0x8000 | (dy:7 << 8) | (dx_plus_64:8)`):
 *     Unaligned pixel offset `rx = bx - dx`, `ry = by - dy` (`dy in 0..127`,
 *     `dx in -64..+191`), strictly verified causal & non-overlapping!
 * ============================================================================ */

bool     logos_ibc_is_const_8x8(const logos62_frame_view_t *fv, int x0, int y0, bool alpha_active);
uint32_t logos_ibc_hash_8x8(const logos62_frame_view_t *fv, int x0, int y0, bool alpha_active);
bool     logos_ibc_equal_8x8(const logos62_frame_view_t *fv, int ax, int ay, int bx, int by, bool alpha_active);
void     logos_ibc_copy_8x8_mut(logos62_frame_mut_t *out, int dst_x, int dst_y, int src_x, int src_y);

static inline void logos_ibc_b8_to_xy(int32_t b_idx, int N, int mw, int my0, int *ox, int *oy) {
    int sub_side = N / 8;
    int sub_cnt  = sub_side * sub_side;
    int32_t t_idx = b_idx / sub_cnt;
    int     q     = (int)(b_idx % sub_cnt);
    int     ly    = (int)(t_idx / mw);
    int     mx    = (int)(t_idx % mw);
    int     sy    = q / sub_side;
    int     sx    = q % sub_side;
    *ox = mx * N + sx * 8;
    *oy = (my0 + ly) * N + sy * 8;
}

/* Verify that reference 8x8 block `(rx, ry)` is strictly already-reconstructed and non-overlapping
 * before sub-block `(bx, by)` inside macro-tile `(tile_x0, tile_y0)` of stripe starting at `stripe_y0`. */
static inline bool logos_ibc_is_causal(
    int rx, int ry, int bx, int by,
    int tile_x0, int tile_y0, int N, int stripe_y0, int W, int H
) {
    if (rx < 0 || ry < stripe_y0 || rx + 8 > W || ry + 8 > H) return false;
    /* Region 1: Completed macro-tile rows strictly above `tile_y0` */
    if (ry + 8 <= tile_y0) return true;
    /* Region 2: Completed macro-tiles strictly to the left of `tile_x0` in the current macro-tile row */
    if (ry >= tile_y0 && ry + 8 <= tile_y0 + N && rx + 8 <= tile_x0) return true;
    /* Region 3: Same 8x8 scanline strictly left of `bx` inside current macro-tile */
    if (ry == by && rx + 8 <= bx) return true;
    return false;
}

/* Bounded encoder-only unaligned `(dx, dy)` sub-grid probe (called on O(1) grid-hash miss).
 * Updates `(*last_dx, *last_dy)` on hit so scrolled regions lock in 1 probe; returns 0 on miss. */
uint16_t logos_ibc_probe_unaligned(
    const logos62_frame_view_t *fv,
    int bx, int by, int tile_x0, int tile_y0, int N, int stripe_y0,
    bool alpha_active,
    int *last_dx, int *last_dy
);

/* Decode a 16-bit hybrid IBC descriptor into validated `(rx, ry)` coordinates; returns false if invalid. */
bool logos_ibc_decode_ref(
    uint16_t code, int32_t cur_b8,
    int bx, int by, int tile_x0, int tile_y0, int N, int mw, int my0, int W, int H,
    int *out_rx, int *out_ry
);

#ifdef __cplusplus
}
#endif

#endif /* LOGOS_CORE_IBC_FRAME_H */
