#!/usr/bin/env python3
"""LUT-hotness probes on the S1 decoder (spec §79). Copies a source tree three times, patches each copy (never the
tree) and times it against the unpatched tree with s1_bench.py (same harness, alternating rounds, DT_FMIN=1):
  hugectx  the decoder context (797 KiB, holds the 712 KiB symbol table slut) 2 MiB-aligned + MADV_HUGEPAGE (Linux)
  pin      pool worker i pinned to CPU (i + 1) mod ncpu (pthread_setaffinity_np); the caller is left free
  hotlut   two-level symbol lookup: per context, 64 one-byte blocks (symbol | bit 7 = block holds more than one);
           a single-symbol block answers from this 11 KiB table, a mixed block falls back to slut
Every variant must decode the same pictures (s1_bench reports the hash check). With --mixed, also builds a counting
copy of hotlut and prints the share of symbols that land in a mixed block.
Usage: s1_lut_probes.py TREE OUT.jsonl FILE.lgf... [--rounds N] [--reps N] [--mixed]"""
import json, os, shutil, subprocess, sys, tempfile
a = sys.argv[1:]
mixed = '--mixed' in a; a = [x for x in a if x != '--mixed']
extra = []
for k in ('--rounds', '--reps'):
    if k in a: i = a.index(k); extra += a[i:i + 2]; del a[i:i + 2]
tree, out, files = a[0], a[1], a[2:]
here = os.path.dirname(os.path.abspath(__file__)); tmp = tempfile.mkdtemp()

def copy(name):
    d = os.path.join(tmp, name)
    for sub in ('src', 'include'): shutil.copytree(os.path.join(tree, sub), os.path.join(d, sub))
    return d

def patch(d, pairs):
    p = os.path.join(d, 'src', 'logos_pack.c'); s = open(p).read()
    for old, new in pairs:
        assert s.count(old) == 1, old[:70]; s = s.replace(old, new)
    open(p, 'w').write(s)

HUGE = [('    lp_ctx *c = (lp_ctx *)calloc(1, sizeof *c);', '''    lp_ctx *c = NULL;
    { const size_t al = (size_t)1 << 21, n = (sizeof *c + al - 1) / al * al; void *q = NULL;
      if (!posix_memalign(&q, al, n)) { (void)madvise(q, n, MADV_HUGEPAGE); memset(q, 0, sizeof *c); c = (lp_ctx *)q; } }''')]
PIN = [('#define _DEFAULT_SOURCE', '#define _GNU_SOURCE\n#define _DEFAULT_SOURCE'),
       ('#include <pthread.h>', '#include <pthread.h>\n#include <sched.h>\n#include <unistd.h>'),
       ('''        if (pthread_create(&p->th[i], NULL, pool_main, p)) break;
        p->n++;
    }''', '''        if (pthread_create(&p->th[i], NULL, pool_main, p)) break;
        p->n++;
    }
    { const int nc = (int)sysconf(_SC_NPROCESSORS_ONLN); cpu_set_t cs;
      if (nc > 1) for (int i = 0; i < p->n; i++) { CPU_ZERO(&cs); CPU_SET((i + 1) % nc, &cs); pthread_setaffinity_np(p->th[i], sizeof cs, &cs); } }''')]
HOT = [('    uint8_t slot0[NCTX][64];', '    uint8_t shot[NCTX][64];\n    uint8_t slot0[NCTX][64];'),
       ('''        memcpy(oc, cu, sizeof c->scum[ctx]);
    }''', '''        memcpy(oc, cu, sizeof c->scum[ctx]);
        for (int b = 0; b < 64; b++) { const int s0 = c->slot0[ctx][b]; c->shot[ctx][b] = (uint8_t)(s0 | (cu[s0 + 1] < (unsigned)(b + 1) << 6) << 7); }
    }'''),
       ('    const int s = c->slut[ctx][sl];\n', '''    const unsigned hb = c->shot[ctx][sl >> 6];
    const int s = __builtin_expect(hb < 128, 1) ? (int)hb : c->slut[ctx][sl];\n''')]
COUNT = [('#include "logos_pack.h"', '''#include "logos_pack.h"
#include <stdio.h>
_Atomic unsigned long long hot_n, hot_m;
__attribute__((destructor)) static void hot_report(void) { fprintf(stderr, "mixed %llu of %llu\\n", hot_m, hot_n); }'''),
         ('    const int s = __builtin_expect(hb < 128, 1)', '    hot_n++; hot_m += hb >= 128;\n    const int s = __builtin_expect(hb < 128, 1)')]

rows = []
for name, pairs in (('hugectx', HUGE), ('pin', PIN), ('hotlut', HOT)):
    d = copy(name); patch(d, pairs)
    o = os.path.join(tmp, name + '.jsonl')
    subprocess.check_call([sys.executable, os.path.join(here, 's1_bench.py'), tree, d, o] + files + extra)
    for l in open(o): r = json.loads(l); r['probe'] = name; rows.append(r)
if mixed:
    d = copy('hotcount'); patch(d, HOT + COUNT)
    exe = os.path.join(tmp, 'dt_count'); srcs = [os.path.join(d, 'src', f) for f in sorted(os.listdir(os.path.join(d, 'src'))) if f.endswith('.c')]
    subprocess.check_call(['gcc', '-std=c11', '-O2', '-march=native', '-I' + os.path.join(d, 'include'), os.path.join(here, 's1_dt.c')] + srcs + ['-o', exe, '-lm', '-lpthread'])
    for f in files:
        e = subprocess.run([exe, f, '1', '1'], capture_output=True, text=True).stderr.split()
        m, n = int(e[1]), int(e[3])
        rows.append({'probe': 'hotlut_mixed', 'file': os.path.basename(f), 'symbols': n, 'mixed': m, 'mixed_share': round(m / n, 4)})
with open(out, 'w') as fo:
    for r in rows: fo.write(json.dumps(r) + '\n')
for r in rows: print(json.dumps(r))
