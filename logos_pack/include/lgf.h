/* lgf: the .lgf container for logos_pack streams (little-endian throughout).
 *
 * Header, 64 bytes:
 *   0  "LOGOSGF\0"      8  u16 version (1)      10 u16 header size (64)
 *   12 u32 width        16 u32 height           20 u32 fps numerator     24 u32 fps denominator
 *   28 u32 frame count (0 = unknown: written while streaming, or the writer stopped early)
 *   32 u64 index offset (0 = no index)          40 u32 flags (bit 0: index present)
 *   44 u32 largest frame record payload         48..59 reserved (0)      60 u32 CRC-32 of bytes 0..59
 * Frame record: u32 size | key << 31, then size bytes of one logos_pack frame (which carries its own CRC).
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

#define LGF_HDR 64
#define LGF_VERSION 1
#define LGF_TRAILER 16

typedef struct {
    uint32_t width, height, fps_num, fps_den, frames, flags, max_frame;
    uint64_t index_offset;
} lgf_header;

typedef struct { uint32_t frame; uint64_t offset; } lgf_key;

uint32_t lgf_crc32(const uint8_t *p, size_t n);
void lgf_put_header(uint8_t out[LGF_HDR], const lgf_header *h);
int  lgf_get_header(const uint8_t in[LGF_HDR], lgf_header *h); /* 1 ok, 0 bad magic / version / CRC / sizes */

/* writer: frames are appended; lgf_close writes the index and, if the file is seekable, patches the header */
typedef struct lgf_writer lgf_writer;
lgf_writer *lgf_open_write(FILE *f, uint32_t w, uint32_t h, uint32_t fps_num, uint32_t fps_den);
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
#endif
