#include "logos_codec.h"
#include "logos_container.h"
#include "logos_transport.h"
#include "../src/core/bitstream.h"
#include "../src/core/gf_math.h"
#include "../src/core/predictors.h"
#include "../src/core/tile_fold.h"
#include "../src/core/logos_simd.h"
#include "../src/core/diff_fold.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, "[FAIL] %s (line %d)\n", (msg), __LINE__); \
        return 1; \
    } \
} while (0)

static int test_bitstream(void) {
    uint8_t buf[4096];
    logos_bw_t bw;
    logos_bw_init(&bw, buf, sizeof(buf));

    /* Variable-width puts + full Rice-k sweep across all k=0..7 and sym=0..255 */
    for (int w = 1; w <= 24; w++) {
        logos_bw_put(&bw, (uint32_t)((1u << w) - 1u) ^ 0x55AA55u, w);
    }
    for (int k = 0; k <= 7; k++) {
        for (int s = 0; s < 256; s++) {
            logos_bw_put_rice(&bw, (uint8_t)s, k);
        }
    }
    size_t len = logos_bw_flush(&bw);
    CHECK(!bw.overflow && len > 0 && len < sizeof(buf), "bw_flush clean");

    logos_br_t br;
    logos_br_init(&br, buf, len);
    for (int w = 1; w <= 24; w++) {
        uint32_t exp = ((1u << w) - 1u) & ((1u << w) - 1u) & (((1u << w) - 1u) ^ 0x55AA55u);
        uint32_t got = logos_br_get(&br, w);
        CHECK(got == exp, "br_get exact match");
    }
    for (int k = 0; k <= 7; k++) {
        for (int s = 0; s < 256; s++) {
            uint8_t got = logos_br_get_rice(&br, k);
            CHECK(got == (uint8_t)s, "br_get_rice exact match");
        }
    }
    CHECK(!br.underflow, "no underflow on valid stream");

    /* Truncation bounds check: reading past 2-byte truncated buffer must flag underflow safely */
    logos_br_init(&br, buf, 2u);
    (void)logos_br_get(&br, 24);
    CHECK(br.underflow, "underflow flagged on truncated stream");
    return 0;
}

static int test_gf_and_swar(void) {
    logos_gf_init();

    /* 1. GF(8) inverses & fused parity check */
    for (uint8_t a = 1; a < 8; a++) {
        CHECK(LOGOS_GF8_MUL[a][LOGOS_GF8_INV[a]] == 1u, "GF(8) inverse");
        for (uint8_t b = 0; b < 8; b++) {
            uint8_t p = LOGOS_GF8_MUL[a][b];
            CHECK(LOGOS_GF8_PAR_OUT[a][b] == (uint8_t)((p << 1) | logos_parity3(p)), "GF8_PAR_OUT exact");
        }
    }

    /* 2. GF(16) exact expected inverse table over x^4 + x + 1 */
    static const uint8_t EXP_INV16[16] = {0, 1, 9, 14, 13, 11, 7, 6, 15, 2, 12, 5, 10, 4, 3, 8};
    for (int a = 0; a < 16; a++) {
        CHECK(LOGOS_GF16_INV[a] == EXP_INV16[a], "GF(16) canonical inverse table");
        if (a > 0) CHECK(LOGOS_GF16_MUL[a][LOGOS_GF16_INV[a]] == 1u, "GF(16) a * inv[a] == 1");
    }

    /* 3. Exhaustive 65,536-pair check of 0B SWAR 8x8 GF(2) outer-AND & outer-XOR */
    for (int rm = 0; rm < 256; rm++) {
        for (int cm = 0; cm < 256; cm++) {
            uint64_t got_m = logos_gf2_outer8x8_mul((uint8_t)rm, (uint8_t)cm);
            uint64_t got_x = logos_gf2_outer8x8_xor((uint8_t)rm, (uint8_t)cm);
            uint64_t exp_m = 0, exp_x = 0;
            for (int r = 0; r < 8; r++) {
                uint8_t row_bit = (uint8_t)((rm >> r) & 1);
                uint8_t bm = row_bit ? (uint8_t)cm : 0u;
                uint8_t bx = (uint8_t)((row_bit ? 0xFFu : 0x00u) ^ (uint8_t)cm);
                exp_m |= ((uint64_t)bm) << (r * 8);
                exp_x |= ((uint64_t)bx) << (r * 8);
            }
            CHECK(got_m == exp_m, "SWAR GF(2) 8x8 outer-MUL");
            CHECK(got_x == exp_x, "SWAR GF(2) 8x8 outer-XOR");
        }
    }

    /* 4. Bit-sliced 32-cell SWAR GF(4) multiply vs scalar truth table */
    uint32_t a_hi = 0, a_lo = 0, b_hi = 0, b_lo = 0;
    for (int i = 0; i < 32; i++) {
        uint8_t va = (uint8_t)((i >> 2) & 3);
        uint8_t vb = (uint8_t)(i & 3);
        if (va & 2u) a_hi |= (1u << i);
        if (va & 1u) a_lo |= (1u << i);
        if (vb & 2u) b_hi |= (1u << i);
        if (vb & 1u) b_lo |= (1u << i);
    }
    uint32_t o_hi = 0, o_lo = 0;
    logos_gf4_swar_mul32(a_hi, a_lo, b_hi, b_lo, &o_hi, &o_lo);
    for (int i = 0; i < 32; i++) {
        uint8_t va = (uint8_t)((i >> 2) & 3);
        uint8_t vb = (uint8_t)(i & 3);
        uint8_t got = (uint8_t)((((o_hi >> i) & 1u) << 1) | ((o_lo >> i) & 1u));
        CHECK(got == logos_gf4_mul_scalar(va, vb), "SWAR GF(4) 32-cell multiply");
    }

    /* 5. Persistence cross-product: 00 x 10 == 1100 (0xC) and 8-coset convergence */
    CHECK(logos_persist_cross(0u, 2u) == 0x0Cu, "Persist cross 00 x 10 == 1100");
    uint16_t mask16 = 0;
    for (uint8_t s = 0; s < 4; s++)
        for (uint8_t e = 0; e < 4; e++)
            mask16 |= (uint16_t)(1u << logos_persist_cross(s, e));
    CHECK(mask16 == 0x9669u, "Persist8 exact 8-state coset {0,3,5,6,9,A,C,F}");
    return 0;
}

static int test_predictors(void) {
    for (int x = 0; x < 256; x++) {
        CHECK(logos_zz8_dec(logos_zz8_enc((uint8_t)x)) == (uint8_t)x, "ZigZag bijection");
    }
    for (uint8_t ct = 0; ct < 4; ct++) {
        for (int i = 0; i < 1024; i++) {
            uint8_t r = (uint8_t)(i * 37 + 11), g = (uint8_t)(i * 73 + 5), b = (uint8_t)(i * 19 + 201);
            uint8_t c0, c1, c2, rr, gg, bb;
            logos_ct_fwd(ct, r, g, b, &c0, &c1, &c2);
            logos_ct_inv(ct, c0, c1, c2, &rr, &gg, &bb);
            CHECK(r == rr && g == gg && b == bb, "2-bit Best-CT roundtrip");
        }
    }
    uint8_t tile[256], res[256], dec[256];
    for (int i = 0; i < 256; i++) tile[i] = (uint8_t)((i * 13) ^ (i >> 3));
    logos_med_encode_tile(tile, res, 16);
    logos_med_decode_tile(res, dec, 16);
    CHECK(memcmp(tile, dec, 256) == 0, "16x16 MED tile roundtrip");

    /* Gray-code scalar & 64-bit SWAR bijection + GF_RAW power-of-2 boundary rescue */
    for (int x = 0; x < 256; x++) {
        CHECK(logos_gray8_dec(logos_gray8_enc((uint8_t)x)) == (uint8_t)x, "Gray8 scalar bijection");
    }
    uint64_t gw = 0x017F80FE10203F40ULL;
    CHECK(logos_gray8_swar64_dec(logos_gray8_swar64_enc(gw)) == gw, "Gray8 64-bit SWAR bijection");

    /* Tile crossing 127->128 boundary with +-1 jitter: Gray collapses top 6 bitplanes! */
    uint8_t grad_t[256], gbuf_b[416], gbuf_g[416], gdec[256];
    for (int r = 0; r < 16; r++) {
        for (int c = 0; c < 16; c++) {
            grad_t[r * 16 + c] = (uint8_t)(126 + ((r + c) & 3)); /* spans 126, 127, 128, 129! */
        }
    }
    size_t lb = logos_enc_quad_gf_tile16_ex(grad_t, false, gbuf_b);
    size_t lg = logos_enc_quad_gf_tile16_ex(grad_t, true,  gbuf_g);
    size_t gu = 0;
    CHECK(lg < lb && (gbuf_g[0] & 0x04u) != 0u, "Gray-Code GF_RAW beats binary across 127->128 boundary");
    CHECK(logos_dec_quad_gf_tile16(gbuf_g, lg, gdec, &gu) && gu == lg && memcmp(grad_t, gdec, 256) == 0,
          "Gray-Code GF_RAW bit-exact decode");

    /* Higher-Order Delta2 / Delta3 roundtrip across all 4 ho_id modes */
    for (uint8_t hid = 0; hid < 4u; hid++) {
        logos_ho_pred16_fwd(tile, hid, res);
        logos_ho_pred16_inv(res, hid, dec);
        CHECK(memcmp(tile, dec, 256) == 0, "Higher-Order Delta2/Delta3 tile roundtrip");
    }
    return 0;
}

static int test_frame_container_and_ltp_rs(void) {
    const int W = 333, H = 197; /* Deliberately odd, non-multiple-of-16/32 dimensions! */
    size_t fb = logos_frame_raw_bytes(W, H, LOGOS_PIX_RGB24);
    uint8_t *raw0 = (uint8_t *)malloc(fb);
    uint8_t *raw1 = (uint8_t *)malloc(fb);
    uint8_t *dec0 = (uint8_t *)malloc(fb);
    uint8_t *dec1 = (uint8_t *)malloc(fb);
    size_t cap = fb * 2u + 65536u;
    uint8_t *pkt0 = (uint8_t *)malloc(cap);
    uint8_t *pkt1 = (uint8_t *)malloc(cap);

    for (size_t i = 0; i < fb; i++) {
        raw0[i] = (uint8_t)((i * 7u + (i >> 5)) & 0xFFu);
        raw1[i] = (uint8_t)(raw0[i] ^ ((i % 97u == 0u) ? 3u : 0u));
    }

    logos_ctx_t *ctx = logos_ctx_create(W, H, 2);
    logos_codec_cfg_t cfg = logos_profile_cfg(LOGOS_PROFILE_MAX_RATIO_UI, 2);
    logos_frame_view_t v0 = {{raw0, NULL, NULL, NULL}, {(uint32_t)W * 3u, 0, 0, 0}, W, H, LOGOS_PIX_RGB24};
    logos_frame_view_t v1 = {{raw1, NULL, NULL, NULL}, {(uint32_t)W * 3u, 0, 0, 0}, W, H, LOGOS_PIX_RGB24};

    size_t c0 = logos_compress_frame(ctx, &v0, NULL, &cfg, pkt0, cap, NULL);
    size_t c1 = logos_compress_frame(ctx, &v1, &v0,  &cfg, pkt1, cap, NULL);
    CHECK(c0 > 0 && c1 > 0, "Odd-dimension I+P frame compress");

    /* Crash-simulated `.lgs` container write + torn tail byte recovery */
    const char *crash_path = "test_crash_recovery.lgs";
    lgs_file_header_t hdr = {(uint16_t)W, (uint16_t)H, LOGOS_PIX_RGB24, 16, 0, 1, 60000, 1000, 0};
    lgs_writer_t wr;
    CHECK(lgs_writer_open(&wr, crash_path, &hdr), "lgs_writer_open");
    CHECK(lgs_writer_write_chunk(&wr, LGS_FOURCC_VIDF, LGS_FLAG_KEYFRAME, 0, pkt0, (uint32_t)c0), "write f0");
    CHECK(lgs_writer_write_chunk(&wr, LGS_FOURCC_VIDF, 0, 16667, pkt1, (uint32_t)c1), "write f1");
    lgs_writer_abort_simulate_crash(&wr);
    /* Append a torn half-header to simulate mid-write power loss */
    FILE *fa = fopen(crash_path, "ab");
    if (fa) { fwrite("VIDF_TORN_TAIL", 1, 14, fa); fclose(fa); }

    lgs_reader_t rd;
    CHECK(lgs_reader_open(&rd, crash_path) && rd.recovered_from_crash && rd.index_len == 1u, "crash recovery index rebuild");
    uint32_t fcc, flg, rlen; uint64_t pts;
    uint8_t *rbuf = (uint8_t *)malloc(cap);

    CHECK(lgs_reader_read_next(&rd, &fcc, &flg, &pts, rbuf, cap, &rlen) && rlen == c0, "recover f0");
    logos_frame_mut_t m0 = {{dec0, NULL, NULL, NULL}, {(uint32_t)W * 3u, 0, 0, 0}, W, H, LOGOS_PIX_RGB24};
    CHECK(logos_decompress_frame(ctx, rbuf, rlen, NULL, &m0, 2) == fb && memcmp(dec0, raw0, fb) == 0, "bit-exact f0");

    CHECK(lgs_reader_read_next(&rd, &fcc, &flg, &pts, rbuf, cap, &rlen) && rlen == c1, "recover f1");
    logos_frame_view_t pv0 = {{dec0, NULL, NULL, NULL}, {(uint32_t)W * 3u, 0, 0, 0}, W, H, LOGOS_PIX_RGB24};
    logos_frame_mut_t m1 = {{dec1, NULL, NULL, NULL}, {(uint32_t)W * 3u, 0, 0, 0}, W, H, LOGOS_PIX_RGB24};
    CHECK(logos_decompress_frame(ctx, rbuf, rlen, &pv0, &m1, 2) == fb && memcmp(dec1, raw1, fb) == 0, "bit-exact f1");
    CHECK(!lgs_reader_read_next(&rd, &fcc, &flg, &pts, rbuf, cap, &rlen), "reject torn tail cleanly");
    lgs_reader_close(&rd);
    remove(crash_path);

    /* LTP-RS(10,8) burst-2 erasure recovery check */
    uint8_t *wire = (uint8_t *)malloc(cap * 2u);
    uint8_t *rx_wire = (uint8_t *)malloc(cap * 2u);
    ltp_rs_tx_stats_t txs;
    size_t wlen = ltp_rs_packetize_frame(7, 1000, pkt0, c0, 512, 8, 2, wire, cap * 2u, &txs);
    CHECK(wlen > 0 && txs.parity_packets >= 2u, "LTP-RS packetize");

    /* Drop the first 2 packets of group 0 (2-packet burst loss!) */
    size_t pos = 0, rx_len = 0; int idx = 0;
    while (pos + 2u <= wlen) {
        uint16_t pl = logos_get_u16le(wire + pos);
        if (idx >= 2) { memcpy(rx_wire + rx_len, wire + pos, 2u + pl); rx_len += 2u + pl; }
        pos += 2u + pl; idx++;
    }
    ltp_rs_rx_stats_t rxs;
    size_t rec_len = ltp_rs_reassemble_frame(rx_wire, rx_len, 512, 8, 2, rbuf, cap, &rxs);
    CHECK(rxs.frame_complete && rxs.packets_recovered == 2u && rec_len == c0 && memcmp(rbuf, pkt0, c0) == 0,
          "LTP-RS(10,8) exact 2-packet burst recovery");

    logos_ctx_destroy(ctx);
    free(raw0); free(raw1); free(dec0); free(dec1);
    free(pkt0); free(pkt1); free(rbuf); free(wire); free(rx_wire);
    return 0;
}

static int test_plane_buffer_and_pcm16(void) {
    logos_codec_cfg_t cfg = logos_profile_cfg(LOGOS_PROFILE_STRUCTURED_DATA, 1);

    /* 1. Odd-dimension 2D plane (259x131, padded stride 272) with GF-favorable algebraic patterns */
    const int PW = 259, PH = 131, PSTRIDE = 272;
    uint8_t *plane_in  = (uint8_t *)calloc((size_t)PH * (size_t)PSTRIDE, 1);
    uint8_t *plane_dec = (uint8_t *)calloc((size_t)PH * (size_t)PSTRIDE, 1);
    size_t   pcap      = (size_t)PW * (size_t)PH * 2u + 4096u;
    uint8_t *pcomp     = (uint8_t *)malloc(pcap);
    for (int y = 0; y < PH; y++) {
        for (int x = 0; x < PW; x++) {
            uint8_t hi = LOGOS_GF16_MUL[(x >> 1) & 15][((y >> 1) & 15) ^ 3u];
            uint8_t lo = (uint8_t)(((x & 7) ^ (y & 7)) & 15);
            plane_in[y * PSTRIDE + x] = (uint8_t)((hi << 4) | lo);
        }
    }
    logos_buffer_stats_t pst;
    size_t pclen = logos_compress_plane(plane_in, PW, PH, PSTRIDE, &cfg, pcomp, pcap, &pst);
    CHECK(pclen > 0 && pclen < (size_t)(PW * PH) && pst.gf_tiles > 0, "2D plane compressed via Quad-Adaptive GF");
    CHECK(logos_decompress_plane(pcomp, pclen, plane_dec, PW, PH, PSTRIDE) == (size_t)(PW * PH), "2D plane decompress");
    for (int y = 0; y < PH; y++) {
        CHECK(memcmp(plane_in + y * PSTRIDE, plane_dec + y * PSTRIDE, (size_t)PW) == 0, "2D plane row exact");
    }

    /* 2. Auto-Layout STRIDE16: 512 x 16-byte binary telemetry structs (8,192 B + 7 tail bytes = 8,199 B) */
    const size_t tlen = 512u * 16u + 7u;
    uint8_t *tbuf = (uint8_t *)malloc(tlen);
    uint8_t *tdec = (uint8_t *)malloc(tlen);
    uint8_t *tcmp = (uint8_t *)malloc(tlen * 2u + 4096u);
    uint32_t rng = 0x12345678u;
    for (size_t s = 0; s < 512u; s++) {
        uint8_t *rec = tbuf + s * 16u;
        static const uint8_t COL_HI[16] = {0xA0,0x10,0x40,0x40, 0x30,0x80,0x20,0xF0, 0x30,0x70,0x00,0xC0, 0x50,0x90,0x60,0xE0};
        for (int c = 0; c < 16; c++) {
            rng = rng * 1664525u + 1013904223u;
            /* Structured per-field upper nibble + noisy 4-bit sensor LSBs */
            rec[c] = (uint8_t)(COL_HI[c] | ((rng >> 28) & 0x0Fu));
        }
        rec[0] = 0xA5u; /* sync byte */
    }
    for (size_t r = 512u * 16u; r < tlen; r++) tbuf[r] = (uint8_t)r;

    logos_buffer_stats_t bst;
    size_t tclen = logos_compress_buffer(tbuf, tlen, LOGOS_LAYOUT_AUTO, &cfg, tcmp, tlen * 2u + 4096u, &bst);
    CHECK(tclen > 0 && tclen < tlen, "STRIDE16 telemetry compressed");
    CHECK(bst.chosen_layout == LOGOS_LAYOUT_STRIDE16, "Auto-router detected STRIDE16");
    CHECK(bst.gf_tiles > 0, "Quad-Adaptive GF won dense telemetry tiles");
    CHECK(logos_decompress_buffer(tcmp, tclen, tdec, tlen) == tlen && memcmp(tbuf, tdec, tlen) == 0,
          "STRIDE16 bit-exact roundtrip (with odd tail bytes)");

    /* 3. Auto-Layout STRIDE2: 16-bit HDR depth ramp (16,385 B) */
    const size_t dlen = 8192u * 2u + 1u;
    uint8_t *dbuf = (uint8_t *)malloc(dlen);
    uint8_t *ddec = (uint8_t *)malloc(dlen);
    for (size_t i = 0; i < 8192u; i++) {
        uint16_t v = (uint16_t)(4000u + (i * 3u) + ((i * 29u) & 7u));
        logos_put_u16le(dbuf + i * 2u, v);
    }
    dbuf[dlen - 1] = 0x7Eu;
    size_t dclen = logos_compress_buffer(dbuf, dlen, LOGOS_LAYOUT_AUTO, &cfg, tcmp, dlen * 2u + 4096u, &bst);
    CHECK(dclen > 0 && dclen < dlen && bst.chosen_layout == LOGOS_LAYOUT_STRIDE2, "Auto-router detected STRIDE2");
    CHECK(logos_decompress_buffer(tcmp, dclen, ddec, dlen) == dlen && memcmp(dbuf, ddec, dlen) == 0,
          "STRIDE2 bit-exact roundtrip");

    /* 4. CSPRNG-like high-entropy noise floor: RAW_SHIELD cap <= 0.6% */
    const size_t nlen = 65536u;
    uint8_t *nbuf = (uint8_t *)malloc(nlen);
    uint8_t *ndec = (uint8_t *)malloc(nlen);
    uint8_t *ncmp = (uint8_t *)malloc(nlen * 2u + 4096u);
    uint64_t s64 = 0xCAFEBABE12345678ULL;
    for (size_t i = 0; i < nlen; i++) {
        s64 ^= s64 << 13; s64 ^= s64 >> 7; s64 ^= s64 << 17;
        nbuf[i] = (uint8_t)(s64 >> 24);
    }
    size_t nclen = logos_compress_buffer(nbuf, nlen, LOGOS_LAYOUT_AUTO, &cfg, ncmp, nlen * 2u + 4096u, &bst);
    CHECK(nclen > 0 && nclen <= nlen + 320u, "RAW_SHIELD noise expansion ceiling");
    CHECK(logos_decompress_buffer(ncmp, nclen, ndec, nlen) == nlen && memcmp(nbuf, ndec, nlen) == 0,
          "RAW_SHIELD bit-exact roundtrip");

    /* 5. Dedicated Lossless Stereo PCM16 Audio (smooth wave + full-scale [-32768, +32767] extremes) */
    const size_t afrms = 4096u;
    int16_t *ain  = (int16_t *)malloc(afrms * 2u * sizeof(int16_t));
    int16_t *adec = (int16_t *)malloc(afrms * 2u * sizeof(int16_t));
    uint8_t *acmp = (uint8_t *)malloc(afrms * 8u + 4096u);
    int32_t acc = 0;
    for (size_t i = 0; i < afrms; i++) {
        if (i < 3800u) {
            int32_t step = (int32_t)((i % 64u < 32u) ? 90 : -90);
            acc = logos_clampi(acc + step, -28000, 28000);
            ain[2*i + 0] = (int16_t)acc;
            ain[2*i + 1] = (int16_t)(acc - (int32_t)((i * 3u) & 15u));
        } else {
            /* Full-scale signed 16-bit rail extremes to stress overflow/escape paths */
            ain[2*i + 0] = (i & 1u) ? INT16_MAX : INT16_MIN;
            ain[2*i + 1] = (i & 1u) ? INT16_MIN : INT16_MAX;
        }
    }
    size_t aclen = logos_compress_pcm16(ain, afrms, 2, acmp, afrms * 8u + 4096u);
    int ch_out = 0;
    CHECK(aclen > 0 && aclen < afrms * 4u / 2u, "Stereo PCM16 >50% lossless compression");
    CHECK(logos_decompress_pcm16(acmp, aclen, adec, afrms, &ch_out) == afrms && ch_out == 2, "PCM16 decompress");
    CHECK(memcmp(ain, adec, afrms * 2u * sizeof(int16_t)) == 0, "PCM16 bit-exact int16 parity (incl. INT16_MIN/MAX)");

    /* 6. Steep 32-Bit Monotonic Telemetry Timestamps (STRIDE4 + 0xD5 Delta2 >80% savings) */
    const size_t ts_cnt = 4096u;
    const size_t tslen  = ts_cnt * 4u;
    uint8_t *ts_in  = (uint8_t *)malloc(tslen);
    uint8_t *ts_dec = (uint8_t *)malloc(tslen);
    uint8_t *ts_cmp = (uint8_t *)malloc(tslen * 2u + 4096u);
    for (size_t i = 0; i < ts_cnt; i++) {
        /* 1 ms (1000 us) telemetry clock ticks with +-1 us jitter (Delta1 ~1000, Delta2 ~1) */
        uint32_t ts = (uint32_t)(1700000000u + (uint32_t)i * 1000u + (uint32_t)(i & 1u));
        logos_put_u32le(ts_in + i * 4u, ts);
    }
    size_t ts_clen = logos_compress_buffer(ts_in, tslen, LOGOS_LAYOUT_AUTO, &cfg, ts_cmp, tslen * 2u + 4096u, &bst);
    if (ts_clen * 5u >= tslen) {
        fprintf(stderr, "DIAG ts: chosen=%u raw=%zu comp=%zu\n", bst.chosen_layout, tslen, ts_clen);
    }
    CHECK(ts_clen > 0 && ts_clen * 5u < tslen, "32-bit monotonic timestamps >80% savings via STRIDE4 + Delta2");
    CHECK(logos_decompress_buffer(ts_cmp, ts_clen, ts_dec, tslen) == tslen && memcmp(ts_in, ts_dec, tslen) == 0,
          "32-bit timestamps bit-exact roundtrip");

    /* 7. Zero-Decoder-LUT LZ-Lite on C11 Source Code / JSON Text (>55% savings, auto-routed) */
    const size_t clen_target_sz = 32768u;
    uint8_t *code_in  = (uint8_t *)malloc(clen_target_sz);
    uint8_t *code_dec = (uint8_t *)malloc(clen_target_sz);
    uint8_t *code_cmp = (uint8_t *)malloc(clen_target_sz * 2u + 4096u);
    static const char *SNIPPETS[8] = {
        "static inline uint32_t logos_br_get(logos_br_t *br, int n) {\n    if (br->avail < n) logos_br_refill(br);\n",
        "    if (br->avail < n) { br->underflow = true; return 0; }\n    uint32_t v = (uint32_t)(br->bits >> (64 - n));\n",
        "    br->bits <<= n; br->avail -= n; return v;\n}\n",
        "size_t logos_compress_buffer(const uint8_t *src, size_t len, logos_layout_t layout, uint8_t *dst) {\n",
        "    if (!src || !dst || len == 0) return 0;\n    logos_codec_init();\n",
        "    {\"stream_id\": 1042, \"codec\": \"logos_v63\", \"lossless\": true, \"lut_bytes\": 384},\n",
        "    for (int r = 0; r < 16; r++) { for (int c = 0; c < 16; c++) tile[r*16+c] = pred + delta; }\n",
        "    return complete ? total_bytes : 0u;\n}\n\n"
    };
    size_t cpos = 0, idx_s = 0;
    while (cpos < clen_target_sz) {
        const char *s = SNIPPETS[(idx_s * 5u + (idx_s >> 2)) & 7u];
        size_t sl = strlen(s);
        size_t take = (cpos + sl <= clen_target_sz) ? sl : (clen_target_sz - cpos);
        memcpy(code_in + cpos, s, take);
        if (cpos + 8u < clen_target_sz) code_in[cpos + (take / 2u)] ^= (uint8_t)(idx_s & 3u); /* vary identifiers slightly */
        cpos += take;
        idx_s++;
    }
    size_t c_clen = logos_compress_buffer(code_in, clen_target_sz, LOGOS_LAYOUT_AUTO, &cfg, code_cmp, clen_target_sz * 2u + 4096u, &bst);
    CHECK(bst.chosen_layout == LOGOS_LAYOUT_LZ_LITE, "Auto-router detected LOGOS_LAYOUT_LZ_LITE on C11/JSON text");
    CHECK(c_clen > 0 && c_clen * 100u < clen_target_sz * 42u, "LZ_LITE >58% lossless compression on C11/JSON text");
    CHECK(logos_decompress_buffer(code_cmp, c_clen, code_dec, clen_target_sz) == clen_target_sz &&
          memcmp(code_in, code_dec, clen_target_sz) == 0, "LZ_LITE bit-exact roundtrip (0B decoder LUT)");

    free(ts_in); free(ts_dec); free(ts_cmp);
    free(code_in); free(code_dec); free(code_cmp);

    free(plane_in); free(plane_dec); free(pcomp);
    free(tbuf); free(tdec); free(tcmp);
    free(dbuf); free(ddec); free(nbuf); free(ndec); free(ncmp);
    free(ain); free(adec); free(acmp);
    return 0;
}

static int test_simd_diff_and_lgos(void) {
    /* 1. AVX2 Mixed Partial d2f/dxdy mod 256 (16x16 & 32x32) */
    uint8_t m16[256], m16_zz[256], m16_dec[256];
    for (int i = 0; i < 256; i++) m16[i] = (uint8_t)((i * 13 + (i >> 4) * 7) & 0xFF);
    logos_simd_mixed16_fwd(m16, m16_zz);
    logos_simd_mixed16_inv(m16_zz, m16_dec);
    CHECK(memcmp(m16, m16_dec, 256) == 0, "SIMD mixed16 fwd/inv roundtrip");

    uint8_t m32[1024], m32_zz[1024], m32_dec[1024];
    for (int i = 0; i < 1024; i++) m32[i] = (uint8_t)((i * 5 + (i >> 5) * 11) & 0xFF);
    logos_simd_mixed32_fwd(m32, m32_zz);
    logos_simd_mixed32_inv(m32_zz, m32_dec);
    CHECK(memcmp(m32, m32_dec, 1024) == 0, "SIMD mixed32 fwd/inv roundtrip");

    /* 2. Checkerboard Discrete Laplacian (16x16) */
    uint8_t lap_zz[256], lap_dec[256];
    logos_diff2d_laplacian16_fwd(m16, lap_zz);
    logos_diff2d_laplacian16_inv(lap_zz, lap_dec);
    CHECK(memcmp(m16, lap_dec, 256) == 0, "2D Checkerboard Laplacian roundtrip");

    /* 3. AVX2 BGRA extract/write & opaque scan */
    uint8_t bgra_in[16 * 16 * 4], bgra_out[16 * 16 * 4];
    uint8_t g[256], r[256], b[256], a[256];
    for (int i = 0; i < 256; i++) {
        bgra_in[4*i+0] = (uint8_t)(i + 1);
        bgra_in[4*i+1] = (uint8_t)(i * 3);
        bgra_in[4*i+2] = (uint8_t)(255 - i);
        bgra_in[4*i+3] = 0xFFu;
    }
    CHECK(logos_simd_bgra_is_opaque(bgra_in, 16, 16, 64), "SIMD bgra_is_opaque true");
    bgra_in[4 * 17 + 3] = 0x80u;
    CHECK(!logos_simd_bgra_is_opaque(bgra_in, 16, 16, 64), "SIMD bgra_is_opaque false");
    logos_simd_bgra_extract_tile(bgra_in, 64, 16, g, r, b, a);
    logos_simd_bgra_write_tile(bgra_out, 64, 16, g, r, b, a);
    CHECK(memcmp(bgra_in, bgra_out, sizeof(bgra_in)) == 0, "SIMD BGRA extract/write roundtrip");

    /* 4. AVX2 GF(16) FEC muladd parity vs scalar */
    uint8_t f_src[137], f_simd[137], f_ref[137];
    for (size_t i = 0; i < sizeof(f_src); i++) {
        f_src[i] = (uint8_t)(i * 37u + 9u);
        f_simd[i] = f_ref[i] = (uint8_t)(i ^ 0x5Au);
    }
    logos_simd_gf16_fec_muladd(f_simd, f_src, 11u, sizeof(f_src));
    logos_gf16_muladd_buf(f_ref, f_src, sizeof(f_src), 11u);
    CHECK(memcmp(f_simd, f_ref, sizeof(f_src)) == 0, "SIMD GF16 FEC muladd matches scalar");

    /* 5. SWAR 8x8 bitplane inverse Gray-Code */
    uint64_t bp[8] = {0};
    uint8_t raw8[64], dec8[64];
    for (int i = 0; i < 64; i++) {
        raw8[i] = (uint8_t)(100 + i);
        uint8_t gv = (uint8_t)(raw8[i] ^ (raw8[i] >> 1));
        for (int bit = 0; bit < 8; bit++) bp[bit] |= (uint64_t)((gv >> bit) & 1u) << i;
    }
    logos_simd_bp8x8_to_bytes(bp, dec8, true);
    CHECK(memcmp(raw8, dec8, 64) == 0, "SIMD SWAR bp8x8 inv_gray exact");

    /* 6. 1D Adaptive D0-D3 + Truncated Bitplane ('DF') */
    int16_t pcm_s[1024], pcm_d[1024];
    uint8_t df_cmp[4096];
    for (int i = 0; i < 1024; i++) pcm_s[i] = (int16_t)(500 + i * 3 + ((i * i) >> 8));
    size_t df_len = logos_diff1d_compress_bp((const uint8_t *)pcm_s, 1024u, 2, df_cmp, sizeof(df_cmp));
    int sb_out = 0;
    CHECK(df_len > 0 && df_len < 1024u, "1D diff_fold compressed quadratic PCM16 >50%");
    CHECK(logos_diff1d_decompress_bp(df_cmp, df_len, (uint8_t *)pcm_d, sizeof(pcm_d), &sb_out) == 2048u && sb_out == 2,
          "1D diff_fold decompresses exact byte count");
    CHECK(memcmp(pcm_s, pcm_d, sizeof(pcm_s)) == 0, "1D diff_fold 16-bit exact");

    int32_t ts32[512], td32[512];
    for (int i = 0; i < 512; i++) ts32[i] = 1000000 + i * 1000 + i * i;
    size_t df32_len = logos_diff1d_compress_bp((const uint8_t *)ts32, 512u, 4, df_cmp, sizeof(df_cmp));
    CHECK(df32_len > 0 && df32_len < 600u, "1D diff_fold compressed 32-bit quadratic timestamps >70%");
    CHECK(logos_diff1d_decompress_bp(df_cmp, df32_len, (uint8_t *)td32, sizeof(td32), &sb_out) == 2048u && sb_out == 4,
          "1D diff_fold 32-bit byte count");
    CHECK(memcmp(ts32, td32, sizeof(ts32)) == 0, "1D diff_fold 32-bit exact");

    /* 7. .logos ('LGOS') 24-byte outer wrapper + CRC/truncation bounds checks */
    logos_lgos_meta_t wm, rm;
    memset(&wm, 0, sizeof(wm));
    wm.payload_type = LOGOS_LGOS_BUFFER_1D;
    wm.width = 640; wm.height = 480; wm.pix_fmt = LOGOS_PIX_RGB24; wm.profile = LOGOS_PROFILE_BALANCED;
    wm.orig_raw_size = 2048u;
    snprintf(wm.orig_name, sizeof(wm.orig_name), "sample_stream.bin");
    uint8_t wrapped[4096];
    size_t wlen = logos_lgos_wrap(&wm, df_cmp, df32_len, wrapped, sizeof(wrapped));
    CHECK(wlen == 24u + strlen(wm.orig_name) + 8u + df32_len, "LGOS 24B outer header + meta length");
    const uint8_t *pptr = NULL;
    size_t plen = 0;
    CHECK(logos_lgos_unwrap(wrapped, wlen, &rm, &pptr, &plen) && plen == df32_len &&
          memcmp(pptr, df_cmp, df32_len) == 0 && strcmp(rm.orig_name, "sample_stream.bin") == 0,
          "LGOS unwrap bit-exact");
    CHECK(!logos_lgos_unwrap(wrapped, wlen - 1u, &rm, &pptr, &plen), "LGOS rejects truncated file");
    wrapped[wlen - 1u] ^= 0x01u;
    CHECK(!logos_lgos_unwrap(wrapped, wlen, &rm, &pptr, &plen), "LGOS rejects CRC32 corruption");
    return 0;
}

int main(void) {
    if (test_bitstream() != 0) return 1;
    if (test_gf_and_swar() != 0) return 1;
    if (test_predictors() != 0) return 1;
    if (test_frame_container_and_ltp_rs() != 0) return 1;
    if (test_plane_buffer_and_pcm16() != 0) return 1;
    if (test_simd_diff_and_lgos() != 0) return 1;
    printf("[PASS] Standalone core + AVX2 SIMD (%s) + Diff1D/2D + LGOS + Quad-GF + Auto-Stride + PCM16 + .lgs + LTP-RS\n",
           logos_simd_isa_name());
    return 0;
}
