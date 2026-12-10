#ifndef LOGOS_CONTAINER_H
#define LOGOS_CONTAINER_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * LOGOS `.lgs` (`LGS1`) Crash-Safe Seekable Container API
 *
 * File Header (32 bytes, little-endian):
 *   [0..3]   : Magic "LGS1"
 *   [4..5]   : uint16_t width  (exact unpadded, e.g. 1920)
 *   [6..7]   : uint16_t height (exact unpadded, e.g. 1080)
 *   [8]      : uint8_t  pix_fmt (logos_pixfmt_t 0..5)
 *   [9]      : uint8_t  kernel_N (16 or 32)
 *   [10]     : uint8_t  audio_channels (0, 1, or 2)
 *   [11]     : uint8_t  flags (bit 0: has_index_at_eof)
 *   [12..15] : uint32_t fps_num
 *   [16..19] : uint32_t fps_den
 *   [20..23] : uint32_t audio_sample_rate
 *   [24..27] : uint32_t header_crc32
 *   [28..31] : reserved (0)
 *
 * Self-Framed Chunk Envelope (24 bytes + payload):
 *   [0..3]   : FourCC ('VIDF', 'AUDF', 'INDX')
 *   [4..7]   : uint32_t flags (bit 0: KEYFRAME)
 *   [8..15]  : uint64_t pts_us
 *   [16..19] : uint32_t payload_len
 *   [20..23] : uint32_t payload_crc32 (IEEE 802.3 CRC32)
 *   [24..]   : payload bytes
 * ============================================================================ */

#define LGS_FOURCC_VIDF   0x46444956u /* 'VIDF' */
#define LGS_FOURCC_AUDF   0x46445541u /* 'AUDF' */
#define LGS_FOURCC_INDX   0x58444E49u /* 'INDX' */
#define LGS_FLAG_KEYFRAME 0x00000001u

typedef struct {
    uint16_t width;
    uint16_t height;
    uint8_t  pix_fmt;
    uint8_t  kernel_N;
    uint8_t  audio_channels;
    uint8_t  flags;
    uint32_t fps_num;
    uint32_t fps_den;
    uint32_t audio_rate;
} lgs_file_header_t;

typedef struct {
    uint64_t file_offset;
    uint64_t pts_us;
    uint32_t frame_index;
} lgs_index_entry_t;

typedef struct {
    FILE              *fp;
    lgs_file_header_t  hdr;
    lgs_index_entry_t *index;
    size_t             index_len;
    size_t             index_cap;
    uint32_t           video_frames_written;
    uint64_t           bytes_written;
} lgs_writer_t;

typedef struct {
    FILE              *fp;
    lgs_file_header_t  hdr;
    lgs_index_entry_t *index;
    size_t             index_len;
    uint64_t           file_size;
    bool               recovered_from_crash;
} lgs_reader_t;

/* IEEE 802.3 CRC32 (shared by `.lgs` chunks and `LTP-RS` datagram headers) */
uint32_t logos_crc32(const uint8_t *data, size_t len);

/* Container Writer API */
bool lgs_writer_open(lgs_writer_t *w, const char *path, const lgs_file_header_t *hdr);
bool lgs_writer_write_chunk(lgs_writer_t *w, uint32_t fourcc, uint32_t flags, uint64_t pts_us,
                            const uint8_t *payload, uint32_t payload_len);
bool lgs_writer_close(lgs_writer_t *w);
void lgs_writer_abort_simulate_crash(lgs_writer_t *w);

/* Container Reader API (handles clean files and torn crash-truncated files) */
bool lgs_reader_open(lgs_reader_t *r, const char *path);
bool lgs_reader_read_next(lgs_reader_t *r, uint32_t *out_fourcc, uint32_t *out_flags,
                          uint64_t *out_pts_us, uint8_t *dst, size_t dst_cap, uint32_t *out_len);
bool lgs_reader_seek_keyframe(lgs_reader_t *r, size_t keyframe_idx);
void lgs_reader_close(lgs_reader_t *r);

/* ============================================================================
 * LOGOS `.logos` (`LGOS`) Unified 24-Byte Outer Wrapper
 *   [0..3]   : Magic "LGOS"
 *   [4]      : uint8_t  version (1)
 *   [5]      : uint8_t  payload_type (logos_lgos_type_t)
 *   [6]      : uint8_t  orig_name_len (0..255)
 *   [7]      : uint8_t  flags (bit 0: has 8B metadata block after orig_name)
 *   [8..15]  : uint64_t orig_raw_size
 *   [16..19] : uint32_t payload_len
 *   [20..23] : uint32_t payload_crc32 (IEEE 802.3 CRC32 over payload)
 * ============================================================================ */

typedef enum {
    LOGOS_LGOS_VIDEO_LGS1  = 0,
    LOGOS_LGOS_STILL_RGB   = 1,
    LOGOS_LGOS_PLANE_2D    = 2,
    LOGOS_LGOS_BUFFER_1D   = 3,
    LOGOS_LGOS_AUDIO_PCM16 = 4
} logos_lgos_type_t;

typedef struct {
    uint8_t  payload_type;
    uint16_t width;        /* or audio sample_rate / 100 for PCM16 */
    uint16_t height;       /* or audio channels for PCM16 */
    uint8_t  pix_fmt;
    uint8_t  profile;
    uint64_t orig_raw_size;
    uint32_t payload_len;
    uint32_t payload_crc32;
    char     orig_name[256];
} logos_lgos_meta_t;

size_t logos_lgos_wrap(
    const logos_lgos_meta_t *meta,
    const uint8_t *payload, size_t payload_len,
    uint8_t *out, size_t out_cap
);

bool logos_lgos_unwrap(
    const uint8_t *in, size_t in_len,
    logos_lgos_meta_t *meta_out,
    const uint8_t **payload_ptr_out, size_t *payload_len_out
);

#ifdef __cplusplus
}
#endif

#endif /* LOGOS_CONTAINER_H */
