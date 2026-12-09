/* lp_mx — matrix benchmark for every logos_pack iteration. Uses only the API all versions share
 * (lp_create_cfg / lp_encode / lp_decode / lp_destroy / lp_max_frame_bytes), so each saved version's
 * logos_pack.c links against it unchanged (compiled with the current header: newer lp_config fields are
 * simply not read by older versions).
 * usage: lp_mx file.rgb W H frames hist slices threads no_pcorr
 * prints: bytes raw_bytes enc_seconds dec_seconds(best of 2 timed passes; a first pass verifies) exact(PASS/FAIL)
 *         enc_mem_MB dec_mem_MB (growth of peak RSS while the encoder / decoder ran: the codec's own working set,
 *         input frames and output buffers are already resident before). Decoding runs in a forked child, whose peak
 *         RSS starts at the parent's current RSS (encoder freed), so the decoder's working set is not hidden under the
 *         encoder's larger peak.
 *         then, on versions that have them (weak symbols, so older versions still link): dec_counted_MiB (the decoder's
 *         own counted allocation, lp_mem_used, after the last frame) key_hist key_panel (what the keyframe declares:
 *         the encoder's choice after memory shaping); "- - -" otherwise.
 * env: LP_PANEL (0 default, -1 off, n), LP_VMAP, LP_MEM = memory limit in MiB for both sides (0 = none). */
#include "logos_pack.h"
#include <stdio.h>
#include <stdlib.h>
#ifndef LP_MX_FAST
#define LP_MX_FAST 0 /* encoder fast level (preset variants: -DLP_MX_FAST=n) */
#endif
#include <string.h>
#include <time.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#pragma weak lp_mem_used
#pragma weak lp_frame_info
static double maxrss_mb(void) { struct rusage r; getrusage(RUSAGE_SELF, &r); return r.ru_maxrss / 1024.0; }
static double now(void) { struct timespec t; timespec_get(&t, TIME_UTC); return t.tv_sec + t.tv_nsec * 1e-9; }

int main(int argc, char **argv) {
    if (argc < 9) { fprintf(stderr, "usage: %s file.rgb W H frames hist slices threads no_pcorr\n", argv[0]); return 2; }
    const int w = atoi(argv[2]), h = atoi(argv[3]);
    int n = atoi(argv[4]);
    const size_t fb = (size_t)w * h * 3;
    FILE *fp = fopen(argv[1], "rb");
    if (!fp) { perror("open"); return 1; }
    uint8_t *frames = malloc(fb * n);
    n = (int)fread(frames, fb, n, fp);
    fclose(fp);
    /* smoke test: LP_OVL="f0 f1 x y size value [k step chmask]" paints k size x size squares (side by side) of
       values value, value + step, ... into the channels of chmask (default 1 square, all channels) in frames f0..f1
       (region isolation: what a small region outside the clip's value set costs the rest of the stream) */
    if (getenv("LP_OVL")) {
        int f0, f1, ox, oy, os, ov, ok = 1, ostep = 0, och = 7, vl[256], nvl = 0;
        for (const char *v = getenv("LP_OVLV"); v && nvl < 256 && *v;) { char *e; vl[nvl] = (int)strtol(v, &e, 10); if (e == v) break; nvl++; v = e; }
        if (sscanf(getenv("LP_OVL"), "%d %d %d %d %d %d %d %d %d", &f0, &f1, &ox, &oy, &os, &ov, &ok, &ostep, &och) >= 6)
            for (int i = f0; i <= f1 && i < n; i++)
                for (int q = 0; q < ok; q++)
                    for (int y = oy; y < oy + os && y < h; y++)
                        for (int x = ox + q * os; x < ox + (q + 1) * os && x < w; x++)
                            for (int ch = 0; ch < 3; ch++)
                                if (och >> ch & 1) frames[fb * i + ((size_t)y * w + x) * 3 + ch] = (uint8_t)(q < nvl ? vl[q] : ov + q * ostep); /* LP_OVLV: explicit values */
    }
    const size_t cap = lp_max_frame_bytes(w, h);
    uint8_t *enc = malloc(cap * n), *dec = malloc(fb);
    size_t *len = malloc(sizeof(size_t) * n), total = 0;
    lp_config cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.search_range = 8; cfg.global_range = 64; cfg.fast = LP_MX_FAST;
    cfg.hist = atoi(argv[5]); cfg.slices = atoi(argv[6]); cfg.threads = atoi(argv[7]); cfg.no_pcorr = atoi(argv[8]);
#ifdef LP_MX_VMAP
    cfg.vmap = LP_MX_VMAP; /* v0.10: 0 trial (default), 1 always, -1 off (preset variants are separate binaries) */
#endif
    if (getenv("LP_VMAP")) cfg.vmap = atoi(getenv("LP_VMAP"));
    if (getenv("LP_PANEL")) cfg.panel = atoi(getenv("LP_PANEL")); /* 0 default 16, -1 off */
#ifdef LP_MEM_DEFAULT
    if (getenv("LP_MEM")) { const long mb = atol(getenv("LP_MEM")); cfg.mem_limit = mb > 0 ? (size_t)mb << 20 : SIZE_MAX; }
#endif
    lp_ctx *e = lp_create_cfg(w, h, &cfg);
    if (!e) { fprintf(stderr, "create failed\n"); return 1; }
    memset(dec, 0, fb); /* enc not pre-touched: only the bytes written become resident (a cap x n memset doubled RSS) */
    const double m0 = maxrss_mb();
    double t0 = now();
    for (int i = 0; i < n; i++) { len[i] = lp_encode(e, frames + fb * i, enc + total, NULL); total += len[i]; }
    const double te = now() - t0;
    const double m1 = maxrss_mb();
    lp_destroy(e);
    fflush(stdout);
    const pid_t pid = fork();
    if (pid > 0) { int st = 0; waitpid(pid, &st, 0); return WIFEXITED(st) ? WEXITSTATUS(st) : 1; }
    const double m1d = maxrss_mb();
    double td = 1e30, dmem = -1; int ok = 1;
    for (int rep = 0; rep < 3; rep++) { /* pass 0 verifies (untimed), passes 1-2 timed, best kept */
        lp_ctx *d = lp_create_cfg(w, h, &cfg);
        size_t off = 0;
        t0 = now();
        for (int i = 0; i < n; i++) {
            if (lp_decode(d, enc + off, len[i], dec) != len[i]) ok = 0; /* returns bytes consumed */
            if (rep == 0 && memcmp(dec, frames + fb * i, fb)) ok = 0;
            off += len[i];
        }
        const double t = now() - t0;
        if (rep > 0 && t < td) td = t;
        if (lp_mem_used) dmem = lp_mem_used(d) / 1048576.0;
        lp_destroy(d);
    }
    const double m2 = maxrss_mb();
    printf("%zu %zu %.4f %.4f %s %.1f %.1f", total, fb * n, te, td, ok ? "PASS" : "FAIL", m1 - m0, m2 - m1d);
    lp_frameinfo fi;
    if (lp_mem_used && lp_frame_info && lp_frame_info(enc, len[0], &fi) == 1) printf(" %.1f %d %d\n", dmem, fi.hist, fi.panel);
    else printf(" - - -\n");
    return 0;
}
