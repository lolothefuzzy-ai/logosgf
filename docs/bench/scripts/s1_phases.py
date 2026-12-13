#!/usr/bin/env python3
"""S1 phase timing (spec §78): copies a source tree (the S1 build) to a temp dir, adds wall-clock timers to the copy
(never to the tree), builds it with a small driver and prints ms per frame for: frame setup before the slices (CRC,
skip map, tables), the slice phase (wall, and the sum of the slice jobs' own times: busy share of the threads), the
model update, the tile-store update split into hash / table / copy passes, and the panel swap.
--warm keeps one codec for all reps (lgf_codec_reset between them): the store's pages are already mapped, which
separates first-touch page faults from the copy itself. Usage: s1_phases.py TREE FILE.lgf... [--threads T] [--warm]"""
import os, shutil, subprocess, sys, tempfile
a = sys.argv[1:]; warm = '--warm' in a; a = [x for x in a if x != '--warm']
T = 4
if '--threads' in a: i = a.index('--threads'); T = int(a[i + 1]); del a[i:i + 2]
tree, files = a[0], a[1:]
d = tempfile.mkdtemp(); shutil.copytree(os.path.join(tree, 'src'), os.path.join(d, 'src')); shutil.copytree(os.path.join(tree, 'include'), os.path.join(d, 'include'))
p = os.path.join(d, 'src', 'logos_pack.c'); s = open(p).read()
def rep(old, new):
    global s
    assert s.count(old) == 1, old[:70]; s = s.replace(old, new)
rep('#define HJOBS 16', '''#include <time.h>
double lp_ph_t[16]; static double ph_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
#ifdef LP_THREADS
static pthread_mutex_t ph_mu = PTHREAD_MUTEX_INITIALIZER;
#endif
#define HJOBS 16''')
rep('''    hist_job H = {c, buf, skipbytes, skipbits, 0, 0};
    pool_run(c->pool, hist_hash_job, &H, HJOBS);''', '''    hist_job H = {c, buf, skipbytes, skipbits, 0, 0};
    const double H0 = ph_now();
    pool_run(c->pool, hist_hash_job, &H, HJOBS);
    const double H1 = ph_now(); lp_ph_t[6] += H1 - H0;''')
rep('''    pool_run(c->pool, hist_copy_job, &H, HJOBS);
}''', '''    const double H2 = ph_now(); lp_ph_t[7] += H2 - H1;
    pool_run(c->pool, hist_copy_job, &H, HJOBS);
    lp_ph_t[8] += ph_now() - H2; lp_ph_t[9] += n; lp_ph_t[10] += m;
}''')
rep('static void slice_decode(void *arg, int s) {\n', 'static void slice_decode(void *arg, int s) {\n    const double PT0 = ph_now();\n')
rep('''    if (c->rsync) rows_mark(c, j->r0, j->r1); /* also on failure: nothing waits forever (the frame is rejected) */''',
    '''    if (c->rsync) rows_mark(c, j->r0, j->r1); /* also on failure: nothing waits forever (the frame is rejected) */
    { const double dd = ph_now() - PT0;
#ifdef LP_THREADS
      pthread_mutex_lock(&ph_mu); lp_ph_t[2] += dd; pthread_mutex_unlock(&ph_mu);
#else
      lp_ph_t[2] += dd;
#endif
    }''')
rep('''static size_t dec_frame(lp_ctx *c, const uint8_t *in, size_t in_len, uint8_t *rgb, lp_batch *B, int bi) {
    const int ntiles = c->tx * c->ty;''', '''static size_t dec_frame(lp_ctx *c, const uint8_t *in, size_t in_len, uint8_t *rgb, lp_batch *B, int bi) {
    const int ntiles = c->tx * c->ty; const double F0 = ph_now();''')
rep('''    pool_run(c->pool, slice_decode, jobs, S);
    c->rsync = 0;''', '''    const double F1 = ph_now(); lp_ph_t[0] += F1 - F0;
    pool_run(c->pool, slice_decode, jobs, S);
    const double F2 = ph_now(); lp_ph_t[1] += F2 - F1;
    c->rsync = 0;''')
rep('''    if (!(in[3] & 0x40)) hist_update(c, c->cur, NULL, skipmap);
    pan_swap(c, key, idx, live);''', '''    const double F3 = ph_now(); lp_ph_t[3] += F3 - F2;
    if (!(in[3] & 0x40)) hist_update(c, c->cur, NULL, skipmap);
    const double F4 = ph_now(); lp_ph_t[4] += F4 - F3;
    pan_swap(c, key, idx, live);
    lp_ph_t[5] += ph_now() - F4;''')
open(p, 'w').write(s)
drv = os.path.join(d, 'drv.c')
open(drv, 'w').write(r'''#define _POSIX_C_SOURCE 200809L
#include "lgf.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
extern double lp_ph_t[16];
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
int main(int argc, char **argv) {
    FILE *f = fopen(argv[1], "rb"); lgf_header h; lgf_reader *rd = lgf_open_read(f, &h); if (!rd) return 1;
    uint8_t **rec = NULL; size_t *len = NULL; int n = 0, key, r; uint8_t *fr; size_t L;
    while ((r = lgf_next(rd, &fr, &L, &key)) == 1) { rec = realloc(rec, (n + 1) * sizeof *rec); len = realloc(len, (n + 1) * sizeof *len); rec[n] = malloc(L); memcpy(rec[n], fr, L); len[n] = L; n++; }
    lp_config cfg; memset(&cfg, 0, sizeof cfg); cfg.threads = atoi(argv[2]); cfg.mem_limit = (size_t)1 << 31; const int warm = atoi(argv[3]);
    uint8_t *pic = malloc(lgf_picture_bytes(&h)); double best = 1e9, bt[16]; lgf_codec *c = NULL;
    for (int rep = 0; rep < 5; rep++) {
        if (!warm || !c) c = lgf_codec_create(&h, &cfg); else lgf_codec_reset(c);
        memset(lp_ph_t, 0, sizeof lp_ph_t);
        const double t0 = now(); for (int i = 0; i < n; i++) lgf_codec_decode(c, rec[i], len[i], pic);
        const double t = now() - t0; if (rep && t < best) { best = t; memcpy(bt, lp_ph_t, sizeof bt); }
        if (!warm) { lgf_codec_destroy(c); c = NULL; }
    }
    const double k = 1e3 / n, T = atoi(argv[2]);
    printf("{\"file\": \"%s\", \"threads\": %d, \"warm\": %d, \"total_ms\": %.2f, \"setup_ms\": %.2f, \"slices_ms\": %.2f, \"slice_jobs_ms\": %.2f, "
           "\"busy\": %.2f, \"model_ms\": %.3f, \"store_ms\": %.2f, \"store_hash_ms\": %.2f, \"store_table_ms\": %.2f, \"store_copy_ms\": %.2f, "
           "\"pan_ms\": %.3f, \"tiles\": %.0f, \"inserted\": %.0f}\n", strrchr(argv[1], '/') ? strrchr(argv[1], '/') + 1 : argv[1], (int)T, warm,
           best * k, bt[0] * k, bt[1] * k, bt[2] * k, bt[2] / (bt[1] * T), bt[3] * k, bt[4] * k, bt[6] * k, bt[7] * k, bt[8] * k, bt[5] * k, bt[9] / n, bt[10] / n);
    return 0;
}
''')
exe = os.path.join(d, 'phases'); srcs = [os.path.join(d, 'src', x) for x in sorted(os.listdir(os.path.join(d, 'src'))) if x.endswith('.c')]
subprocess.check_call(['gcc', '-std=c11', '-D_POSIX_C_SOURCE=200809L', '-O3', '-march=native', '-DLP_THREADS', '-I' + os.path.join(d, 'include'), drv] + srcs + ['-o', exe, '-lm', '-lpthread'])
for f in files: subprocess.call([exe, f, str(T), '1' if warm else '0'])
shutil.rmtree(d)
