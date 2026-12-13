#!/usr/bin/env python3
"""S1 decoder speed bench (spec §78): two source trees (before / after), same .lgf files, alternating runs.
Builds s1_dt.c against each tree (gcc -O3 -march=native -DLP_THREADS), then per file and thread count runs
ROUNDS rounds of A then B (order flipped every round), each `s1_dt FILE T REPS` with DT_FMIN=1 (sum of per-frame
minima). Reports the median per-round B/A ratio, its range, the best ms/frame of each, and whether the decoded
pictures hash the same. Usage: s1_bench.py BEFORE_DIR AFTER_DIR OUT.jsonl FILE.lgf... [--rounds N] [--reps N]"""
import json, os, re, statistics, subprocess, sys, tempfile
args = sys.argv[1:]
def opt(name, d):
    if name in args: i = args.index(name); v = args[i + 1]; del args[i:i + 2]; return int(v)
    return d
rounds, reps = opt('--rounds', 5), opt('--reps', 6)
before, after, out, files = args[0], args[1], args[2], args[3:]
here = os.path.dirname(os.path.abspath(__file__)); tmp = tempfile.mkdtemp()
def build(tree, name):
    exe = os.path.join(tmp, name); srcs = [os.path.join(tree, 'src', f) for f in sorted(os.listdir(os.path.join(tree, 'src'))) if f.endswith('.c')]
    subprocess.check_call(['gcc', '-std=c11', '-O3', '-march=native', '-DLP_THREADS', '-I' + os.path.join(tree, 'include'),
                           os.path.join(here, 's1_dt.c')] + srcs + ['-o', exe, '-lm', '-lpthread'])
    return exe
A, B = build(before, 'dt_before'), build(after, 'dt_after')
env = dict(os.environ, DT_FMIN='1')
def run(exe, f, t):
    o = subprocess.check_output([exe, f, str(t), str(reps)], env=env, text=True)
    m = re.search(r': ([0-9.]+) ms/frame .* hash ([0-9a-f]+)', o); return float(m.group(1)), m.group(2)
with open(out, 'w') as fo:
    for f in files:
        for t in (1, 4):
            pa, pb = [], []
            for r in range(rounds):
                if r % 2: b = run(B, f, t); a = run(A, f, t)
                else: a = run(A, f, t); b = run(B, f, t)
                pa.append(a); pb.append(b)
            rr = sorted(y[0] / x[0] for x, y in zip(pa, pb))
            rec = {'file': os.path.basename(f), 'threads': t, 'before_ms': min(x[0] for x in pa), 'after_ms': min(y[0] for y in pb),
                   'ratio_median': round(statistics.median(rr), 3), 'ratio_min': round(rr[0], 3), 'ratio_max': round(rr[-1], 3),
                   'output_same': len({x[1] for x in pa} | {y[1] for y in pb}) == 1, 'rounds': rounds, 'reps': reps}
            print(json.dumps(rec), flush=True); fo.write(json.dumps(rec) + '\n')
