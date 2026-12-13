/* logos_pack — header-shaped tile packages with motion modes (LOGOS reference, v0.10-dev; bitstream version 10, unreleased)
 *
 * Frame -> 16x16 tiles (RGB24).
 *   frame hdr  : 20 B  magic "LP", version, flags, w, h, global MVs G0 and G1 (int16 x,y), CRC-32C of the frame
 *                (bytes 16-19, computed with them zero). Keyframe: bytes 8-9 (G0.x) = panel size P instead.
 *                Flags bit 7: a value-map block follows the header (keyframe: mask + 32-B bitmaps; P frame: new mask
 *                | extended channels << 3, + their bitmaps)
 *   skip map   : 1 bit per tile (tile identical to co-located tile of previous frame). v0.10: coded block, mode byte
 *                0 raw bitmap | 1 binary rANS, context left/above/previous frame's bit | 2 same without the previous
 *                frame (batch encoding) | 3 nothing skipped; coded: 8 x 6-bit probability addresses (6 B), u32 length, rANS
 *   lengths    : u16 table-section bytes, u8 slice count S, the table section, S x (u32 H bytes,
 *                u32 M bytes, u32 L bytes), then per slice its H, M and L streams:
 *   H stream   : one entry per non-skipped tile of the slice, in raster order. Persistence: kind 6
 *                REPEAT(n) repeats the previous entry n times (arg 0..14 -> 1..15,
 *                arg 15 + byte k -> 16+k)
 *   reference prefix (before an explicit-vector entry, kinds 3/4/5): 0x50 = back to t-1, 0xE0 | v = frame t-(v+2),
 *                0xD0 d = frame t-d (d >= 18). Sticky along the tile row (row start: t-1). Needs a panel (P > 0).
 *   tile entry : 1 byte = kind(hi nibble) | arg(lo nibble)
 *       kind 0  CODED     arg = op(2b)<<2 | 00         op: MED LEFT TSUB TXOR
 *       kind 1  COPY      arg = candidate (0=G0 1=G1 2=left tile MV 3=top tile MV)
 *       kind 2  MC_RES    arg = candidate(2b)<<2 | 00
 *       kind 3  COPY_MV   arg 0, + int8 dx, int8 dy
 *       kind 4  MC_RES_MV arg = quarter-pel fraction fx | fy << 2 (bilinear), + int8 dx, int8 dy
 *       kind 5  MC_RES_MV with the bicubic filter (arg != 0), + int8 dx, int8 dy
 *       kind 7  HIST      arg = slot bits 19..16, + slot bits 15..8, 7..0: copy tile history slot (v0.9)
 *       +8 on kinds 0/2/4/5 = cross-channel: residuals of R and B coded relative to G
 *       0xB_    IBC       intra block copy, 4 B: the low nibble + 3 bytes = dx (signed 14 bit) << 14 | dy (signed 14
 *                         bit). Copies the 16x16 block at (x+dx, y+dy) of the frame being decoded; the source lies
 *                         fully above the tile row or fully left of the tile (any slice above). Allowed on keyframes.
 *       0x9_    SPLIT     four 8x8 quarters, each with its own source, then one 16x16 residual (optional), 2..18 B:
 *                         e0 = 0x90 | res (bit 0: a payload follows, coded like kind 4) | cc << 1 (cross-channel);
 *                         bits 2-3 = 0. e1 = 2-bit type per quarter (q0 = bits 1..0, raster order), then per quarter:
 *                           0 MV    3 B: fraction fx | fy << 2 (lo nibble) | ref << 4 (0 = t-1, r = panel slot r-1),
 *                                   int8 dx, int8 dy; bilinear only
 *                           1 IBC   4 B: as the IBC entry (top nibble 0), 8x8 source in the frame being decoded
 *                           2 SAME  0 B: the previous quarter's source (not on q0)
 *                           3 COLOC 0 B: co-located 8x8 of t-1; on keyframes zero prediction
 *                         Keyframes allow IBC / SAME / COLOC only. The tile's MV candidate for its neighbours is the
 *                         first t-1 MV quarter's vector (0 if none).
 *       (the low 2 arg bits held the group shape up to v0.6; reserved = 0 since v0.7)
 *   H length word: bits 0-29 = H bytes, bit 31 = indexed form, bit 30 = entropy coded.
 *   indexed form (vectors from a per-slice list): u8 K (0..16) seed vectors (tag 0 + [fr | ref << 4][dx][dy], tag 1 +
 *     4 B IBC), then the entries above with explicit vectors replaced by codes into a 16-entry move-to-front list of
 *     the slice's vectors (every vector used moves to the front; REPEAT does not touch it):
 *       kinds 3/4/5/0xC/0xD, 0xB_: low nibble 1..13 = list entry 0..12, 15 = escape + the raw vector (kinds 4/5:
 *         fraction byte + dx + dy), 14 = near list entry 0 (motion only): one byte ex << 4 | ey
 *       SPLIT: e0 bits 2-3 = 1..3 stand for e1 = 0x00 / 0x08 / 0x80 (e1 omitted), 0 = e1 follows. Then one nibble per
 *         MV / IBC quarter: 0..13 = list entry, 14 = near (+ base entry, ex, ey nibbles), 15 = escape; padded to a
 *         byte with 0, then the escaped raw vectors in order
 *       near: same reference as the base entry, quarter-pel position + (ex - 7, ey - 7), ex, ey in 0..14
 *   entropy coded (LP_HAC): LEB128 byte count n, 4-byte rANS state, 16-bit words: the n header bytes (raw or indexed
 *     form) as nibbles, with the frame's tables (contexts 108..173: entry kind given the previous kind, argument given
 *     the kind, one per field of REPEAT / prefix / e1 / quarter code / near / vector / IBC / HIST / seed bytes); the
 *     state must return to 2^16 exactly at the stream end. Header symbols join the carried counts like payload ones.
 *   payload (kinds 0, 2, 4): 3 x 256 residual bytes per tile (zigzag; raw XOR for TXOR), split MSB/LSB:
 *     M stream : per 4x4 block and channel a zero flag; per value of a non-zero block a 16-ary symbol
 *                (bit length + the next bit below the top bit). 8-state interleaved rANS, 12-bit
 *                probabilities; contexts: heat(left, top, top-left magnitudes implied by the symbols) x
 *                base (G magnitude, for R and B); flags: left/top flag x G's flag. 108 contexts (+ 66 header contexts).
 *     L stream : the remaining low bits of each value, raw, as a separate pass.
 *     The payload tiles of a tile row are coded in groups of 4, interleaved (G flags, G values, R/B flags,
 *     R/B values; blocks in raster order, pixels in raster order within a block).
 *     Tables are fixed for the whole frame. Per context the table section holds 1 flag bit:
 *       0 = carried table (from symbol counts both sides keep: prior on keyframes, halved per frame,
 *           plus every coded symbol, which joins the counts LP_DELAY = 4 frames after its frame), 1 = explicit table follows (16 x 6-bit log-scale weights).
 *     Slices: S bands of whole tile rows (slice s = rows ty*s/S ..), each with its own H, M (rANS) and
 *     L streams. Only intra block copies cross a slice edge (the threaded decoder waits for their source
 *     rows): intra prediction (MED) treats pixels above the slice as unavailable and the top MV candidate is 0
 *     on a slice's first row. Slices encode, decode and reconstruct in parallel (one pool per context).
 *     Contexts are independent of each other: several streams can be coded concurrently from
 *     different threads (see tools/lp_multi.c); that scales better than slices (no shared serial part).
 *
 * Tile history (v0.9): frame hdr byte 3 = key | hist << 1 | noinsert << 6 (store of 2^hist tiles, 0 = off;
 *   changes only on keyframes; noinsert: this frame's tiles are not inserted; bit 7 = value-map block). After each frame both sides insert its non-skipped tiles, in raster order, into the store:
 *   content already present moves to the head slot (its old slot is freed), new content takes the head slot
 *   (evicting it); the head advances by one per insert (ring). Keyframes empty the store. Content identity
 *   uses a fixed 64-bit tile hash (see tile_hash): normative for the store's behaviour, not for correctness.
 * Motion fetch clamps to the (padded) reference frame, so any vector is legal.
 * Global vectors (encoder choice, v0.10-dev, bitstream unchanged): G0/G1 are picked among the row/column projection
 *   vector, the previous frame's dominant vector and the strongest phase-correlation peaks (G channel decimated by d = 4,
 *   doubled until each side fits 512; Hann window; FFT up to 512 x 512). Each peak is refined at full resolution on a
 *   sample of changed tiles: every offset within +-d of it (96 tiles each), then a 1-px climb on the whole sample
 *   (exact tile matches first, then SAD). A plain hill climb random-walks on flat SAD (grain, noise, text) and missed
 *   up to 111 of 128 fast pans. lp_config.no_pcorr = 1 restores the v0.9 choice.
 * Lossless; the decoder is integer-only and deterministic.
 */
#ifndef LOGOS_PACK_H
#define LOGOS_PACK_H
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { LP_OP_MED = 0, LP_OP_LEFT = 1, LP_OP_TSUB = 2, LP_OP_TXOR = 3 };
enum { LP_SH_ROW = 0, LP_SH_COL = 1, LP_SH_BLK4 = 2, LP_SH_BLK8x2 = 3 };
enum { LP_K_CODED = 0, LP_K_COPY = 1, LP_K_MCRES = 2, LP_K_COPYMV = 3, LP_K_MCRESMV = 4, LP_K_SKIP = 5, LP_K_IBC = 6, LP_K_HIST = 7 }; /* LP_K_IBC: stats only (intra block copies) */

typedef struct lp_ctx lp_ctx;

typedef struct {
    uint32_t tiles, skipped;
    uint32_t kind_hist[8];    /* tiles per kind (LP_K_SKIP = skipped, LP_K_HIST = history copies) */
    uint32_t cc_tiles;        /* payload tiles coded cross-channel (R,B relative to G) */
    uint64_t side_bytes;      /* frame header + skip map + stream lengths */
    uint64_t header_bytes;    /* tile header stream (with repeat runs) */
    uint64_t width_bytes;     /* M stream: rANS-coded MSB symbols */
    uint64_t payload_bytes;   /* L stream: raw low bits */
    uint32_t mode_hist[16];   /* CODED tiles: op<<2|shape histogram */
    int g0x, g0y, g1x, g1y;   /* global vectors sent for this frame */
    uint32_t split_tiles;     /* tiles coded as split tiles (four 8x8 quarter sources) */
    uint32_t split_pan;       /* of those, tiles with a quarter from a panel frame */
} lp_stats;

typedef struct {
    int search_range;   /* explicit MV search radius in pixels (0 = off). default 8 */
    int global_range;   /* projection search radius for G0. default 64 */
    int fast;           /* encoder-side gating, bitstream unchanged (full search every 8th frame). default 0
                           1 = skip the cross-channel variant used by <10% / >90% of last frame's payload tiles
                           2 = also gate the explicit MV search on neighbour/previous-frame MV use */
    int slices;         /* encoder: independent slices per frame (whole tile rows), 0 = auto (1 per 8 rows, max 16).
                           More slices = better thread load balance, but cost ratio (no top candidate / intra
                           above a slice edge): mc3 1080p 43.5 at S=1, 42.8 at 4, 41.7 at 9. Use 1 when
                           parallelism comes from coding several streams at once */
    int threads;        /* worker threads (needs LP_THREADS build), 0/1 = one: slices in lp_encode / lp_decode,
                           frames in flight in lp_encode_frames / lp_decode_frames (threads + 2 slot contexts) */
    int hist;           /* v0.9 tile history: store of 2^hist tiles (768 B each; 17 = 96 MiB), 0 = off. Encoder
                           setting; the decoder follows the stream. With history on, batch calls code frame by
                           frame (the store is updated serially) */
    int no_pcorr;       /* v0.10 encoder: 1 = no phase-correlation global vector candidates (v0.9 behaviour: G0 from
                           row/column projections, G1 = last frame's dominant vector). Default 0 = on. Bitstream unchanged */
    int vmap;           /* v0.10 value map. On keyframes, each channel that uses <= 232 values is coded as ranks (bitmap of
                           33 B per channel in the keyframe). A later value outside the map drops that channel's map for
                           the rest of the stream, in an ordinary frame (1 B; both sides convert ref and the store).
                           0 = default: map only if a trial of the keyframe both ways (2 extra intra encodes) comes out
                           smaller; 1 = always map; -1 = off. Encoder setting; the decoder follows the stream. While a
                           map is live, batch calls code frame by frame */
    int panel;          /* v0.10 multi-reference panel: explicit-vector tiles may predict from frames t-2 .. t-(panel+1)
                           since the last keyframe (encoder setting, declared per keyframe; the decoder follows the
                           stream and keeps that many extra frames). 0 = default 16, -1 = off, max 32; capped so the
                           panel stays under 512 MiB. With a panel, batch calls code frame by frame */
    size_t mem_limit;   /* decoder memory budget in bytes (counted: the context, frame and decoder buffers, the history
                           store, panel frames, batch slot contexts; not thread stacks or the caller's buffers).
                           Decoder: a keyframe whose history store or panel would pass it is refused (lp_error =
                           LP_E_MEMLIMIT) before anything is allocated; batch calls keep fewer frames in flight (down to
                           the serial path). Encoder: panel and history are reduced (the larger first) so that a
                           serial decoder of the stream fits it (lp_decode_mem); encoder scratch is not counted.
                           lp_create fails if the frame buffers alone pass it. 0 = LP_MEM_DEFAULT, SIZE_MAX = none */
} lp_config;
#define LP_MEM_DEFAULT ((size_t)1 << 30) /* 1 GiB */

/* errors (lp_error: why the last decode call refused a frame) */
enum { LP_OK = 0, LP_E_DATA = 1 /* invalid or corrupt frame, or out of order */, LP_E_MEMLIMIT = 2 /* past mem_limit */,
       LP_E_NOMEM = 3 /* allocation failed */ };
typedef struct {
    int key, width, height;
    int hist;           /* history store log2 size (0 = off) */
    int panel;          /* keyframes: panel frames declared; -1 on other frames (they follow their keyframe) */
    size_t mem;         /* keyframes: lp_decode_mem of the declaration (a serial decoder from this keyframe on) */
} lp_frameinfo;

int     lp_frame_info(const uint8_t *in, size_t len, lp_frameinfo *fi); /* frame header only (no CRC check); 0 = not a frame */
size_t  lp_decode_mem(int width, int height, int hist, int panel);         /* bytes a serial decoder holds for such a stream */
size_t  lp_mem_used(const lp_ctx *c);  /* bytes counted against mem_limit now (slots included) */
int     lp_error(const lp_ctx *c);     /* LP_OK or the reason the last decode call refused a frame */
lp_ctx *lp_create(int width, int height);
lp_ctx *lp_create_cfg(int width, int height, const lp_config *cfg);
/* Frame-parallel batches: up to cfg.threads frames in flight (needs LP_THREADS and threads > 1; otherwise
 * frame by frame). Same bitstream semantics as the serial calls, and calls may be mixed: a batch continues
 * the context's state and leaves it as if its frames had been coded one by one. Encoder: each frame is
 * analysed on its own slot context (reference = previous input frame), so the bytes differ slightly from
 * lp_encode's (decisions use a model a few frames old). Decoder: output identical to lp_decode.
 * Memory: one full context per frame in flight.
 * lp_encode_frames: out[i] must hold lp_max_frame_bytes; len[i] receives the sizes, st may be NULL (else n
 *   entries). Returns the total bytes.
 * lp_decode_frames: returns the number of leading frames decoded correctly (n on success): a frame counts only if
 *   it consumed exactly len[i] bytes, with any thread count. After a failed frame the context's model and reference
 *   have advanced past it: retrying or skipping that frame is not supported, resume at the next keyframe.
 *   Exception: a frame whose CRC-32C does not match (bitstream 10: every frame carries one) is rejected by the
 *   header scan before it is decoded, so the context stays at the frame before it.
 * Integrity (all decode calls): a frame with a wrong CRC-32C returns 0 and leaves the context unchanged; the
 * same context accepts the intact frame next (lp_decode / lp_decode_damage). */
/* lp_decode_damage: like lp_decode, but rgb must hold this context's previous output (the same buffer every
 * call, e.g. a display surface): only tiles that changed are written (static content: most of the frame). */
size_t lp_decode_damage(lp_ctx *c, const uint8_t *in, size_t in_len, uint8_t *rgb);
/* lp_decode_planes: like lp_decode, but channel k of every pixel is written to planes[k] (width * height bytes; NULL =
 * that channel is not written). The deinterleave runs in the slice jobs, in parallel with the decode. */
size_t lp_decode_planes(lp_ctx *c, const uint8_t *in, size_t in_len, uint8_t *const planes[3]);
size_t lp_encode_frames(lp_ctx *c, const uint8_t *const *rgb, int n, uint8_t *const *out, size_t *len, lp_stats *st);
int lp_decode_frames(lp_ctx *c, const uint8_t *const *in, const size_t *len, int n, uint8_t *const *rgb);
void    lp_destroy(lp_ctx *c);
void    lp_reset(lp_ctx *c); /* forget previous frame (next frame is a keyframe) */

size_t  lp_max_frame_bytes(int width, int height);
size_t  lp_encode(lp_ctx *c, const uint8_t *rgb, uint8_t *out, lp_stats *st);
size_t  lp_decode(lp_ctx *c, const uint8_t *in, size_t in_len, uint8_t *rgb);

/* exposed for tests */
void lp_pack16(const uint8_t v[16], int w, uint8_t *out);
void lp_unpack16(const uint8_t *in, int w, uint8_t v[16]);
void lp_pack16_scalar(const uint8_t v[16], int w, uint8_t *out);
void lp_unpack16_scalar(const uint8_t *in, int w, uint8_t v[16]);
unsigned lp_sad_tile(const uint8_t *a, const uint8_t *b, size_t stride);
unsigned lp_sad_tile_scalar(const uint8_t *a, const uint8_t *b, size_t stride);

#ifdef __cplusplus
}
#endif
#endif
