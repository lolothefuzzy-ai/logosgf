#ifndef LOGOS_TRANSPORT_H
#define LOGOS_TRANSPORT_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * LOGOS Transport API (`LTP` + `LTP-RS` GF(16) Cauchy Reed-Solomon FEC)
 *
 * Shares the 256 B `GF16_MUL`, 16 B `GF16_INV`, and 4 KB `GF16_BYTE_MUL` tables
 * directly from `src/core/gf_math` (zero duplicate static tables).
 *   - Cauchy matrix C[m][k] = (8 + k) * inv(m ^ (8 + k)) over GF(16)
 *   - Row m = 0 is all-1s (pure XOR fast path)
 *   - Recovers ANY M erased packets per (K + M) group at 0 RTT via MxM GF(16)
 *     Gaussian inversion.
 * ============================================================================ */

#define LTP_HDR_BYTES     28u
#define LTP_PKT_DATA_VID  0u
#define LTP_PKT_FEC_XOR   1u
#define LTP_PKT_DATA_AUD  2u

#define LTPRS_HDR_BYTES   28u
#define LTPRS_PKT_DATA    0u
#define LTPRS_PKT_PARITY  1u

typedef struct {
    uint32_t total_packets;
    uint32_t data_packets;
    uint32_t fec_packets;
    uint64_t wire_bytes;
} ltp_tx_stats_t;

typedef struct {
    uint32_t packets_rx;
    uint32_t packets_corrupt;
    uint32_t fec_recoveries;
    uint32_t unrecoverable_losses;
    bool     frame_complete;
} ltp_rx_stats_t;

typedef struct {
    uint32_t total_packets;
    uint32_t data_packets;
    uint32_t parity_packets;
    uint64_t wire_bytes;
} ltp_rs_tx_stats_t;

typedef struct {
    uint32_t packets_rx;
    uint32_t packets_corrupt;
    uint32_t packets_recovered;
    uint32_t unrecoverable_losses;
    bool     frame_complete;
} ltp_rs_rx_stats_t;

/* Lightweight 1-of-K XOR-FEC packetizer / reassembler */
size_t ltp_packetize_frame(
    uint32_t frame_id, uint64_t pts_us,
    const uint8_t *frame_data, size_t frame_len,
    uint16_t mtu_payload, uint16_t fec_group_k,
    uint8_t *pkt_stream_out, size_t out_cap,
    ltp_tx_stats_t *tx_stats
);

size_t ltp_reassemble_frame(
    const uint8_t *pkt_stream, size_t pkt_stream_len,
    uint16_t mtu_payload, uint16_t fec_group_k,
    uint8_t *frame_out, size_t frame_cap,
    ltp_rx_stats_t *rx_stats
);

/* Systematic GF(16) Cauchy Reed-Solomon RS(K + M, K) packetizer / reassembler */
void ltp_rs_init(void);

size_t ltp_rs_packetize_frame(
    uint32_t frame_id, uint64_t pts_us,
    const uint8_t *frame_data, size_t frame_len,
    uint16_t mtu_payload,
    uint8_t  rs_k, /* Data packets per group (1..8, typical 8) */
    uint8_t  rs_m, /* Parity packets per group (0..4, e.g. 1=XOR, 2=RS(10,8), 3=RS(11,8)) */
    uint8_t *pkt_stream_out, size_t out_cap,
    ltp_rs_tx_stats_t *tx_stats
);

size_t ltp_rs_reassemble_frame(
    const uint8_t *pkt_stream, size_t pkt_stream_len,
    uint16_t mtu_payload,
    uint8_t  rs_k, uint8_t rs_m,
    uint8_t *frame_out, size_t frame_cap,
    ltp_rs_rx_stats_t *rx_stats
);

#ifdef __cplusplus
}
#endif

#endif /* LOGOS_TRANSPORT_H */
