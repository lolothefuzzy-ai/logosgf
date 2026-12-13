/* lgf: the .lgf container for logos_pack streams (little-endian throughout).
 *
 * Header, 64 bytes:
 *   0  "LOGOSGF\0"      8  u16 version (1, 2; 3 or 4 for 10-bit files)  10 u16 header size (64)
 *   12 u32 width        16 u32 height           20 u32 fps numerator     24 u32 fps denominator
 *   28 u32 frame count (0 = unknown: written while streaming, or the writer stopped early)
 *   32 u64 index offset (0 = no index)          40 u32 flags (bit 0: index present)
 *   44 u32 largest frame record payload
 *   48 u8 layout (version 2; version 1 files are RGB):
 *        0 RGB      one logos_pack stream, rgb24
 *        1 YUV444   one stream, the planes interleaved as U,Y,V in the three channels (spec §22)
 *        2 PLANAR   two streams: luma as (128, Y, 128) at W x H, and chroma as (U, V, 128) at the subsampled size
 *                   (ceil(W / 2^csx) x ceil(H / 2^csy)); constant channels cost almost nothing
 *        3 GRAY     one stream: the luma stream of PLANAR
 *   49 u8 chroma shift x (csx)   50 u8 chroma shift y (csy)   (PLANAR: 1,1 = 4:2:0; 1,0 = 4:2:2)
 *   51 u8 matrix coefficients  52 u8 colour primaries  53 u8 transfer characteristics  (ITU-T H.273 codes, 2 = unknown)
 *   54 u8 range (0 limited, 1 full, 2 unknown)  55 u8 chroma location (H.273 chroma_sample_loc_type + 1; 0 unknown)
 *   56 u8 bits per sample stored: 8, or 10 (versions 3, 4; not RGB, 4:1:1 or 4:1:0). Sources of other depths above 8
 *        are refused or stored truncated to their top 8 bits (flag bit 1)
 *   57..59 reserved (0)      60 u32 CRC-32 of bytes 0..59
 * flags: bit 0 index present; bit 1 samples truncated to 8 bits (not lossless against the source); bit 2 converted
 *   to RGB from another pixel format (not lossless against the source's own samples).
 * Frame record: u32 size | key << 31, then size bytes: one logos_pack frame (it carries its own CRC), or for PLANAR
 *   u32 luma length, the luma frame, the chroma frame.
 *   10 bits: u32 base length, the base (the 8-bit record above, of the top 8 bits of every sample), u8 flags, then per
 *   plane (Y, U, V; GRAY: Y) its low-pair record. Version 4: flags bit 0 = low-pair restart (every keyframe; an
 *   encoder may restart elsewhere too), records of include/lowpair4.h (spec §77). Version 3: flags bit 0 = key (the
 *   low-pair tables reset), records of include/lowpair.h (spec §72-73); read only.
 * Index (optional, after the last frame): "LGFI", u32 n, n x { u32 frame number, u64 byte offset of its record } for
 *   every keyframe, u32 CRC-32 of the entries; then a 16-byte trailer at the very end of the file:
 *   u64 index offset, u32 n, "LGFX". A player reads the trailer with one ranged read to seek; a file without an index
 *   (a stream cut short) still plays from the front.
 */
#ifndef LGF_H
#define LGF_H
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include "logos_pack.h"

#define LGF_HDR 64
#define LGF_VERSION 4
#define LGF_TRAILER 16

enum { LGF_RGB = 0, LGF_YUV444 = 1, LGF_PLANAR = 2, LGF_GRAY = 3 };
#define LGF_F_INDEX 1u
#define LGF_F_TRUNCATED 2u
#define LGF_F_CONVERTED 4u
typedef struct {
    uint32_t width, height, fps_num, fps_den, frames, flags, max_frame;
    uint64_t index_offset;
    uint8_t layout, csx, csy, matrix, primaries, transfer, range, chroma_loc, depth;
    uint16_t version;   /* set by lgf_get_header; writers leave it 0 (10-bit files are written as version 4) */
} lgf_header;

typedef struct { uint32_t frame; uint64_t offset; } lgf_key;

uint32_t lgf_crc32(const uint8_t *p, size_t n);
void lgf_put_header(uint8_t out[LGF_HDR], const lgf_header *h);
int  lgf_get_header(const uint8_t in[LGF_HDR], lgf_header *h); /* 1 ok, 0 bad magic / version / CRC / sizes */

/* writer: frames are appended; lgf_close writes the index and, if the file is seekable, patches the header */
typedef struct lgf_writer lgf_writer;
lgf_writer *lgf_open_write(FILE *f, const lgf_header *h); /* width, height, fps, layout and colour fields are used */
int  lgf_write_frame(lgf_writer *wr, const uint8_t *frame, size_t len, int key); /* 1 ok */
int  lgf_close_write(lgf_writer *wr);                                            /* 1 ok; frees wr, not f */
uint64_t lgf_written(const lgf_writer *wr);

/* reader: sequential (lgf_next) with optional index (lgf_load_index needs a seekable file) */
typedef struct lgf_reader lgf_reader;
lgf_reader *lgf_open_read(FILE *f, lgf_header *h);          /* NULL: not an .lgf file */
int  lgf_next(lgf_reader *rd, uint8_t **frame, size_t *len, int *key); /* 1 frame, 0 clean end, -1 damaged */
int  lgf_load_index(lgf_reader *rd, const lgf_key **keys, uint32_t *n); /* 1 ok, 0 none / invalid */
int  lgf_seek_key(lgf_reader *rd, uint32_t k);              /* position at index entry k; 1 ok */
void lgf_close_read(lgf_reader *rd);                        /* frees rd, not f */

/* Pictures as the tools exchange them: ffmpeg's rawvideo layout for the header's pixel format, planes back to back,
 * no padding: RGB rgb24; YUV444 yuv444p (Y, U, V planes); PLANAR yuv420p / yuv422p (chroma ceil(W / 2^csx) x
 * ceil(H / 2^csy)); GRAY gray. 10 bits: the same planes with 16-bit little-endian samples (yuv420p10le, gray10le ...). lgf_picture_bytes gives its size; lgf_plane_dims the size of plane p (0 Y, 1 U, 2 V). */
const char *lgf_pix_fmt(const lgf_header *h);  /* ffmpeg name of the picture format ("rgb24", "yuv420p", ...) */
size_t lgf_picture_bytes(const lgf_header *h);
int    lgf_planes(const lgf_header *h);       /* 1 (RGB: one interleaved plane; GRAY) or 3 */
void   lgf_plane_dims(const lgf_header *h, int p, uint32_t *w, uint32_t *ht);
int    lgf_layout_valid(const lgf_header *h);  /* 1 if layout and chroma shifts are a supported combination */

/* Codec for a header's layout: one or two logos_pack contexts. Encoder and decoder alike. */
typedef struct lgf_codec lgf_codec;
lgf_codec *lgf_codec_create(const lgf_header *h, const lp_config *cfg); /* cfg may be NULL */
size_t lgf_codec_frame_cap(const lgf_codec *c);                         /* largest encoded frame record payload */
size_t lgf_codec_encode(lgf_codec *c, const uint8_t *pic, int key, uint8_t *out); /* bytes, 0 on failure */
int    lgf_codec_decode(lgf_codec *c, const uint8_t *in, size_t len, uint8_t *pic); /* 1 ok, 0 damaged */
/* Pipelined decode (10-bit version 4: the low pairs of one frame decode on worker threads while the next record's
   base decodes; other files: no lag). Push the records in order, then NULL to flush. Each call returns the next
   picture in order, or NULL when none is ready yet; the picture stays valid until the next call. *ok = 0: damaged
   (lgf_codec_error), and every later push fails until lgf_codec_reset. Do not mix with lgf_codec_decode on one codec
   between resets. */
const uint8_t *lgf_codec_push(lgf_codec *c, const uint8_t *in, size_t len, int *ok);
void   lgf_codec_reset(lgf_codec *c);   /* decoder: before decoding from a keyframe after a seek */
int    lgf_codec_error(const lgf_codec *c);
size_t lgf_codec_mem(const lgf_codec *c);
void   lgf_codec_destroy(lgf_codec *c);
#endif
