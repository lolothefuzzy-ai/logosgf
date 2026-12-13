#define _POSIX_C_SOURCE 200809L
/* Cut gate measurement: frames from several 10-bit 4:4:4 y4m clips (same size) in sequence. Per frame: base record bytes
   (the 8-bit codec of the top 8 bits, via the lgf 10-bit codec), low pair bits without and with a restart (same state
   before), and the low pair's own signal (bits per sample of the frame relative to the frame before).
   Usage: lowpair4_cut W H clip.y4m:first:count ... (spec §77)
   Build (from logos_pack): cc -O2 -march=native -Iinclude tests/bench/scripts/lowpair4_cut.c src/*.c -lm -lpthread */
#include "lgf.h"
#include "lowpair4.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int readf(const char *path, int idx, uint16_t *b, size_t n) {
    FILE *f = fopen(path, "rb"); char line[512]; if (!f || !fgets(line, sizeof line, f)) return 0;
    for (int t = 0; t <= idx; t++) { if (!fgets(line, sizeof line, f) || fread(b, 2, n * 3, f) != n * 3) { fclose(f); return 0; } }
    fclose(f); return 1;
}
int main(int argc, char **argv) {
    if (argc < 4) return 9;
    const uint32_t W = atoi(argv[1]), H = atoi(argv[2]); const size_t n = (size_t)W * H;
    lgf_header hd; memset(&hd, 0, sizeof hd); hd.width = W; hd.height = H; hd.fps_num = 25; hd.fps_den = 1; hd.layout = LGF_YUV444; hd.depth = 10; hd.matrix = hd.primaries = hd.transfer = hd.range = 2;
    lgf_codec *c = lgf_codec_create(&hd, NULL); uint8_t *rec = malloc(lgf_codec_frame_cap(c));
    uint16_t *b = malloc(n * 6); uint8_t *hi = malloc(n), *lo = malloc(n), *o = malloc(lowpair4_cap(W, H));
    lowpair4 *E[3], *T[3]; for (int p = 0; p < 3; p++) { E[p] = lowpair4_create(W, H); T[p] = lowpair4_create(W, H); }
    int t = 0; size_t prevbase = 0; double prevbps = 0; size_t keepall = 0, bestall = 0, cutall = 0; int since = 0;
    for (int a = 3; a < argc; a++) {
        char path[512]; int first, count; if (sscanf(argv[a], "%511[^:]:%d:%d", path, &first, &count) != 3) return 8;
        for (int k = 0; k < count; k++, t++) {
            if (!readf(path, first + k, b, n)) return 7;
            const size_t L = lgf_codec_encode(c, (const uint8_t *)b, t == 0, rec); if (!L) return 6;
            const size_t base = (size_t)rec[0] | (size_t)rec[1] << 8 | (size_t)rec[2] << 16 | (size_t)rec[3] << 24;
            size_t keep = 0, rs = 0;
            const int forced = t == 0 || since >= 8;
            for (int p = 0; p < 3; p++) {
                for (size_t i = 0; i < n; i++) { hi[i] = (uint8_t)(b[p * n + i] >> 2); lo[i] = b[p * n + i] & 3; }
                lowpair4_copy(T[p], E[p]);
                rs += lowpair4_encode(T[p], hi, lo, 1, o);
                if (!forced) keep += lowpair4_encode(E[p], hi, lo, 0, o); else keep = rs;
            }
            const int cut = rs < keep;
            /* follow the enumeration: state of the chosen way */
            if (cut || forced) { for (int p = 0; p < 3; p++) lowpair4_copy(E[p], T[p]); since = 1; } else since++;
            const double bps = 8.0 * (forced ? rs : keep) / (3.0 * n);
            printf("{\"t\":%d,\"src\":\"%s\",\"base\":%zu,\"base_ratio\":%.3f,\"lp_keep\":%zu,\"lp_restart\":%zu,\"restart_gain\":%.4f,\"keep_bps_ratio\":%.3f,\"chosen\":\"%s\"}\n",
                   t, path, base, prevbase ? (double)base / prevbase : 0, keep, rs, forced ? 0 : 1 - (double)rs / keep, prevbps > 0 ? bps / prevbps : 0, forced ? "forced" : cut ? "restart" : "keep");
            keepall += forced ? rs : keep; bestall += forced ? rs : (cut ? rs : keep); cutall += 0;
            prevbase = base; prevbps = 8.0 * (cut || forced ? rs : keep) / (3.0 * n);
        }
    }
    printf("{\"total_keep\":%zu,\"total_enum\":%zu,\"gain\":%.4f}\n", keepall, bestall, 1 - (double)bestall / keepall);
    return 0;
}
