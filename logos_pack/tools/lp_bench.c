/* lp_bench <raw rgb24 file> <width> <height> [frames]
 * Encodes+decodes all frames, verifies bit-exact, reports ratio and 1-thread speed. */
#include "logos_pack.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now(void) { struct timespec t; timespec_get(&t, TIME_UTC); return t.tv_sec + t.tv_nsec * 1e-9; }

int main(int argc, char **argv) {
    if (argc < 4) { fprintf(stderr, "usage: %s file.rgb W H [frames] [fast|fast2]   (env LP_ETHREADS / LP_THREADS = encoder / decoder threads, LP_SLICES = slices, LP_BATCH = k: frame-parallel batches of k frames)\n", argv[0]); return 2; }
    int w = atoi(argv[2]), h = atoi(argv[3]);
    size_t fb = (size_t)w * h * 3;
    FILE *fp = fopen(argv[1], "rb");
    if (!fp) { perror("open"); return 1; }
    fseek(fp, 0, SEEK_END); long sz = ftell(fp); fseek(fp, 0, SEEK_SET);
    int n = (int)(sz / (long)fb);
    if (argc > 4 && atoi(argv[4]) < n) n = atoi(argv[4]);
    uint8_t *frames = malloc(fb * n);
    if (!frames || fread(frames, fb, n, fp) != (size_t)n) { fprintf(stderr, "read failed\n"); return 1; }
    fclose(fp);

    size_t cap = lp_max_frame_bytes(w, h);
    uint8_t *enc = malloc(cap * n), *dec = malloc(fb);
    size_t *len = malloc(sizeof(size_t) * n);
    lp_config cfg = {8, 64, argc > 5 ? (!strcmp(argv[5], "fast2") ? 2 : !strcmp(argv[5], "fast")) : 0, 0, 1, 0, 0, 0, 0, 0};
    const char *th = getenv("LP_THREADS"), *eth = getenv("LP_ETHREADS");
    cfg.threads = eth ? atoi(eth) : 1;
    if (getenv("LP_SLICES")) cfg.slices = atoi(getenv("LP_SLICES"));
    if (getenv("LP_HIST")) cfg.hist = atoi(getenv("LP_HIST"));
    if (getenv("LP_NOPC")) cfg.no_pcorr = 1;
    if (getenv("LP_VMAP")) cfg.vmap = atoi(getenv("LP_VMAP")); /* -1 off, 1 always */
    if (getenv("LP_PANEL")) cfg.panel = atoi(getenv("LP_PANEL")); /* -1 off, 0 default 16 */
    lp_config dcfg = cfg;
    dcfg.threads = th ? atoi(th) : 1;
    lp_ctx *e = lp_create_cfg(w, h, &cfg), *d = lp_create_cfg(w, h, &dcfg);
    lp_stats st, tot = {0};
    size_t total = 0, off = 0;
    /* LP_BATCH=k: frame-parallel batches of k frames (lp_encode_frames / lp_decode_frames) */
    const int batch = getenv("LP_BATCH") ? atoi(getenv("LP_BATCH")) : 0;
    lp_stats *bst = batch ? calloc((size_t)batch, sizeof *bst) : NULL;
    const uint8_t **bin = batch ? malloc((size_t)batch * sizeof *bin) : NULL;
    uint8_t **bout = batch ? malloc((size_t)batch * sizeof *bout) : NULL;
    uint8_t *bdec = batch ? malloc(fb * (size_t)batch) : NULL;
    if (bdec) memset(bdec, 0, fb * (size_t)batch); /* pre-fault: the serial path reuses one warm buffer */
    double t0 = now();
    for (int i = 0; i < n; i++) {
        if (batch) {
            if (i % batch == 0) {
                const int k = n - i < batch ? n - i : batch;
                size_t o = off;
                for (int j = 0; j < k; j++) { bin[j] = frames + fb * (i + j); bout[j] = enc + o; o += cap; }
                lp_encode_frames(e, bin, k, bout, len + i, bst);
                for (int j = 0; j < k; j++) { /* compact */
                    memmove(enc + off, bout[j], len[i + j]);
                    bout[j] = enc + off; off += len[i + j];
                }
                off -= 0;
            }
            st = bst[i % batch]; total += len[i];
        } else {
        len[i] = lp_encode(e, frames + fb * i, enc + off, &st);
        off += len[i]; total += len[i];
        }
        tot.tiles += st.tiles; tot.skipped += st.skipped;
        for (int k = 0; k < 8; k++) tot.kind_hist[k] += st.kind_hist[k];
        tot.cc_tiles += st.cc_tiles;
        tot.side_bytes += st.side_bytes; tot.header_bytes += st.header_bytes;
        tot.width_bytes += st.width_bytes; tot.payload_bytes += st.payload_bytes;
        for (int k = 0; k < 16; k++) tot.mode_hist[k] += st.mode_hist[k];
    }
    double te = now() - t0;
    if (getenv("LP_DUMPLEN")) { for (int i = 0; i < n; i++) fprintf(stderr, "%zu ", len[i]); fprintf(stderr, "\n"); }
    off = 0; int bad = 0;
    double td = 0;
    if (batch) {
        lp_ctx *sd = lp_create_cfg(w, h, &cfg); /* cross-check: the serial decoder on the same stream */
        size_t o2 = 0;
        for (int i = 0; i < n; i++) {
            size_t m = lp_decode(sd, enc + o2, len[i], dec);
            if (m != len[i] || memcmp(dec, frames + fb * i, fb)) { bad++; fprintf(stderr, "serial decode of batch stream: frame %d bad\n", i); }
            o2 += len[i];
        }
        lp_destroy(sd);
        for (int i = 0; i < n; i += batch) {
            const int k = n - i < batch ? n - i : batch;
            size_t o = off;
            for (int j = 0; j < k; j++) { bin[j] = enc + o; o += len[i + j]; bout[j] = bdec + fb * j; }
            double a = now();
            int okn = lp_decode_frames(d, bin, len + i, k, bout);
            td += now() - a;
            if (okn != k) { bad++; fprintf(stderr, "batch decode: %d of %d ok at %d\n", okn, k, i); }
            for (int j = 0; j < k; j++) if (memcmp(bout[j], frames + fb * (i + j), fb)) { bad++; fprintf(stderr, "batch decode: frame %d differs\n", i + j); }
            off = o;
        }
    }
    for (int i = 0; i < n && !batch; i++) {
        double a = now();
        size_t m = getenv("LP_DAMAGE") ? lp_decode_damage(d, enc + off, len[i], dec) : lp_decode(d, enc + off, len[i], dec);
        td += now() - a;
        if (m != len[i] || memcmp(dec, frames + fb * i, fb)) bad++;
        off += len[i];
    }
    double raw = (double)fb * n;
    printf("frames %d  %dx%d  raw %.1f MiB -> %.2f MiB  ratio %.1f:1  (%.3f bits/byte)\n",
           n, w, h, raw / 1048576, total / 1048576.0, raw / total, 8.0 * total / raw);
    { size_t o2 = 0; int noins = 0; for (int i = 0; i < n; i++) { noins += (enc[o2 + 3] >> 6) & 1; o2 += len[i]; }
      if (enc[3] >> 1 & 31) printf("history: store 2^%d tiles, frames without store update %d of %d\n", enc[3] >> 1 & 31, noins, n); }
    printf("skip tiles %.1f%%   bit-exact: %s\n", 100.0 * tot.skipped / tot.tiles, bad ? "FAIL" : "PASS");
    printf("1T encode %.1f fps (%.0f MB/s)   1T decode %.1f fps (%.0f MB/s)\n",
           n / te, raw / te / 1e6, n / td, raw / td / 1e6);
    const char *ops[] = {"MED", "LEFT", "TSUB", "TXOR"}, *sh[] = {"row", "col", "4x4", "8x2"};
    unsigned nonskip;
    const char *kinds[] = {"CODED", "COPY(cand)", "MCRES(cand)", "COPY(mv)", "MCRES(mv)", "SKIP", "-", "HIST"};
    printf("tile kinds:");
    for (int k = 0; k < 8; k++) if (k != 6) printf(" %s %.1f%%", kinds[k], 100.0 * tot.kind_hist[k] / tot.tiles);
    printf("  [cross-channel %.1f%% of tiles]", 100.0 * tot.cc_tiles / tot.tiles);
    printf("\nbyte share: frame+skipmap %.1f%%  tile headers %.1f%%  MSB(rANS) %.1f%%  LSB(raw) %.1f%%",
           100.0 * tot.side_bytes / total, 100.0 * tot.header_bytes / total, 100.0 * tot.width_bytes / total, 100.0 * tot.payload_bytes / total);
    printf("\nlast frame global vectors G0 (%d,%d) G1 (%d,%d)\n", st.g0x, st.g0y, st.g1x, st.g1y);
    nonskip = tot.kind_hist[0];
    printf("CODED tile header nibbles:");
    for (int k = 0; k < 16; k++)
        if (tot.mode_hist[k]) printf(" %s/%s %.0f%%", ops[k >> 2], sh[k & 3], 100.0 * tot.mode_hist[k] / nonskip);
    printf("\n");
    return bad != 0;
}
