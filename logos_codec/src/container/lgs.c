#include "logos_container.h"
#include "logos_transport.h"
#include "../core/bitstream.h"
#include <stdlib.h>
#include <string.h>

static uint32_t CRC32_TAB[256];
static bool CRC32_INIT = false;

static void init_crc32(void) {
    if (CRC32_INIT) return;
    for (uint32_t i = 0; i < 256u; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        CRC32_TAB[i] = c;
    }
    CRC32_INIT = true;
}

uint32_t logos_crc32(const uint8_t *data, size_t len) {
    init_crc32();
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) c = CRC32_TAB[(c ^ data[i]) & 0xFFu] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

#define put_u16 logos_put_u16le
#define get_u16 logos_get_u16le
#define put_u32 logos_put_u32le
#define get_u32 logos_get_u32le
#define put_u64 logos_put_u64le
#define get_u64 logos_get_u64le

/* ============================================================================
 * PART 1: `.lgs` CRASH-SAFE CONTAINER WRITER & READER
 * ============================================================================ */

bool lgs_writer_open(lgs_writer_t *w, const char *path, const lgs_file_header_t *hdr) {
    memset(w, 0, sizeof(*w));
    w->fp = fopen(path, "wb");
    if (!w->fp) return false;
    w->hdr = *hdr;

    uint8_t buf[32];
    memset(buf, 0, sizeof(buf));
    buf[0] = 'L'; buf[1] = 'G'; buf[2] = 'S'; buf[3] = '1';
    put_u16(buf + 4, hdr->width);
    put_u16(buf + 6, hdr->height);
    buf[8]  = hdr->pix_fmt;
    buf[9]  = hdr->kernel_N;
    buf[10] = hdr->audio_channels;
    buf[11] = hdr->flags;
    put_u32(buf + 12, hdr->fps_num);
    put_u32(buf + 16, hdr->fps_den);
    put_u32(buf + 20, hdr->audio_rate);
    put_u32(buf + 24, logos_crc32(buf, 24));

    if (fwrite(buf, 1, 32, w->fp) != 32) { fclose(w->fp); w->fp = NULL; return false; }
    w->bytes_written = 32;
    return true;
}

bool lgs_writer_write_chunk(lgs_writer_t *w, uint32_t fourcc, uint32_t flags, uint64_t pts_us,
                            const uint8_t *payload, uint32_t payload_len) {
    if (!w->fp) return false;
    uint64_t chunk_off = w->bytes_written;

    if (fourcc == LGS_FOURCC_VIDF) {
        if (flags & LGS_FLAG_KEYFRAME) {
            if (w->index_len == w->index_cap) {
                w->index_cap = (w->index_cap == 0) ? 64u : (w->index_cap * 2u);
                w->index = (lgs_index_entry_t *)realloc(w->index, w->index_cap * sizeof(lgs_index_entry_t));
            }
            w->index[w->index_len].file_offset = chunk_off;
            w->index[w->index_len].pts_us      = pts_us;
            w->index[w->index_len].frame_index = w->video_frames_written;
            w->index_len++;
        }
        w->video_frames_written++;
    }

    uint8_t env[24];
    put_u32(env + 0, fourcc);
    put_u32(env + 4, flags);
    put_u64(env + 8, pts_us);
    put_u32(env + 16, payload_len);
    put_u32(env + 20, logos_crc32(payload, payload_len));

    if (fwrite(env, 1, 24, w->fp) != 24) return false;
    if (payload_len > 0 && fwrite(payload, 1, payload_len, w->fp) != payload_len) return false;
    w->bytes_written += 24u + (uint64_t)payload_len;
    return true;
}

bool lgs_writer_close(lgs_writer_t *w) {
    if (!w->fp) return false;
    /* Emit clean INDX chunk at EOF for instant scrubbing */
    size_t idx_bytes = 4u + w->index_len * 20u;
    uint8_t *ibuf = (uint8_t *)malloc(idx_bytes);
    put_u32(ibuf, (uint32_t)w->index_len);
    for (size_t i = 0; i < w->index_len; i++) {
        uint8_t *p = ibuf + 4u + i * 20u;
        put_u64(p + 0, w->index[i].file_offset);
        put_u64(p + 8, w->index[i].pts_us);
        put_u32(p + 16, w->index[i].frame_index);
    }
    bool ok = lgs_writer_write_chunk(w, LGS_FOURCC_INDX, 0u, 0ULL, ibuf, (uint32_t)idx_bytes);
    free(ibuf);
    fclose(w->fp); w->fp = NULL;
    free(w->index); w->index = NULL; w->index_len = w->index_cap = 0;
    return ok;
}

void lgs_writer_abort_simulate_crash(lgs_writer_t *w) {
    if (w->fp) { fflush(w->fp); fclose(w->fp); w->fp = NULL; }
    free(w->index); w->index = NULL; w->index_len = w->index_cap = 0;
}

bool lgs_reader_open(lgs_reader_t *r, const char *path) {
    memset(r, 0, sizeof(*r));
    r->fp = fopen(path, "rb");
    if (!r->fp) return false;

    fseek(r->fp, 0, SEEK_END);
    long fsz = ftell(r->fp);
    if (fsz < 32) { fclose(r->fp); r->fp = NULL; return false; }
    r->file_size = (uint64_t)fsz;
    fseek(r->fp, 0, SEEK_SET);

    uint8_t buf[32];
    if (fread(buf, 1, 32, r->fp) != 32) { fclose(r->fp); r->fp = NULL; return false; }
    if (buf[0]!='L'||buf[1]!='G'||buf[2]!='S'||buf[3]!='1') { fclose(r->fp); r->fp = NULL; return false; }
    if (get_u32(buf + 24) != logos_crc32(buf, 24)) { fclose(r->fp); r->fp = NULL; return false; }

    r->hdr.width          = get_u16(buf + 4);
    r->hdr.height         = get_u16(buf + 6);
    r->hdr.pix_fmt        = buf[8];
    r->hdr.kernel_N       = buf[9];
    r->hdr.audio_channels = buf[10];
    r->hdr.flags          = buf[11];
    r->hdr.fps_num        = get_u32(buf + 12);
    r->hdr.fps_den        = get_u32(buf + 16);
    r->hdr.audio_rate     = get_u32(buf + 20);

    /* Fast linear scan to load INDX chunk (or rebuild index on the fly if crashed!) */
    uint64_t pos = 32;
    size_t cap = 64;
    r->index = (lgs_index_entry_t *)malloc(cap * sizeof(lgs_index_entry_t));
    uint32_t vframes = 0;
    bool found_indx = false;

    while (pos + 24u <= r->file_size) {
        fseek(r->fp, (long)pos, SEEK_SET);
        uint8_t env[24];
        if (fread(env, 1, 24, r->fp) != 24) break;
        uint32_t fcc   = get_u32(env + 0);
        uint32_t flags = get_u32(env + 4);
        uint64_t pts   = get_u64(env + 8);
        uint32_t plen  = get_u32(env + 16);
        uint32_t crc   = get_u32(env + 20);
        if (pos + 24u + (uint64_t)plen > r->file_size) {
            r->recovered_from_crash = true;
            break; /* Truncated tail chunk after power loss -> stop cleanly! */
        }
        if (fcc == LGS_FOURCC_INDX) {
            uint8_t *ibuf = (uint8_t *)malloc(plen);
            if (fread(ibuf, 1, plen, r->fp) == plen && logos_crc32(ibuf, plen) == crc && plen >= 4) {
                uint32_t cnt = get_u32(ibuf);
                if (4u + (size_t)cnt * 20u <= plen) {
                    free(r->index);
                    r->index = (lgs_index_entry_t *)malloc(cnt * sizeof(lgs_index_entry_t));
                    r->index_len = cnt;
                    for (uint32_t i = 0; i < cnt; i++) {
                        const uint8_t *p = ibuf + 4u + (size_t)i * 20u;
                        r->index[i].file_offset = get_u64(p + 0);
                        r->index[i].pts_us      = get_u64(p + 8);
                        r->index[i].frame_index = get_u32(p + 16);
                    }
                    found_indx = true;
                }
            }
            free(ibuf);
            break;
        }
        if (fcc == LGS_FOURCC_VIDF) {
            if (flags & LGS_FLAG_KEYFRAME) {
                if (r->index_len == cap) { cap *= 2; r->index = (lgs_index_entry_t *)realloc(r->index, cap * sizeof(lgs_index_entry_t)); }
                r->index[r->index_len].file_offset = pos;
                r->index[r->index_len].pts_us      = pts;
                r->index[r->index_len].frame_index = vframes;
                r->index_len++;
            }
            vframes++;
        }
        pos += 24u + (uint64_t)plen;
    }
    if (!found_indx) r->recovered_from_crash = true;

    fseek(r->fp, 32, SEEK_SET);
    return true;
}

bool lgs_reader_read_next(lgs_reader_t *r, uint32_t *out_fourcc, uint32_t *out_flags,
                          uint64_t *out_pts_us, uint8_t *dst, size_t dst_cap, uint32_t *out_len) {
    if (!r->fp) return false;
    uint8_t env[24];
    if (fread(env, 1, 24, r->fp) != 24) return false;
    uint32_t fcc   = get_u32(env + 0);
    uint32_t flags = get_u32(env + 4);
    uint64_t pts   = get_u64(env + 8);
    uint32_t plen  = get_u32(env + 16);
    uint32_t crc   = get_u32(env + 20);
    if (fcc == LGS_FOURCC_INDX) return false; /* End of media chunks */
    if (plen > dst_cap) return false;
    if (plen > 0 && fread(dst, 1, plen, r->fp) != plen) return false;
    if (logos_crc32(dst, plen) != crc) return false;

    if (out_fourcc) *out_fourcc = fcc;
    if (out_flags)  *out_flags  = flags;
    if (out_pts_us) *out_pts_us = pts;
    if (out_len)    *out_len    = plen;
    return true;
}

bool lgs_reader_seek_keyframe(lgs_reader_t *r, size_t keyframe_idx) {
    if (!r->fp || keyframe_idx >= r->index_len) return false;
    return fseek(r->fp, (long)r->index[keyframe_idx].file_offset, SEEK_SET) == 0;
}

void lgs_reader_close(lgs_reader_t *r) {
    if (r->fp) { fclose(r->fp); r->fp = NULL; }
    free(r->index); r->index = NULL; r->index_len = 0;
}

/* ============================================================================
 * PART 2: `LTP` (LOGOS TRANSFER PROTOCOL) — MTU PACKETIZER + XOR-FEC RECOVERY
 * ============================================================================ */

size_t ltp_packetize_frame(
    uint32_t frame_id, uint64_t pts_us,
    const uint8_t *frame_data, size_t frame_len,
    uint16_t mtu_payload, uint16_t fec_group_k,
    uint8_t *pkt_stream_out, size_t out_cap,
    ltp_tx_stats_t *tx_stats
) {
    if (mtu_payload < 64 || mtu_payload > 8192 || frame_len == 0) return 0;
    uint16_t total_frags = (uint16_t)((frame_len + mtu_payload - 1u) / mtu_payload);
    size_t pos = 0;
    uint32_t data_pkts = 0, fec_pkts = 0;

    uint8_t *xor_buf = (fec_group_k > 0) ? (uint8_t *)calloc(mtu_payload, 1) : NULL;
    uint16_t xor_len_acc = 0;
    uint16_t in_group = 0;
    uint16_t group_id = 0;

    for (uint16_t fi = 0; fi < total_frags; fi++) {
        size_t f_off = (size_t)fi * mtu_payload;
        uint16_t plen = (uint16_t)((frame_len - f_off >= mtu_payload) ? mtu_payload : (frame_len - f_off));
        uint16_t pkt_len = (uint16_t)(LTP_HDR_BYTES + plen);
        if (pos + 2u + pkt_len > out_cap) { free(xor_buf); return 0; }

        put_u16(pkt_stream_out + pos, pkt_len); pos += 2;
        uint8_t *pkt = pkt_stream_out + pos;
        pkt[0] = 'L'; pkt[1] = 'T'; pkt[2] = 1u; pkt[3] = LTP_PKT_DATA_VID;
        put_u32(pkt + 4, frame_id);
        put_u16(pkt + 8, group_id);
        put_u16(pkt + 10, fi);
        put_u16(pkt + 12, total_frags);
        put_u16(pkt + 14, plen);
        put_u64(pkt + 16, pts_us);
        memcpy(pkt + LTP_HDR_BYTES, frame_data + f_off, plen);
        /* CRC over header[0..23] + payload */
        uint32_t c1 = logos_crc32(pkt, 24);
        /* Combine cleanly by computing CRC over a compact temp or chaining; compute exact CRC over [0..23] then payload */
        put_u32(pkt + 24, 0u);
        put_u32(pkt + 24, logos_crc32(pkt, pkt_len));
        (void)c1;
        pos += pkt_len;
        data_pkts++;

        if (fec_group_k > 0) {
            for (uint16_t b = 0; b < plen; b++) xor_buf[b] ^= frame_data[f_off + b];
            xor_len_acc ^= plen;
            in_group++;
            if (in_group == fec_group_k || fi + 1u == total_frags) {
                /* Emit 1 XOR-FEC parity packet (payload = [2B xor_len_acc] + [mtu_payload XOR bytes]) */
                uint16_t fec_plen = (uint16_t)(2u + mtu_payload);
                uint16_t fpkt_len = (uint16_t)(LTP_HDR_BYTES + fec_plen);
                if (pos + 2u + fpkt_len > out_cap) { free(xor_buf); return 0; }
                put_u16(pkt_stream_out + pos, fpkt_len); pos += 2;
                uint8_t *fp = pkt_stream_out + pos;
                fp[0] = 'L'; fp[1] = 'T'; fp[2] = 1u; fp[3] = LTP_PKT_FEC_XOR;
                put_u32(fp + 4, frame_id);
                put_u16(fp + 8, group_id);
                put_u16(fp + 10, in_group); /* actual K in this group */
                put_u16(fp + 12, total_frags);
                put_u16(fp + 14, fec_plen);
                put_u64(fp + 16, pts_us);
                put_u16(fp + LTP_HDR_BYTES, xor_len_acc);
                memcpy(fp + LTP_HDR_BYTES + 2u, xor_buf, mtu_payload);
                put_u32(fp + 24, 0u);
                put_u32(fp + 24, logos_crc32(fp, fpkt_len));
                pos += fpkt_len;
                fec_pkts++;

                memset(xor_buf, 0, mtu_payload);
                xor_len_acc = 0;
                in_group = 0;
                group_id++;
            }
        }
    }

    free(xor_buf);
    if (tx_stats) {
        tx_stats->total_packets = data_pkts + fec_pkts;
        tx_stats->data_packets  = data_pkts;
        tx_stats->fec_packets   = fec_pkts;
        tx_stats->wire_bytes    = pos - (size_t)(data_pkts + fec_pkts) * 2u; /* exclude length-framing wrapper */
    }
    return pos;
}

size_t ltp_reassemble_frame(
    const uint8_t *pkt_stream, size_t pkt_stream_len,
    uint16_t mtu_payload, uint16_t fec_group_k,
    uint8_t *frame_out, size_t frame_cap,
    ltp_rx_stats_t *rx_stats
) {
    if (rx_stats) memset(rx_stats, 0, sizeof(*rx_stats));
    uint16_t total_frags = 0;
    size_t pos = 0;

    /* Pass 1: discover total_frags from first valid packet */
    while (pos + 2u <= pkt_stream_len) {
        uint16_t pkt_len = get_u16(pkt_stream + pos); pos += 2;
        if (pos + pkt_len > pkt_stream_len) break;
        const uint8_t *pkt = pkt_stream + pos; pos += pkt_len;
        if (pkt_len >= LTP_HDR_BYTES && pkt[0] == 'L' && pkt[1] == 'T') {
            total_frags = get_u16(pkt + 12);
            break;
        }
    }
    if (total_frags == 0 || (size_t)total_frags * mtu_payload > frame_cap + mtu_payload) return 0;

    uint8_t  *present  = (uint8_t *)calloc(total_frags, 1);
    uint16_t *frag_len = (uint16_t *)calloc(total_frags, sizeof(uint16_t));
    uint16_t  max_grp  = (fec_group_k > 0) ? (uint16_t)((total_frags + fec_group_k - 1u) / fec_group_k) : 1u;
    uint8_t  *fec_has  = (uint8_t *)calloc(max_grp, 1);
    uint16_t *fec_xlen = (uint16_t *)calloc(max_grp, sizeof(uint16_t));
    uint8_t  *fec_data = (uint8_t *)calloc((size_t)max_grp * mtu_payload, 1);
    uint8_t  *crc_tmp  = (uint8_t *)malloc(LTP_HDR_BYTES + mtu_payload + 16u);

    uint32_t rx_ok = 0, rx_bad = 0;
    pos = 0;
    while (pos + 2u <= pkt_stream_len) {
        uint16_t pkt_len = get_u16(pkt_stream + pos); pos += 2;
        if (pos + pkt_len > pkt_stream_len) break;
        const uint8_t *pkt = pkt_stream + pos; pos += pkt_len;
        if (pkt_len < LTP_HDR_BYTES || pkt[0] != 'L' || pkt[1] != 'T') { rx_bad++; continue; }

        uint32_t expect_crc = get_u32(pkt + 24);
        memcpy(crc_tmp, pkt, pkt_len);
        put_u32(crc_tmp + 24, 0u);
        if (logos_crc32(crc_tmp, pkt_len) != expect_crc) { rx_bad++; continue; }

        rx_ok++;
        uint8_t  ptype = pkt[3];
        uint16_t gid   = get_u16(pkt + 8);
        uint16_t fidx  = get_u16(pkt + 10);
        uint16_t plen  = get_u16(pkt + 14);

        if (ptype == LTP_PKT_DATA_VID && fidx < total_frags && plen <= mtu_payload) {
            size_t off = (size_t)fidx * mtu_payload;
            if (off + plen <= frame_cap) {
                memcpy(frame_out + off, pkt + LTP_HDR_BYTES, plen);
                present[fidx] = 1u;
                frag_len[fidx] = plen;
            }
        } else if (ptype == LTP_PKT_FEC_XOR && fec_group_k > 0 && gid < max_grp && plen == (uint16_t)(2u + mtu_payload)) {
            fec_has[gid]  = 1u;
            fec_xlen[gid] = get_u16(pkt + LTP_HDR_BYTES);
            memcpy(fec_data + (size_t)gid * mtu_payload, pkt + LTP_HDR_BYTES + 2u, mtu_payload);
        }
    }

    /* Pass 2: XOR-FEC Recovery for any group with exactly 1 missing data packet! */
    uint32_t fec_rec = 0, unrec = 0;
    if (fec_group_k > 0) {
        for (uint16_t g = 0; g < max_grp; g++) {
            uint16_t f0 = (uint16_t)(g * fec_group_k);
            uint16_t f1 = (uint16_t)((f0 + fec_group_k < total_frags) ? (f0 + fec_group_k) : total_frags);
            int miss_cnt = 0;
            uint16_t miss_idx = 0;
            for (uint16_t f = f0; f < f1; f++) {
                if (!present[f]) { miss_cnt++; miss_idx = f; }
            }
            if (miss_cnt == 1 && fec_has[g]) {
                uint8_t *rec = fec_data + (size_t)g * mtu_payload;
                uint16_t rlen = fec_xlen[g];
                for (uint16_t f = f0; f < f1; f++) {
                    if (f == miss_idx) continue;
                    const uint8_t *fp = frame_out + (size_t)f * mtu_payload;
                    uint16_t fl = frag_len[f];
                    for (uint16_t b = 0; b < fl; b++) rec[b] ^= fp[b];
                    rlen ^= fl;
                }
                size_t off = (size_t)miss_idx * mtu_payload;
                if (rlen <= mtu_payload && off + rlen <= frame_cap) {
                    memcpy(frame_out + off, rec, rlen);
                    present[miss_idx] = 1u;
                    frag_len[miss_idx] = rlen;
                    fec_rec++;
                } else {
                    unrec++;
                }
            } else if (miss_cnt > 0) {
                unrec += (uint32_t)miss_cnt;
            }
        }
    } else {
        for (uint16_t f = 0; f < total_frags; f++) if (!present[f]) unrec++;
    }

    bool complete = (unrec == 0);
    size_t total_frame_bytes = 0;
    if (complete) {
        for (uint16_t f = 0; f < total_frags; f++) total_frame_bytes += frag_len[f];
    }

    if (rx_stats) {
        rx_stats->packets_rx           = rx_ok;
        rx_stats->packets_corrupt      = rx_bad;
        rx_stats->fec_recoveries       = fec_rec;
        rx_stats->unrecoverable_losses = unrec;
        rx_stats->frame_complete       = complete;
    }
    free(present); free(frag_len); free(fec_has); free(fec_xlen); free(fec_data); free(crc_tmp);
    return complete ? total_frame_bytes : 0u;
}

/* ============================================================================
 * PART 3: `.logos` (`LGOS`) UNIFIED 24-BYTE OUTER ENVELOPE
 * ============================================================================ */

size_t logos_lgos_wrap(
    const logos_lgos_meta_t *meta,
    const uint8_t *payload, size_t payload_len,
    uint8_t *out, size_t out_cap
) {
    if (!meta || !payload || !out || payload_len == 0) return 0;
    size_t nlen = strlen(meta->orig_name);
    if (nlen > 255u) nlen = 255u;
    bool has_dims = (meta->width > 0 || meta->height > 0 || meta->pix_fmt > 0 || meta->profile > 0);
    size_t mlen = has_dims ? 8u : 0u;
    size_t need = 24u + nlen + mlen + payload_len;
    if (need > out_cap || payload_len > 0xFFFFFFFFu) return 0;

    out[0] = 'L'; out[1] = 'G'; out[2] = 'O'; out[3] = 'S';
    out[4] = 1u;
    out[5] = meta->payload_type;
    out[6] = (uint8_t)nlen;
    out[7] = has_dims ? 1u : 0u;
    put_u64(out + 8, meta->orig_raw_size);
    put_u32(out + 16, (uint32_t)payload_len);
    put_u32(out + 20, logos_crc32(payload, payload_len));

    size_t pos = 24u;
    if (nlen > 0u) {
        memcpy(out + pos, meta->orig_name, nlen);
        pos += nlen;
    }
    if (has_dims) {
        put_u16(out + pos + 0, meta->width);
        put_u16(out + pos + 2, meta->height);
        out[pos + 4] = meta->pix_fmt;
        out[pos + 5] = meta->profile;
        put_u16(out + pos + 6, 0u);
        pos += 8u;
    }
    memcpy(out + pos, payload, payload_len);
    return pos + payload_len;
}

bool logos_lgos_unwrap(
    const uint8_t *in, size_t in_len,
    logos_lgos_meta_t *meta_out,
    const uint8_t **payload_ptr_out, size_t *payload_len_out
) {
    if (!in || in_len < 24u) return false;
    if (in[0] != 'L' || in[1] != 'G' || in[2] != 'O' || in[3] != 'S') return false;
    if (in[4] != 1u) return false;

    uint8_t ptype    = in[5];
    uint8_t nlen     = in[6];
    uint8_t flags    = in[7];
    uint64_t rsize   = get_u64(in + 8);
    uint32_t plen    = get_u32(in + 16);
    uint32_t pcrc    = get_u32(in + 20);
    size_t mlen      = (flags & 1u) ? 8u : 0u;
    size_t hdr_total = 24u + (size_t)nlen + mlen;

    if (hdr_total > in_len || (size_t)plen > in_len - hdr_total) return false;
    const uint8_t *payload = in + hdr_total;
    if (logos_crc32(payload, plen) != pcrc) return false;

    if (meta_out) {
        memset(meta_out, 0, sizeof(*meta_out));
        meta_out->payload_type  = ptype;
        meta_out->orig_raw_size = rsize;
        meta_out->payload_len   = plen;
        meta_out->payload_crc32 = pcrc;
        if (nlen > 0u) {
            memcpy(meta_out->orig_name, in + 24u, nlen);
            meta_out->orig_name[nlen] = '\0';
        }
        if (mlen == 8u) {
            const uint8_t *mp = in + 24u + nlen;
            meta_out->width   = get_u16(mp + 0);
            meta_out->height  = get_u16(mp + 2);
            meta_out->pix_fmt = mp[4];
            meta_out->profile = mp[5];
        }
    }
    if (payload_ptr_out) *payload_ptr_out = payload;
    if (payload_len_out) *payload_len_out = plen;
    return true;
}
