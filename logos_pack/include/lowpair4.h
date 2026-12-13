/* lowpair4: the low 2 bits of 10-bit samples ("the low pair") with static tables and kernel tiles (.lgf v4; spec §77,
 * P5d; built on the measurements of §74-76). One plane at a time, given its top 8 bits.
 *
 * Chunk: the frames from a restart up to the next. A restart forgets everything (tables, previous frame), so chunks
 * decode independently of each other (in parallel). Inside a chunk a plane depends on the same plane of the frame
 * before.
 *
 * Contexts (as lowpair.h, spec §72): fine context i = k x 32 + p x 8 + r, with k the activity bin (64 per 16x16 tile,
 * from the top 8 bits), p the co-located low pair of the previous frame (0 after a restart), and r the relative state
 * clamp(MED of the 10-bit neighbours - 4 x top-8 sample + 2, 0, 7). Coarse context of i: ((k >> 3) x 4 + p) x 8 + r.
 *
 * Tables: every fine context has one static table of 4 entries, each >= 1, summing to 4096. Symbols are coded with a
 * range coder at r = range >> 12; tables do not change while a plane is decoded. A table record sets them all:
 *   relative-state tables: 8 x 3 raw 12-bit entries (the 4th is 4096 - the others)
 *   coarse context c (256): class (adaptive, 11 symbols): 0 = the relative-state table of r, else precision
 *     b = class + 2 (3..12) and 3 Elias-gamma(zigzag) differences from the relative-state table rescaled to 2^b
 *   fine context i (2048): mode (adaptive, 3 symbols, by the previous context's mode): 0 = its coarse table,
 *     1 = keep its current table (not after a restart), 2 = own table: precision class b - 3 (adaptive, 10 symbols),
 *     prior (adaptive bit, only if a current table exists: 0 coarse, 1 current), 3 Elias-gamma differences from the
 *     prior rescaled to 2^b
 *   a table of precision 2^b is used as its entries x 2^(12-b). Rescale (integer): q_s = max(1, (c_s T + n/2) / n),
 *   then the first largest entry takes the remainder (all entries T/4 if that leaves it < 1).
 * Tables hold until the next table record or restart.
 * Kernel tiles (8x8): kind 0 coded, 1 all zero, 2 the previous frame's low pairs (not after a restart), 3 top 8 bits
 * >> 6. Kinds are coded in raster order (adaptive, by the left tile's kind). Kernel tiles code no samples; when every
 * tile is a kernel the plane codes no samples at all.
 * Bands: the plane's rows in bands of B rows (B a multiple of 16), each with its own range coder stream, so bands
 * decode in parallel. A band's first row (other than row 0) takes the row above it as top 8 bits x 4 + 2 for its
 * contexts (that row's low pairs belong to another band).
 * Plane record: u8 mode (bits 0-1: 0 coded, 1 raw = 4 pairs per byte, first pair in the low bits, raster order;
 *   bit 2: table record present; bit 3: kernel map present), u32 payload bytes, payload. Coded payload: u8 B / 16
 *   (1..255), u32 head bytes, head (one range coder stream: table record, then kernel map; 0 bytes without either),
 *   then per band u32 bytes and its stream of samples in raster order (0 bytes: a band of kernel tiles only). Raw
 *   planes leave the tables unchanged.
 */
#ifndef LOWPAIR4_H
#define LOWPAIR4_H
#include <stddef.h>
#include <stdint.h>

typedef struct lowpair4 lowpair4;
lowpair4 *lowpair4_create(uint32_t w, uint32_t h);
void      lowpair4_destroy(lowpair4 *s);
void      lowpair4_restart(lowpair4 *s);           /* forget the tables and the previous frame */
size_t    lowpair4_cap(uint32_t w, uint32_t h);    /* largest plane record */
size_t    lowpair4_mem(const lowpair4 *s);
/* hi: top 8 bits, lo: low pairs (0..3), w x h each. restart: this frame starts a chunk. Returns the record size
   (0 on failure). */
size_t    lowpair4_encode(lowpair4 *s, const uint8_t *hi, const uint8_t *lo, int restart, uint8_t *out);
/* Returns the bytes consumed (0: damaged, or a frame inside a chunk without the frame before it). */
size_t    lowpair4_decode(lowpair4 *s, const uint8_t *hi, const uint8_t *in, size_t len, int restart, uint8_t *lo);

/* The same decode in steps, for parallel bands: begin (returns the number of bands, -1 damaged), then every band
   b = 0..n-1 in any order, from any thread (1 ok), then end (returns the bytes consumed). */
int       lowpair4_begin(lowpair4 *s, const uint8_t *hi, const uint8_t *in, size_t len, int restart, uint8_t *lo);
int       lowpair4_band(lowpair4 *s, const uint8_t *hi, int b, uint8_t *lo);
size_t    lowpair4_end(lowpair4 *s, const uint8_t *lo);
void      lowpair4_band_rows(const lowpair4 *s, int b, uint32_t *y0, uint32_t *y1);   /* rows y0..y1-1 of band b */
/* encoder: band rows (rounded up to a multiple of 16, at most 4080; 0: the default, about 256K samples per band) */
void      lowpair4_set_band_rows(lowpair4 *s, uint32_t rows);
/* d takes s's state (tables, previous frame): an encoder tries a frame both ways. Same size; 1 ok. */
int       lowpair4_copy(lowpair4 *d, const lowpair4 *s);
/* encoder statistics of the last encode (for benchmarks) */
typedef struct { int table, kernels; uint32_t table_bytes_est, kernel_tiles, tiles; } lowpair4_stats;
void      lowpair4_last(const lowpair4 *s, lowpair4_stats *st);
#endif
