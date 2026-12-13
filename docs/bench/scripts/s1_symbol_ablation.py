#!/usr/bin/env python3
"""Per-symbol cost breakdown of the group decoder (spec §80). Builds on s1_oracle_probe.py: writes its patched tree
to OUT_DIR, then adds replay levels, each a separate compiled copy of the group loop. LP_ORACLE=L selects:
  1  replay symbols from the log (no slut read)
  3  1 + no rANS state update or refill
  4  3 + no count update (the context is then unused and the compiler drops it)
  5  the whole group's output copied from a log (the group decoder does nothing)
Replayed symbols do not depend on the model, so every level decodes the same pictures (check with --check, as in
s1_oracle_probe.py). Time each level against the unpatched tree: LP_ORACLE=L s1_bench.py TREE OUT_DIR OUT.jsonl ...
Usage: s1_symbol_ablation.py TREE OUT_DIR [--check FILE...]"""
import os, subprocess, sys
here = os.path.dirname(os.path.abspath(__file__))
a = sys.argv[1:]; chk = []
if '--check' in a: i = a.index('--check'); chk = a[i + 1:]; a = a[:i]
tree, out = a
subprocess.check_call([sys.executable, os.path.join(here, 's1_oracle_probe.py'), tree, out])
p = os.path.join(out, 'src', 'logos_pack.c'); s = open(p).read()
def rep(o, n):
    global s; assert s.count(o) == 1, o[:70]; s = s.replace(o, n)
rep('    if (orc == 2) s = *(*op)++;', '    if (orc >= 2) s = *(*op)++;')
rep('    X = (uint32_t)(cu[s + 1] - cu[s]) * (X >> PSCALE) + sl - cu[s];', '    if (orc < 3) {\n    X = (uint32_t)(cu[s + 1] - cu[s]) * (X >> PSCALE) + sl - cu[s];')
rep('    *mpp = mp; *x = X;\n    cnt[ctx][s]++;', '    *mpp = mp; *x = X;\n    }\n    if (orc < 4) cnt[ctx][s]++;')
rep('else if (orc == 2) or_pos', 'else if (orc >= 2) or_pos')
rep('else if (orc == 2) orp', 'else if (orc >= 2) orp')
rep('static uint8_t *or_buf[64];', 'static uint8_t *or_rb[64]; static size_t or_rl[64], or_rc[64], or_rp5[64];\nstatic uint8_t *or_buf[64];')
rep('    const int o = or_ts < 0 ? 0 : or_rec ? 1 : 2;', '''    const int o = or_ts < 0 ? 0 : or_rec ? 1 : 2;
    if (o == 1) { const int ok = decode_group_impl(c, cnt, d, r, k, 1, 1); const int t = or_ts; const size_t n = (size_t)k * sizeof *r;
        while (or_rl[t] + n > or_rc[t]) { or_rc[t] = or_rc[t] ? 2 * or_rc[t] : 1 << 22; or_rb[t] = realloc(or_rb[t], or_rc[t]); }
        memcpy(or_rb[t] + or_rl[t], r, n); or_rl[t] += n; return ok; }
    if (o == 2 && or_mode == 5) { const int t = or_ts; const size_t n = (size_t)k * sizeof *r; memcpy(r, or_rb[t] + or_rp5[t], n); or_rp5[t] += n; return 1; }
    if (o == 2 && or_mode == 3) return decode_group_impl(c, cnt, d, r, k, 0, 3);
    if (o == 2 && or_mode == 4) return decode_group_impl(c, cnt, d, r, k, 0, 4);''')
rep('for (int i = 0; i < 64; i++) or_pos[i] = 0;', 'for (int i = 0; i < 64; i++) or_pos[i] = or_rp5[i] = 0;')
open(p, 'w').write(s)
if chk:
    import tempfile
    d = tempfile.mkdtemp(); h = open(os.path.join(here, 's1_dt.c')).read()
    h = h.replace('            if (rep == 0) for (size_t k', '            for (size_t k').replace('if (rep == 0) { hs = hh; t = 1e9; }', 'if (rep == 0) { hs = hh; t = 1e9; } else printf("replay %s\\n", hh == hs ? "same" : "DIFFERS");')
    open(os.path.join(d, 'dt.c'), 'w').write(h); exe = os.path.join(d, 'dt')
    srcs = [os.path.join(out, 'src', f) for f in sorted(os.listdir(os.path.join(out, 'src'))) if f.endswith('.c')]
    subprocess.check_call(['gcc', '-std=c11', '-O2', '-march=native', '-DLP_THREADS', '-w', '-I' + os.path.join(out, 'include'), os.path.join(d, 'dt.c')] + srcs + ['-o', exe, '-lm', '-lpthread'])
    for lv in ('1', '3', '4', '5'):
        for f in chk:
            r = subprocess.run([exe, f, '1', '3'], env=dict(os.environ, LP_ORACLE=lv), capture_output=True, text=True).stdout
            print('level', lv, os.path.basename(f), 'replay same' if r.count('replay same') == 2 else 'REPLAY DIFFERS')
