#!/usr/bin/env python3
"""GPU split points (spec §82): how many independent decode units a frame has for a given checkpoint interval, and
what the checkpoint metadata costs. Contexts reset at every 4-tile group and the model tables are fixed for a frame,
so between groups only the rANS states and the two stream offsets carry over: a checkpoint (8 states x 4 B + MSB and
LSB offsets, 3 B each = 38 B) lets a decoder start at that group (Recoil-style split metadata; the bitstream itself
is unchanged). Builds a patched copy of TREE that logs the groups decoded per slice per frame, decodes each file,
and writes per file and interval G (groups between checkpoints, or 'slice' = slice starts only, as today): units per
frame (mean and largest frame) and the metadata as % of the file.
Usage: s1_gpu_units.py TREE OUT.jsonl FILE.lgf..."""
import json, math, os, shutil, subprocess, sys, tempfile
tree, out, files = sys.argv[1], sys.argv[2], sys.argv[3:]
here = os.path.dirname(os.path.abspath(__file__)); d = tempfile.mkdtemp()
for sub in ('src', 'include'): shutil.copytree(os.path.join(tree, sub), os.path.join(d, sub))
p = os.path.join(d, 'src', 'logos_pack.c'); s = open(p).read()
def rep(o, n):
    global s; assert s.count(o) == 1, o[:70]; s = s.replace(o, n)
rep('#include "logos_pack.h"', '#include "logos_pack.h"\n#include <stdio.h>\nstatic int gp_n[64], gp_s;')
rep('            j->ok = decode_group(c, cnt, &md, c->fres + base + g0, kk) && lsb_pass(&lr, c->fres + base + g0, kk);',
    '            __atomic_add_fetch(&gp_n[s], 1, __ATOMIC_RELAXED); if (s + 1 > gp_s) gp_s = s + 1;\n            j->ok = decode_group(c, cnt, &md, c->fres + base + g0, kk) && lsb_pass(&lr, c->fres + base + g0, kk);')
rep('    const size_t r = dec_frame(c, in, in_len, rgb, NULL, 0);', '''    for (int i = 0; i < 64; i++) gp_n[i] = 0;
    gp_s = 0;
    const size_t r = dec_frame(c, in, in_len, rgb, NULL, 0);
    fprintf(stderr, "F %zu", in_len); for (int i = 0; i < gp_s; i++) fprintf(stderr, " %d", gp_n[i]); fprintf(stderr, "\\n");''')
open(p, 'w').write(s)
exe = os.path.join(d, 'dt'); srcs = [os.path.join(d, 'src', f) for f in sorted(os.listdir(os.path.join(d, 'src'))) if f.endswith('.c')]
subprocess.check_call(['gcc', '-std=c11', '-O2', '-march=native', '-DLP_THREADS', '-w', '-I' + os.path.join(d, 'include'), os.path.join(here, 's1_dt.c')] + srcs + ['-o', exe, '-lm', '-lpthread'])
CK = 38; rows = []
for f in files:
    err = subprocess.run([exe, f, '1', '1'], capture_output=True, text=True).stderr
    fr = [(int(x[1]), [int(v) for v in x[2:]]) for x in (l.split() for l in err.splitlines()) if x and x[0] == 'F']
    tot = sum(b for b, _ in fr); base = sum(sum(1 for n in g if n > 0) for _, g in fr)
    for G in (1, 2, 4, 8, 16, 32, 64, 'slice'):
        per = [len(g) if G == 'slice' else sum(math.ceil(n / G) for n in g) for _, g in fr]
        rows.append({'file': os.path.basename(f), 'frames': len(fr), 'G': G, 'units_per_frame': round(sum(per) / len(fr), 1),
                     'groups_per_frame': round(sum(sum(g) for _, g in fr) / len(fr), 1), 'max_units_frame': max(per),
                     'overhead_pct': round(100 * max(sum(per) - base, 0) * CK / tot, 3), 'bytes_per_frame': round(tot / len(fr))})
open(out, 'w').write(''.join(json.dumps(r) + '\n' for r in rows)); print('wrote', out, len(rows))
