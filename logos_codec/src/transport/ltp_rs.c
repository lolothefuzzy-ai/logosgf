#include "logos_transport.h"
#include "logos_container.h"
#include "../core/bitstream.h"
#include "../core/gf_math.h"
#include "../core/logos_simd.h"
#include <stdlib.h>
#include <string.h>

void ltp_rs_init(void) {
    logos_gf_init();
}

/* Systematic Cauchy entry: row m (0..7), col k (0..7) -> (8 + k) * inv(m ^ (8 + k)) in GF(16).
 * Row 0 is all-1s (pure XOR fast path), and every submatrix is MDS invertible. */
static inline uint8_t cauchy_coeff(int m, int k) {
    uint8_t yk = (uint8_t)(8 + k);
    return LOGOS_GF16_MUL[yk][LOGOS_GF16_INV[(uint8_t)(m ^ yk)]];
}

size_t ltp_rs_packetize_frame(
    uint32_t frame_id, uint64_t pts_us,
    const uint8_t *frame_data, size_t frame_len,
    uint16_t mtu_payload, uint8_t rs_k, uint8_t rs_m,
    uint8_t *pkt_stream_out, size_t out_cap,
    ltp_rs_tx_stats_t *tx_stats
) {
    logos_gf_init();
    if (mtu_payload < 64 || mtu_payload > 8192 || frame_len == 0 || rs_k < 1 || rs_k > 8 || rs_m > 4) return 0;

    uint16_t total_frags = (uint16_t)((frame_len + mtu_payload - 1u) / mtu_payload);
    size_t pos = 0;
    uint32_t data_pkts = 0, parity_pkts = 0;

    size_t p_sz = 2u + (size_t)mtu_payload;
    uint8_t *par_buf = (rs_m > 0) ? (uint8_t *)calloc((size_t)rs_m * p_sz, 1) : NULL;
    uint8_t *tmp_row = (rs_m > 0) ? (uint8_t *)malloc(p_sz) : NULL;

    uint8_t in_grp = 0;
    uint16_t gid = 0;

    for (uint16_t fi = 0; fi < total_frags; fi++) {
        size_t f_off = (size_t)fi * mtu_payload;
        uint16_t plen = (uint16_t)((frame_len - f_off >= mtu_payload) ? mtu_payload : (frame_len - f_off));
        uint16_t pkt_len = (uint16_t)(LTPRS_HDR_BYTES + plen);
        if (pos + 2u + pkt_len > out_cap) { free(par_buf); free(tmp_row); return 0; }

        logos_put_u16le(pkt_stream_out + pos, pkt_len); pos += 2;
        uint8_t *pkt = pkt_stream_out + pos;
        pkt[0] = 'L'; pkt[1] = 'T'; pkt[2] = 2u; pkt[3] = LTPRS_PKT_DATA;
        logos_put_u32le(pkt + 4, frame_id);
        logos_put_u16le(pkt + 8, gid);
        logos_put_u16le(pkt + 10, fi);
        logos_put_u16le(pkt + 12, total_frags);
        logos_put_u16le(pkt + 14, plen);
        logos_put_u64le(pkt + 16, pts_us);
        memcpy(pkt + LTPRS_HDR_BYTES, frame_data + f_off, plen);
        logos_put_u32le(pkt + 24, 0u);
        logos_put_u32le(pkt + 24, logos_crc32(pkt, pkt_len));
        pos += pkt_len;
        data_pkts++;

        if (rs_m > 0) {
            logos_put_u16le(tmp_row, plen);
            memcpy(tmp_row + 2u, frame_data + f_off, plen);
            if (plen < mtu_payload) memset(tmp_row + 2u + plen, 0, (size_t)(mtu_payload - plen));

            for (int m = 0; m < rs_m; m++) {
                uint8_t coeff = cauchy_coeff(m, in_grp);
                logos_simd_gf16_fec_muladd(par_buf + (size_t)m * p_sz, tmp_row, coeff, p_sz);
            }
            in_grp++;

            if (in_grp == rs_k || fi + 1u == total_frags) {
                for (int m = 0; m < rs_m; m++) {
                    uint16_t fpkt_len = (uint16_t)(LTPRS_HDR_BYTES + p_sz);
                    if (pos + 2u + fpkt_len > out_cap) { free(par_buf); free(tmp_row); return 0; }
                    logos_put_u16le(pkt_stream_out + pos, fpkt_len); pos += 2;
                    uint8_t *fp = pkt_stream_out + pos;
                    fp[0] = 'L'; fp[1] = 'T'; fp[2] = 2u; fp[3] = LTPRS_PKT_PARITY;
                    logos_put_u32le(fp + 4, frame_id);
                    logos_put_u16le(fp + 8, gid);
                    logos_put_u16le(fp + 10, (uint16_t)m);
                    logos_put_u16le(fp + 12, total_frags);
                    logos_put_u16le(fp + 14, (uint16_t)p_sz);
                    logos_put_u64le(fp + 16, pts_us);
                    memcpy(fp + LTPRS_HDR_BYTES, par_buf + (size_t)m * p_sz, p_sz);
                    logos_put_u32le(fp + 24, 0u);
                    logos_put_u32le(fp + 24, logos_crc32(fp, fpkt_len));
                    pos += fpkt_len;
                    parity_pkts++;
                }
                memset(par_buf, 0, (size_t)rs_m * p_sz);
                in_grp = 0;
                gid++;
            }
        }
    }

    free(par_buf); free(tmp_row);
    if (tx_stats) {
        tx_stats->total_packets  = data_pkts + parity_pkts;
        tx_stats->data_packets   = data_pkts;
        tx_stats->parity_packets = parity_pkts;
        tx_stats->wire_bytes     = pos - (size_t)(data_pkts + parity_pkts) * 2u;
    }
    return pos;
}

size_t ltp_rs_reassemble_frame(
    const uint8_t *pkt_stream, size_t pkt_stream_len,
    uint16_t mtu_payload, uint8_t rs_k, uint8_t rs_m,
    uint8_t *frame_out, size_t frame_cap,
    ltp_rs_rx_stats_t *rx_stats
) {
    logos_gf_init();
    if (rx_stats) memset(rx_stats, 0, sizeof(*rx_stats));
    if (rs_k < 1 || rs_k > 8 || rs_m > 4) return 0;

    uint16_t total_frags = 0;
    size_t pos = 0;
    while (pos + 2u <= pkt_stream_len) {
        uint16_t pkt_len = logos_get_u16le(pkt_stream + pos); pos += 2;
        if (pos + pkt_len > pkt_stream_len) break;
        const uint8_t *pkt = pkt_stream + pos; pos += pkt_len;
        if (pkt_len >= LTPRS_HDR_BYTES && pkt[0] == 'L' && pkt[1] == 'T' && pkt[2] == 2u) {
            total_frags = logos_get_u16le(pkt + 12); break;
        }
    }
    if (total_frags == 0 || (size_t)total_frags * mtu_payload > frame_cap + mtu_payload) return 0;

    size_t p_sz = 2u + (size_t)mtu_payload;
    uint16_t n_grps = (uint16_t)((total_frags + rs_k - 1u) / rs_k);

    uint8_t  *present  = (uint8_t *)calloc(total_frags, 1);
    uint16_t *frag_len = (uint16_t *)calloc(total_frags, sizeof(uint16_t));
    uint8_t  *par_has  = (rs_m > 0) ? (uint8_t *)calloc((size_t)n_grps * rs_m, 1) : NULL;
    uint8_t  *par_data = (rs_m > 0) ? (uint8_t *)calloc((size_t)n_grps * rs_m * p_sz, 1) : NULL;
    uint8_t  *crc_tmp  = (uint8_t *)malloc(LTPRS_HDR_BYTES + p_sz + 16u);

    uint32_t rx_ok = 0, rx_bad = 0;
    pos = 0;
    while (pos + 2u <= pkt_stream_len) {
        uint16_t pkt_len = logos_get_u16le(pkt_stream + pos); pos += 2;
        if (pos + pkt_len > pkt_stream_len) break;
        const uint8_t *pkt = pkt_stream + pos; pos += pkt_len;
        if (pkt_len < LTPRS_HDR_BYTES || pkt[0] != 'L' || pkt[1] != 'T' || pkt[2] != 2u) { rx_bad++; continue; }

        uint32_t exp_crc = logos_get_u32le(pkt + 24);
        memcpy(crc_tmp, pkt, pkt_len);
        logos_put_u32le(crc_tmp + 24, 0u);
        if (logos_crc32(crc_tmp, pkt_len) != exp_crc) { rx_bad++; continue; }

        rx_ok++;
        uint8_t  ptype = pkt[3];
        uint16_t gid   = logos_get_u16le(pkt + 8);
        uint16_t fidx  = logos_get_u16le(pkt + 10);
        uint16_t plen  = logos_get_u16le(pkt + 14);

        if (ptype == LTPRS_PKT_DATA && fidx < total_frags && plen <= mtu_payload) {
            size_t off = (size_t)fidx * mtu_payload;
            if (off + plen <= frame_cap) {
                memcpy(frame_out + off, pkt + LTPRS_HDR_BYTES, plen);
                present[fidx] = 1u; frag_len[fidx] = plen;
            }
        } else if (ptype == LTPRS_PKT_PARITY && rs_m > 0 && gid < n_grps && fidx < rs_m && plen == (uint16_t)p_sz) {
            size_t slot = (size_t)gid * rs_m + fidx;
            par_has[slot] = 1u;
            memcpy(par_data + slot * p_sz, pkt + LTPRS_HDR_BYTES, p_sz);
        }
    }

    uint32_t rec_cnt = 0, unrec = 0;
    uint8_t *src_vec = (rs_m > 0) ? (uint8_t *)malloc(p_sz) : NULL;
    uint8_t *rhs     = (rs_m > 0) ? (uint8_t *)malloc((size_t)rs_m * p_sz) : NULL;
    uint8_t *rec_out = (rs_m > 0) ? (uint8_t *)malloc(p_sz) : NULL;

    for (uint16_t g = 0; g < n_grps; g++) {
        uint16_t f0 = (uint16_t)(g * rs_k);
        uint16_t k_act = (uint16_t)((f0 + rs_k <= total_frags) ? rs_k : (total_frags - f0));

        int miss_cols[8], n_miss = 0;
        for (int c = 0; c < k_act; c++) if (!present[f0 + c]) miss_cols[n_miss++] = c;
        if (n_miss == 0) continue;

        int avail_par[4], n_par = 0;
        for (int m = 0; m < rs_m; m++) if (par_has[(size_t)g * rs_m + m]) avail_par[n_par++] = m;
        if (n_par < n_miss) { unrec += (uint32_t)n_miss; continue; }

        uint8_t M[64], Minv[64];
        for (int r = 0; r < n_miss; r++) {
            int pm = avail_par[r];
            memcpy(rhs + (size_t)r * p_sz, par_data + ((size_t)g * rs_m + pm) * p_sz, p_sz);
            for (int c = 0; c < k_act; c++) {
                if (!present[f0 + c]) continue;
                uint16_t fl = frag_len[f0 + c];
                logos_put_u16le(src_vec, fl);
                memcpy(src_vec + 2u, frame_out + (size_t)(f0 + c) * mtu_payload, fl);
                if (fl < mtu_payload) memset(src_vec + 2u + fl, 0, (size_t)(mtu_payload - fl));
                logos_simd_gf16_fec_muladd(rhs + (size_t)r * p_sz, src_vec, cauchy_coeff(pm, c), p_sz);
            }
            for (int j = 0; j < n_miss; j++) {
                M[r * n_miss + j] = cauchy_coeff(pm, miss_cols[j]);
            }
        }

        if (!logos_gf16_invert_matrix(M, Minv, n_miss)) { unrec += (uint32_t)n_miss; continue; }

        for (int j = 0; j < n_miss; j++) {
            memset(rec_out, 0, p_sz);
            for (int r = 0; r < n_miss; r++) {
                logos_simd_gf16_fec_muladd(rec_out, rhs + (size_t)r * p_sz, Minv[j * n_miss + r], p_sz);
            }
            uint16_t rlen = logos_get_u16le(rec_out);
            uint16_t fidx = (uint16_t)(f0 + miss_cols[j]);
            size_t off = (size_t)fidx * mtu_payload;
            if (rlen <= mtu_payload && off + rlen <= frame_cap) {
                memcpy(frame_out + off, rec_out + 2u, rlen);
                present[fidx] = 1u; frag_len[fidx] = rlen;
                rec_cnt++;
            } else {
                unrec++;
            }
        }
    }

    bool complete = (unrec == 0);
    size_t total_bytes = 0;
    if (complete) for (uint16_t f = 0; f < total_frags; f++) total_bytes += frag_len[f];

    if (rx_stats) {
        rx_stats->packets_rx           = rx_ok;
        rx_stats->packets_corrupt      = rx_bad;
        rx_stats->packets_recovered    = rec_cnt;
        rx_stats->unrecoverable_losses = unrec;
        rx_stats->frame_complete       = complete;
    }
    free(present); free(frag_len); free(par_has); free(par_data); free(crc_tmp);
    free(src_vec); free(rhs); free(rec_out);
    return complete ? total_bytes : 0u;
}
