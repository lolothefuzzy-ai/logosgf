/* .lgf container: write with keyframes every 7 frames, reopen, check the index, decode from every keyframe, and
   check that cut and damaged files end cleanly; every layout (RGB, YUV444, PLANAR 4:2:0 / 4:2:2 / 4:1:1, GRAY) round
   trips exactly at odd sizes; version-1 headers read as RGB; invalid layouts and damaged planar records are refused */
#include "lgf.h"
#include "logos_pack.h"
#include "lowpair.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W 96
#define H 64
#define N 30
#define K 7
static int fails;
#define CHECK(c, m) do { if (!(c)) { fprintf(stderr, "FAIL %s (line %d)\n", m, __LINE__); fails++; } } while (0)

static void frame(int t, uint8_t *p) {
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
        uint8_t *q = p + ((size_t)y * W + x) * 3;
        q[0] = (uint8_t)(x + 2 * t); q[1] = (uint8_t)(y * 3 + t); q[2] = (uint8_t)((x ^ y) + (((x - t) / 8 + y / 8) & 1) * 90);
    }
}
/* version 3 (P5c) files stay readable: records built from public parts (the 8-bit codec for the base, lowpair.h for
   the low pairs), written with a version-3 header, decoded by the current codec */
static void v3_case(const lgf_header *lh, const uint8_t *pics, size_t pb, int nf, uint8_t *out) {
    lgf_header h8 = *lh; h8.depth = 8; lgf_header h3 = *lh; h3.version = 3;
    const size_t n = pb / 2; const int np = lgf_planes(lh);
    uint8_t *hi = malloc(n), *lo = malloc(n); lowpair *lp[3] = {0}; uint32_t pw[3], ph[3]; size_t off[3], o = 0, cap = 0;
    lgf_codec *c8 = lgf_codec_create(&h8, NULL);
    for (int p = 0; p < np; p++) { lgf_plane_dims(lh, p, &pw[p], &ph[p]); off[p] = o; o += (size_t)pw[p] * ph[p]; lp[p] = lowpair_create(pw[p], ph[p]); cap += lowpair_cap(pw[p], ph[p]); }
    cap += 5 + (c8 ? lgf_codec_frame_cap(c8) : 0);
    uint8_t *rec = malloc(cap); FILE *f = tmpfile(); lgf_writer *w = c8 ? lgf_open_write(f, &h3) : NULL;
    CHECK(c8 && w, "v3 writer");
    for (int t = 0; w && t < nf; t++) {
        for (size_t i = 0; i < n; i++) { const uint32_t v = (uint32_t)pics[pb * t + 2 * i] | (uint32_t)pics[pb * t + 2 * i + 1] << 8; hi[i] = (uint8_t)(v >> 2); lo[i] = (uint8_t)(v & 3); }
        const int key = t % 5 == 0; const size_t a = lgf_codec_encode(c8, hi, key, rec + 4);
        for (int i = 0; i < 4; i++) rec[i] = (uint8_t)(a >> 8 * i);
        size_t q = 4 + a; rec[q++] = (uint8_t)key;
        for (int p = 0; p < np; p++) q += lowpair_encode(lp[p], hi + off[p], lo + off[p], key, rec + q);
        CHECK(a && lgf_write_frame(w, rec, q, key), "v3 frame");
    }
    CHECK(w && lgf_close_write(w), "v3 close");
    rewind(f); lgf_header rh; lgf_reader *rd = lgf_open_read(f, &rh);
    CHECK(rd && rh.version == 3 && rh.depth == 10, "v3 header read");
    lgf_codec *cd = rd ? lgf_codec_create(&rh, NULL) : NULL; uint8_t *fr; size_t len; int key, t = 0;
    while (cd && lgf_next(rd, &fr, &len, &key) == 1) { CHECK(lgf_codec_decode(cd, fr, len, out) && !memcmp(out, pics + pb * t, pb), "v3 file decodes exactly"); t++; }
    CHECK(t == nf, "v3 decoded to the end");
    CHECK(!cd || lgf_codec_encode(cd, pics, 1, rec) == 0, "v3 codec does not encode");
    lgf_codec_destroy(cd); if (rd) lgf_close_read(rd); lgf_codec_destroy(c8);
    for (int p = 0; p < np; p++) lowpair_destroy(lp[p]);
    fclose(f); free(rec); free(hi); free(lo);
}
int main(void) {
    const size_t fb = (size_t)W * H * 3, cap = lp_max_frame_bytes(W, H);
    uint8_t *src = malloc(fb * N), *enc = malloc(cap), *dec = malloc(fb);
    for (int t = 0; t < N; t++) frame(t, src + fb * t);
    FILE *f = tmpfile();
    CHECK(f, "tmpfile");
    lgf_header hw; memset(&hw, 0, sizeof hw); hw.width = W; hw.height = H; hw.fps_num = 25; hw.fps_den = 1;
    lgf_writer *wr = lgf_open_write(f, &hw);
    lp_ctx *e = lp_create(W, H);
    for (int t = 0; t < N; t++) {
        if (t && t % K == 0) lp_reset(e);
        const size_t L = lp_encode(e, src + fb * t, enc, NULL);
        CHECK(lgf_write_frame(wr, enc, L, t % K == 0), "write");
    }
    CHECK(lgf_close_write(wr), "close");
    lp_destroy(e);

    rewind(f);
    lgf_header h; lgf_reader *rd = lgf_open_read(f, &h);
    CHECK(rd && h.width == W && h.height == H && h.frames == N && h.fps_num == 25 && (h.flags & 1), "header");
    const lgf_key *keys; uint32_t nk = 0;
    CHECK(lgf_load_index(rd, &keys, &nk) && nk == (N + K - 1) / K, "index");
    for (uint32_t k = 0; k < nk; k++) { /* seek: decode from each keyframe to the end */
        CHECK(keys[k].frame == k * K, "key frame numbers");
        CHECK(lgf_seek_key(rd, k), "seek");
        lp_ctx *d = lp_create(W, H);
        uint8_t *p; size_t len; int key, r, t = (int)keys[k].frame, first = 1;
        while ((r = lgf_next(rd, &p, &len, &key)) == 1) {
            CHECK(!first || key, "seek lands on a keyframe"); first = 0;
            CHECK(lp_decode(d, p, len, dec) == len && !memcmp(dec, src + fb * t, fb), "decode after seek");
            t++;
        }
        CHECK(r == 0 && t == N, "clean end after seek");
        lp_destroy(d);
    }
    lgf_close_read(rd);

    /* a file cut in the middle of a frame: sequential reading ends with -1, the index is absent */
    fseek(f, 0, SEEK_END); const long sz = ftell(f); rewind(f);
    uint8_t *all = malloc((size_t)sz); CHECK(fread(all, 1, (size_t)sz, f) == (size_t)sz, "read back");
    FILE *g = tmpfile(); fwrite(all, 1, (size_t)sz / 2, g); rewind(g);
    rd = lgf_open_read(g, &h);
    CHECK(rd != NULL, "cut file opens");
    if (rd) {
        CHECK(!lgf_load_index(rd, &keys, &nk), "cut file has no index");
        uint8_t *p; size_t len; int key, r, n = 0;
        while ((r = lgf_next(rd, &p, &len, &key)) == 1) n++;
        CHECK(r == -1 && n > 0 && n < N, "cut file ends damaged");
        lgf_close_read(rd);
    }
    fclose(g);
    /* header damage is refused */
    all[20] ^= 1; g = tmpfile(); fwrite(all, 1, (size_t)sz, g); rewind(g);
    CHECK(lgf_open_read(g, &h) == NULL, "damaged header refused");
    fclose(g);
    /* version 1 header (layout bytes absent) reads as RGB */
    { uint8_t v1[LGF_HDR]; memcpy(v1, all, LGF_HDR); all[20] ^= 1; memcpy(v1, all, LGF_HDR); v1[8] = 1; v1[9] = 0;
      memset(v1 + 48, 0, 12); const uint32_t c = lgf_crc32(v1, 60); for (int i = 0; i < 4; i++) v1[60 + i] = (uint8_t)(c >> 8 * i);
      CHECK(lgf_get_header(v1, &h) && h.layout == LGF_RGB && h.range == 2 && h.width == W, "version 1 header");
      v1[8] = 5; for (int i = 0; i < 4; i++) v1[60 + i] = (uint8_t)(lgf_crc32(v1, 60) >> 8 * i);
      CHECK(!lgf_get_header(v1, &h), "future version refused");
      v1[8] = 4; for (int i = 0; i < 4; i++) v1[60 + i] = (uint8_t)(lgf_crc32(v1, 60) >> 8 * i);
      CHECK(!lgf_get_header(v1, &h), "version 4 without 10 bits refused");
      v1[8] = 3; for (int i = 0; i < 4; i++) v1[60 + i] = (uint8_t)(lgf_crc32(v1, 60) >> 8 * i);
      CHECK(!lgf_get_header(v1, &h), "version 3 without 10 bits refused");
      CHECK(all[8] == 2, "8-bit file written as version 2"); }
    fclose(f); free(all); free(src); free(enc); free(dec);

    /* layouts: pictures in ffmpeg's rawvideo layout, odd sizes, keyframes every 5, decode from a keyframe */
    static const struct { int layout, csx, csy; const char *pix; } L[] = {
        {LGF_RGB, 0, 0, "rgb24"}, {LGF_YUV444, 0, 0, "yuv444p"}, {LGF_PLANAR, 1, 1, "yuv420p"}, {LGF_PLANAR, 1, 0, "yuv422p"},
        {LGF_PLANAR, 2, 0, "yuv411p"}, {LGF_GRAY, 0, 0, "gray"}};
    for (int li = 0; li < 6; li++) {
        lgf_header lh; memset(&lh, 0, sizeof lh);
        lh.width = 97; lh.height = 65; lh.fps_num = 30; lh.fps_den = 1; lh.layout = (uint8_t)L[li].layout; lh.csx = (uint8_t)L[li].csx;
        lh.csy = (uint8_t)L[li].csy; lh.matrix = 1; lh.primaries = 1; lh.transfer = 1; lh.range = 0; lh.chroma_loc = 1; lh.depth = 8;
        CHECK(lgf_layout_valid(&lh) && !strcmp(lgf_pix_fmt(&lh), L[li].pix), "layout valid, pixel format name");
        const size_t pb = lgf_picture_bytes(&lh); const int NF = 12;
        uint8_t *pics = malloc(pb * NF), *out = malloc(pb);
        for (int t = 0; t < NF; t++) for (size_t i = 0; i < pb; i++) pics[pb * t + i] = (uint8_t)((i * 7 + (i / 97) * 3 + t * 5) ^ (i % 13 == 0 ? t : 0));
        lgf_codec *ce = lgf_codec_create(&lh, NULL);
        CHECK(ce != NULL, "layout codec");
        if (!ce) { free(pics); free(out); continue; }
        uint8_t *eb = malloc(lgf_codec_frame_cap(ce));
        FILE *lf = tmpfile(); lgf_writer *lw = lgf_open_write(lf, &lh);
        for (int t = 0; t < NF; t++) { const size_t Ln = lgf_codec_encode(ce, pics + pb * t, t % 5 == 0, eb); CHECK(Ln && lgf_write_frame(lw, eb, Ln, t % 5 == 0), "layout encode"); }
        CHECK(lgf_close_write(lw), "layout close");
        lgf_codec_destroy(ce);
        rewind(lf); lgf_header rh; lgf_reader *lr = lgf_open_read(lf, &rh);
        CHECK(lr && rh.layout == lh.layout && rh.csx == lh.csx && rh.csy == lh.csy && rh.matrix == 1 && rh.chroma_loc == 1 && rh.frames == (uint32_t)NF, "layout header");
        const lgf_key *lk; uint32_t lnk = 0;
        CHECK(lr && lgf_load_index(lr, &lk, &lnk) && lnk == 3, "layout index");
        for (uint32_t k = 0; lr && k < lnk; k++) {
            CHECK(lgf_seek_key(lr, k), "layout seek");
            lgf_codec *cd = lgf_codec_create(&rh, NULL);
            uint8_t *p; size_t len; int key, t = (int)lk[k].frame;
            while (lgf_next(lr, &p, &len, &key) == 1) { CHECK(lgf_codec_decode(cd, p, len, out) && !memcmp(out, pics + pb * t, pb), "layout round trip"); t++; }
            CHECK(t == NF, "layout decoded to the end");
            if (L[li].layout == LGF_PLANAR && k == 0) { /* damaged planar record: luma length past the end */
                lgf_codec_reset(cd); lgf_seek_key(lr, 0); lgf_next(lr, &p, &len, &key);
                uint8_t *bad = malloc(len); memcpy(bad, p, len); bad[0] = 0xFF; bad[1] = 0xFF; bad[2] = 0xFF;
                CHECK(!lgf_codec_decode(cd, bad, len, out), "damaged planar record refused");
                CHECK(!lgf_codec_decode(cd, p, 3, out), "short planar record refused");
                free(bad);
            }
            lgf_codec_destroy(cd);
        }
        if (lr) lgf_close_read(lr);
        fclose(lf); free(pics); free(out); free(eb);
    }
    { lgf_header bh; memset(&bh, 0, sizeof bh); bh.width = 8; bh.height = 8; bh.layout = LGF_PLANAR;
      CHECK(!lgf_layout_valid(&bh), "planar without subsampling refused"); bh.layout = 9; CHECK(!lgf_layout_valid(&bh), "unknown layout refused");
      FILE *nf = tmpfile(); CHECK(lgf_open_write(nf, &bh) == NULL, "writer refuses an invalid layout"); fclose(nf); }
    /* 10 bits (spec §73): every 10-bit layout, odd sizes, keyframes every 5, seek; a static region (low pair copied), a
       region whose top 8 bits stay while the low pairs change, gradients and noise; 1 and 4 threads give the same bytes */
    static const struct { int layout, csx, csy; const char *pix; } L10[] = {
        {LGF_YUV444, 0, 0, "yuv444p10le"}, {LGF_PLANAR, 1, 1, "yuv420p10le"}, {LGF_PLANAR, 1, 0, "yuv422p10le"},
        {LGF_PLANAR, 0, 1, "yuv440p10le"}, {LGF_GRAY, 0, 0, "gray10le"}};
    for (int li = 0; li < 5; li++) {
        lgf_header lh; memset(&lh, 0, sizeof lh);
        lh.width = 83; lh.height = 51; lh.fps_num = 30; lh.fps_den = 1; lh.layout = (uint8_t)L10[li].layout; lh.csx = (uint8_t)L10[li].csx;
        lh.csy = (uint8_t)L10[li].csy; lh.matrix = 9; lh.primaries = 9; lh.transfer = 16; lh.range = 0; lh.chroma_loc = 3; lh.depth = 10;
        CHECK(lgf_layout_valid(&lh) && !strcmp(lgf_pix_fmt(&lh), L10[li].pix), "10-bit layout valid, pixel format name");
        const size_t pb = lgf_picture_bytes(&lh); const int NF = 12;
        uint8_t *pics = malloc(pb * NF), *out = malloc(pb);
        uint32_t rs = 12345;
        for (int t = 0; t < NF; t++) {
            size_t i = 0;
            for (int pl = 0; pl < lgf_planes(&lh); pl++) {
                uint32_t pw, ph; lgf_plane_dims(&lh, pl, &pw, &ph);
                for (uint32_t y = 0; y < ph; y++) for (uint32_t x = 0; x < pw; x++, i++) {
                    rs = rs * 1103515245u + 12345u;
                    uint32_t v;
                    if (x < pw / 3) v = (x * 9 + y * 5 + (uint32_t)pl * 100) % 1024;                            /* static */
                    else if (x < pw / 2) v = ((x * 9 + y * 5) % 256) * 4 + (uint32_t)((t + (int)x) & 3);       /* low pair moves */
                    else if (y < ph / 2) v = (x * 4 + y * 3 + (uint32_t)t * 7) % 1024;                         /* gradient */
                    else v = (rs >> 16) & 1023;                                                                 /* noise */
                    pics[pb * t + 2 * i] = (uint8_t)v; pics[pb * t + 2 * i + 1] = (uint8_t)(v >> 8);
                }
            }
        }
        lp_config c1, c4; memset(&c1, 0, sizeof c1); c4 = c1; c1.threads = 1; c4.threads = 4;
        lgf_codec *ce = lgf_codec_create(&lh, &c1), *ce4 = lgf_codec_create(&lh, &c4);
        CHECK(ce && ce4, "10-bit codec");
        if (!ce || !ce4) { free(pics); free(out); continue; }
        uint8_t *eb = malloc(lgf_codec_frame_cap(ce)), *eb4 = malloc(lgf_codec_frame_cap(ce));
        FILE *lf = tmpfile(); lgf_writer *lw = lgf_open_write(lf, &lh);
        for (int t = 0; t < NF; t++) {
            const size_t Ln = lgf_codec_encode(ce, pics + pb * t, t % 5 == 0, eb), L4 = lgf_codec_encode(ce4, pics + pb * t, t % 5 == 0, eb4);
            CHECK(Ln && Ln == L4 && !memcmp(eb, eb4, Ln), "10-bit encode identical with 4 threads");
            CHECK(Ln && Ln < pb, "10-bit frame smaller than the raw picture");
            CHECK(Ln && lgf_write_frame(lw, eb, Ln, t % 5 == 0), "10-bit write");
        }
        CHECK(lgf_close_write(lw), "10-bit close");
        { uint8_t big[2 * 83 * 51 * 3]; memcpy(big, pics, pb); big[0] = 0xFF; big[1] = 0x03; big[3] = 0x04; /* 1024 */
          CHECK(lgf_codec_encode(ce, big, 1, eb) == 0, "sample above 1023 refused"); }
        lgf_codec_destroy(ce); lgf_codec_destroy(ce4);
        rewind(lf); uint8_t hb[LGF_HDR]; CHECK(fread(hb, 1, LGF_HDR, lf) == LGF_HDR && hb[8] == 4 && hb[56] == 10, "10-bit file is version 4");
        rewind(lf); lgf_header rh; lgf_reader *lr = lgf_open_read(lf, &rh);
        CHECK(lr && rh.depth == 10 && rh.layout == lh.layout && rh.frames == (uint32_t)NF && rh.transfer == 16, "10-bit header");
        const lgf_key *lk; uint32_t lnk = 0;
        CHECK(lr && lgf_load_index(lr, &lk, &lnk) && lnk == 3, "10-bit index");
        for (uint32_t k = 0; lr && k < lnk; k++) {
            CHECK(lgf_seek_key(lr, k), "10-bit seek");
            lgf_codec *cd = lgf_codec_create(&rh, k == 1 ? &c4 : &c1);
            uint8_t *p; size_t len; int key, t = (int)lk[k].frame;
            while (lgf_next(lr, &p, &len, &key) == 1) { CHECK(lgf_codec_decode(cd, p, len, out) && !memcmp(out, pics + pb * t, pb), "10-bit round trip"); t++; }
            CHECK(t == NF, "10-bit decoded to the end");
            if (k == 0) { /* damage: every byte of the low-pair section of frame 1 flipped in turn must not crash; a cut record fails */
                lgf_codec_reset(cd); lgf_seek_key(lr, 0); lgf_next(lr, &p, &len, &key);
                CHECK(lgf_codec_decode(cd, p, len, out), "frame 0");
                lgf_next(lr, &p, &len, &key);
                uint8_t *bad = malloc(len); const size_t base = 4 + (size_t)(p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24);
                lgf_codec *c2 = lgf_codec_create(&rh, &c1);
                for (size_t b = base; b < len; b += 1 + (len - base) / 97) {
                    memcpy(bad, p, len); bad[b] ^= 0x5A;
                    lgf_codec_reset(c2); lgf_codec_decode(c2, pics, 0, out); /* no previous frame: P record refused below */
                    CHECK(!lgf_codec_decode(c2, bad, len, out), "P record without a keyframe refused");
                }
                for (size_t b = base; b < len; b += 1 + (len - base) / 97) { memcpy(bad, p, len); bad[b] ^= 0x5A; lgf_codec_decode(cd, bad, len, out); }
                CHECK(!lgf_codec_decode(cd, p, len - 1, out), "cut 10-bit record refused");
                lgf_codec_destroy(c2); free(bad);
            }
            lgf_codec_destroy(cd);
        }
        /* pipelined decode (lgf_codec_push), 1 and 4 threads: every picture in order; reset and push from keyframe 1 */
        for (int th = 0; lr && th < 2; th++) {
            lgf_codec *cd = lgf_codec_create(&rh, th ? &c4 : &c1); uint8_t *p; size_t len; int key, ok, t = 0, more;
            lgf_seek_key(lr, 0);
            do {
                more = lgf_next(lr, &p, &len, &key) == 1;
                const uint8_t *q = lgf_codec_push(cd, more ? p : NULL, more ? len : 0, &ok);
                CHECK(ok, "push ok");
                if (q) { CHECK(t < NF && !memcmp(q, pics + pb * t, pb), "pushed picture in order"); t++; }
                if (!more && !q) break;
            } while (1);
            CHECK(t == NF, "push decoded every frame");
            lgf_codec_reset(cd); lgf_seek_key(lr, 1); t = (int)lk[1].frame;
            for (int i = 0; i < 3; i++) {
                more = lgf_next(lr, &p, &len, &key) == 1;
                const uint8_t *q = lgf_codec_push(cd, more ? p : NULL, more ? len : 0, &ok);
                if (q) { CHECK(!memcmp(q, pics + pb * t, pb), "push after reset"); t++; }
            }
            CHECK(t == (int)lk[1].frame + 2, "push lags one record");
            /* damage: frame 1's last byte cut; frame 0 still comes out, then the error, until a reset */
            lgf_codec_reset(cd); lgf_seek_key(lr, 0);
            lgf_next(lr, &p, &len, &key); const uint8_t *q = lgf_codec_push(cd, p, len, &ok);
            CHECK(ok && !q, "first push: nothing yet");
            lgf_next(lr, &p, &len, &key); q = lgf_codec_push(cd, p, len - 1, &ok);
            CHECK(ok && q && !memcmp(q, pics, pb), "picture before a damaged record");
            q = lgf_codec_push(cd, NULL, 0, &ok); CHECK(!ok && !q, "damage reported on the next push");
            q = lgf_codec_push(cd, p, len, &ok); CHECK(!ok, "pipeline stays stopped until a reset");
            lgf_codec_destroy(cd);
        }
        if (lr) lgf_close_read(lr);
        v3_case(&lh, pics, pb, NF, out);
        fclose(lf); free(pics); free(out); free(eb); free(eb4);
    }
    /* several low-pair bands per plane (256K samples per band: 512 x 1100 gray is 3 bands): 1 and 4 threads decode alike */
    { lgf_header gh; memset(&gh, 0, sizeof gh); gh.width = 512; gh.height = 1100; gh.fps_num = 25; gh.fps_den = 1; gh.layout = LGF_GRAY; gh.depth = 10;
      gh.matrix = gh.primaries = gh.transfer = gh.range = 2;
      const size_t pb = lgf_picture_bytes(&gh); uint8_t *pic = malloc(pb * 3), *o1 = malloc(pb), *o4 = malloc(pb);
      uint32_t rs = 777;
      for (int t = 0; t < 3; t++) for (size_t i = 0; i < pb / 2; i++) {
          const uint32_t x = (uint32_t)(i % 512), y = (uint32_t)(i / 512); rs = rs * 1103515245u + 12345u;
          const uint32_t v = y < 300 ? ((x + y + (uint32_t)t) % 256) * 4 : y < 600 ? (x * 3 + y * 2 + (rs >> 20 & 3)) % 1024 : (rs >> 16) & 1023;
          pic[pb * t + 2 * i] = (uint8_t)v; pic[pb * t + 2 * i + 1] = (uint8_t)(v >> 8); }
      lp_config c1, c4; memset(&c1, 0, sizeof c1); c4 = c1; c1.threads = 1; c4.threads = 4;
      lgf_codec *e = lgf_codec_create(&gh, &c1), *d1 = lgf_codec_create(&gh, &c1), *d4 = lgf_codec_create(&gh, &c4);
      uint8_t *eb = malloc(lgf_codec_frame_cap(e));
      lgf_codec *p4 = lgf_codec_create(&gh, &c4); int ok, got = 0;
      for (int t = 0; t < 3; t++) {
          const size_t L = lgf_codec_encode(e, pic + pb * t, t == 0, eb);
          CHECK(L && lgf_codec_decode(d1, eb, L, o1) && lgf_codec_decode(d4, eb, L, o4) && !memcmp(o1, pic + pb * t, pb) && !memcmp(o4, o1, pb), "banded 10-bit plane, 1 and 4 threads");
          const uint8_t *q = lgf_codec_push(p4, eb, L, &ok);
          if (q) { CHECK(ok && !memcmp(q, pic + pb * got, pb), "banded push"); got++; }
      }
      { const uint8_t *q = lgf_codec_push(p4, NULL, 0, &ok); CHECK(ok && q && !memcmp(q, pic + pb * got, pb), "banded push flush"); got++; }
      CHECK(got == 3, "banded push: every frame");
      lgf_codec_destroy(p4);
      lgf_codec_destroy(e); lgf_codec_destroy(d1); lgf_codec_destroy(d4); free(eb); free(pic); free(o1); free(o4); }
    { lgf_header bh; memset(&bh, 0, sizeof bh); bh.width = 8; bh.height = 8; bh.depth = 10; bh.layout = LGF_RGB;
      CHECK(!lgf_layout_valid(&bh), "10-bit RGB refused"); bh.layout = LGF_PLANAR; bh.csx = 2;
      CHECK(!lgf_layout_valid(&bh), "10-bit 4:1:1 refused"); bh.layout = LGF_GRAY; bh.csx = 0; bh.depth = 12;
      CHECK(!lgf_layout_valid(&bh), "12-bit refused"); }
    if (!fails) printf("lgf container: all checks passed\n");
    return fails != 0;
}
