#!/usr/bin/env python3
"""Perfect-prefetch ceiling for the symbol lookup (spec §79). Writes a patched copy of a source tree to OUT_DIR
(never the tree): the group decoder gets two extra instantiations, selected per group. With LP_ORACLE=1 the first
codec created records every symbol of the group decoder per slice; every later codec replays them from that
sequential log (cursor in a register) instead of reading `slut`, so the symbol is known with no load on the
state's dependency chain: the most any prefetch of the lookup could give. Without LP_ORACLE the loop is unchanged.
Time with: LP_ORACLE=1 s1_bench.py TREE OUT_DIR OUT.jsonl FILE.lgf... (the unpatched tree ignores the variable;
s1_dt's first rep records and is not timed). Replay must decode the same pictures as the record pass: check with
--check FILE.lgf..., which builds a harness that hashes every rep. Usage: s1_oracle_probe.py TREE OUT_DIR [--check FILE...]"""
import os, shutil, subprocess, sys, tempfile
a = sys.argv[1:]; chk = []
if '--check' in a: i = a.index('--check'); chk = a[i + 1:]; a = a[:i]
tree, out = a
for sub in ('src', 'include'): shutil.copytree(os.path.join(tree, sub), os.path.join(out, sub))
p = os.path.join(out, 'src', 'logos_pack.c'); s = open(p).read()
def rep(o, n):
    global s; assert s.count(o) == 1, o[:70]; s = s.replace(o, n)
rep('#include "logos_pack.h"', '''#include "logos_pack.h"
#include <stdio.h>
#include <stdlib.h>
static int or_mode, or_rec, or_ninst; static _Thread_local int or_ts = -1;
static uint8_t *or_buf[64]; static size_t or_len[64], or_cap[64], or_pos[64];
static uint8_t *or_room(int t, size_t n) { while (or_len[t] + n > or_cap[t]) { or_cap[t] = or_cap[t] ? 2 * or_cap[t] : 1 << 20; or_buf[t] = realloc(or_buf[t], or_cap[t]); } return or_buf[t] + or_len[t]; }''')
rep('LP_INLINE int dsym(const lp_ctx *c, uint32_t (*cnt)[NS], uint32_t *x, const uint8_t **mpp, const uint8_t *end, int *bad, int ctx, const int checked) {',
    'LP_INLINE int dsym_o(const lp_ctx *c, uint32_t (*cnt)[NS], uint32_t *x, const uint8_t **mpp, const uint8_t *end, int *bad, int ctx, const int checked, uint8_t **op, const int orc) {')
rep('''    const int s = c->slut[ctx][sl];
    const uint8_t *mp = *mpp;''', '''    int s;
    if (orc == 2) s = *(*op)++;
    else { s = c->slut[ctx][sl]; if (orc == 1) *(*op)++ = (uint8_t)s; }
    const uint8_t *mp = *mpp;''')
rep('''    cnt[ctx][s]++;
    return s;
}''', '''    cnt[ctx][s]++;
    return s;
}
#define dsym(c, cnt, x, mpp, end, bad, ctx, checked) dsym_o(c, cnt, x, mpp, end, bad, ctx, checked, &orp, orc)''')
rep('LP_INLINE int decode_group_impl(const lp_ctx *c, uint32_t (*cnt)[NS], rd_t *d, uint8_t (*r)[3][TP], int k, const int checked) {',
    'LP_INLINE int decode_group_impl(const lp_ctx *c, uint32_t (*cnt)[NS], rd_t *d, uint8_t (*r)[3][TP], int k, const int checked, const int orc) {\n    uint8_t *orp = NULL;\n    if (orc == 1) orp = or_room(or_ts, (size_t)k * 3 * TP + 64); else if (orc == 2) orp = or_buf[or_ts] + or_pos[or_ts];')
rep('''    memcpy(d->x, x, sizeof x);
    d->p = mp;
    d->bad |= bad;
    return !d->bad;
}''', '''    memcpy(d->x, x, sizeof x);
    d->p = mp;
    d->bad |= bad;
    if (orc == 1) or_len[or_ts] = (size_t)(orp - or_buf[or_ts]); else if (orc == 2) or_pos[or_ts] = (size_t)(orp - or_buf[or_ts]);
    return !d->bad;
}
#undef dsym
#define dsym(c, cnt, x, mpp, end, bad, ctx, checked) dsym_o(c, cnt, x, mpp, end, bad, ctx, checked, NULL, 0)''')
rep('''    if (d->end - d->p >= 2 * k * (3 * TP + 48) + 8) return decode_group_impl(c, cnt, d, r, k, 0);
    return decode_group_impl(c, cnt, d, r, k, 1);''', '''    const int o = or_ts < 0 ? 0 : or_rec ? 1 : 2;
    if (o == 0) { if (d->end - d->p >= 2 * k * (3 * TP + 48) + 8) return decode_group_impl(c, cnt, d, r, k, 0, 0);
                  return decode_group_impl(c, cnt, d, r, k, 1, 0); }
    if (o == 1) return decode_group_impl(c, cnt, d, r, k, 1, 1);
    if (d->end - d->p >= 2 * k * (3 * TP + 48) + 8) return decode_group_impl(c, cnt, d, r, k, 0, 2);
    return decode_group_impl(c, cnt, d, r, k, 1, 2);''')
rep('    lp_ctx *c = (lp_ctx *)calloc(1, sizeof *c);', '''    { const char *e = getenv("LP_ORACLE"); or_mode = e ? atoi(e) : 0;
      if (or_mode) { or_rec = or_ninst++ == 0; for (int i = 0; i < 64; i++) or_pos[i] = 0; } }
    lp_ctx *c = (lp_ctx *)calloc(1, sizeof *c);''')
rep('''static void slice_decode(void *arg, int s) {
    slice_job *j = &((slice_job *)arg)[s];''', '''static void slice_decode(void *arg, int s) {
    slice_job *j = &((slice_job *)arg)[s];
    if (or_mode) or_ts = s;''')
rep('    if (c->rsync) rows_mark(c, j->r0, j->r1); /* also on failure', '    or_ts = -1;\n    if (c->rsync) rows_mark(c, j->r0, j->r1); /* also on failure')
open(p, 'w').write(s)
if chk:
    here = os.path.dirname(os.path.abspath(__file__)); d = tempfile.mkdtemp()
    h = open(os.path.join(here, 's1_dt.c')).read()
    o1 = '            if (rep == 0) for (size_t k'; assert h.count(o1) == 1; h = h.replace(o1, '            for (size_t k')
    o2 = 'if (rep == 0) { hs = hh; t = 1e9; }'; assert h.count(o2) == 1
    h = h.replace(o2, 'if (rep == 0) { hs = hh; t = 1e9; } else printf("replay %s\\n", hh == hs ? "same" : "DIFFERS");')
    open(os.path.join(d, 'dt.c'), 'w').write(h); exe = os.path.join(d, 'dt')
    srcs = [os.path.join(out, 'src', f) for f in sorted(os.listdir(os.path.join(out, 'src'))) if f.endswith('.c')]
    subprocess.check_call(['gcc', '-std=c11', '-O2', '-march=native', '-DLP_THREADS', '-w', '-I' + os.path.join(out, 'include'), os.path.join(d, 'dt.c')] + srcs + ['-o', exe, '-lm', '-lpthread'])
    for f in chk:
        for t in ('1', '4'):
            r = subprocess.run([exe, f, t, '3'], env=dict(os.environ, LP_ORACLE='1'), capture_output=True, text=True).stdout
            print(os.path.basename(f), 't' + t, 'replay same' if r.count('replay same') == 2 else 'REPLAY DIFFERS')
