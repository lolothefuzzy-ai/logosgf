/* .lgf container: write with keyframes every 7 frames, reopen, check the index, decode from every keyframe, and
   check that cut and damaged files end cleanly */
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
    lgf_writer *wr = lgf_open_write(f, W, H, 25, 1);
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
    fclose(g); fclose(f); free(all); free(src); free(enc); free(dec);
    if (!fails) printf("lgf container: all checks passed\n");
    return fails != 0;
}
