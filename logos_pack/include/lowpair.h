/* lowpair: the low 2 bits of 10-bit samples ("the low pair"), coded per plane given its top 8 bits (spec §72, P5c).
 *
 * The top 8 bits of every sample are known first (the 8-bit codec decodes them). Each low pair is one 4-symbol state,
 * coded with an adaptive range coder (32-bit range, carry propagation). Its table is chosen by enumeration (no weighting):
 *   activity  k: 64 bins per 16x16 tile of the plane: largest k with 1 + S/n >= 2^(5k/64), S = sum over the tile of
 *                |top-8 sample - MED prediction from the top 8 bits|, n = samples in the tile
 *   previous  p: the co-located low pair of the previous frame (0 on a keyframe)
 *   relative  r: clamp(MED prediction of the 10-bit value - 4 x top-8 sample + 2, 0, 7) (where the prediction sits
 *                relative to the sample's cell of 4 values)
 *   fine table (k, p, r) once it holds 64 samples (total >= 132), else coarse table (k >> 3, p, r).
 * MED: a = left, b = above, c = above-left; first row: left (0 at the first sample); first column: above.
 * Table entries: integers, start at 1, +2 per coded symbol in both tables; when a total passes LOWPAIR_LIMIT every
 * entry becomes (e + 1) >> 1. Tables carry across frames and reset on keyframes.
 * Skip-linked copy: a 16x16 tile whose top 8 bits equal the previous frame's has a flag "low pair unchanged" (binary
 * table by the left tile: not eligible / flag 0 / flag 1); a flagged tile copies the previous low pairs and codes no
 * symbols. All flags of the plane come first in the stream, then the samples in raster order.
 * Plane record: u8 mode (bits 0-1: 0 coded, 1 raw = 4 pairs per byte, first pair in the low bits, raster order; bit 2:
 *   tile flags present), u32 payload bytes, payload. Raw planes leave the tables unchanged.
 */
#ifndef LOWPAIR_H
#define LOWPAIR_H
#include <stddef.h>
#include <stdint.h>

#define LOWPAIR_LIMIT 4096u

typedef struct lowpair lowpair;
lowpair *lowpair_create(uint32_t w, uint32_t h);
void     lowpair_destroy(lowpair *s);
void     lowpair_reset(lowpair *s);              /* forget the tables and the previous frame (keyframe, seek) */
size_t   lowpair_cap(uint32_t w, uint32_t h);    /* largest plane record */
size_t   lowpair_mem(const lowpair *s);
/* hi: top 8 bits, lo: low pairs (0..3), w x h each. Returns the record size (0 on failure). */
size_t   lowpair_encode(lowpair *s, const uint8_t *hi, const uint8_t *lo, int key, uint8_t *out);
/* Returns the bytes consumed (0: damaged, or a non-key frame without a previous one). */
size_t   lowpair_decode(lowpair *s, const uint8_t *hi, const uint8_t *in, size_t len, int key, uint8_t *lo);
#endif
