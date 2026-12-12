/* .lgf container: write with keyframes every 7 frames, reopen, check the index, decode from every keyframe, and
   check that cut and damaged files end cleanly; every layout (RGB, YUV444, PLANAR 4:2:0 / 4:2:2 / 4:1:1, GRAY) round
   trips exactly at odd sizes; version-1 headers read as RGB; invalid layouts and damaged planar records are refused */
#include "lgf.h"
#include "logos_pack.h"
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
      v1[8] = 3; for (int i = 0; i < 4; i++) v1[60 + i] = (uint8_t)(lgf_crc32(v1, 60) >> 8 * i);
      CHECK(!lgf_get_header(v1, &h), "future version refused"); }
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
    if (!fails) printf("lgf container: all checks passed\n");
    return fails != 0;
}
