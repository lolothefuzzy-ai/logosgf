#!/usr/bin/env python3
"""Charts for the SIMD lane probe (spec §81) from s1_simd.jsonl. Writes two PNGs to OUT_DIR:
  s1_simd_time.png   decode time / scalar (median of alternating rounds) per clip, 1 and 4 threads, per variant
  s1_simd_instr.png  csgo: instructions / scalar next to time / scalar, per variant (the two do not move together)
Palette: reference categorical slots 1-4 (validated light, adjacent pairs); the numbers are in RESULTS.md as a table.
Usage: s1_simd_plot.py s1_simd.jsonl OUT_DIR"""
import json, os, sys
import matplotlib; matplotlib.use('Agg')
import matplotlib.pyplot as plt
rows = [json.loads(l) for l in open(sys.argv[1])]; out = sys.argv[2]
C = ['#257de0', '#f47230', '#00b894', '#f2a600']; INK, INK2, GRID = '#191919', '#666666', '#e5e5e5'
plt.rcParams.update({'font.size': 10, 'text.color': INK, 'axes.labelcolor': INK2, 'xtick.color': INK2, 'ytick.color': INK2,
                     'axes.edgecolor': GRID, 'axes.spines.top': False, 'axes.spines.right': False})
series = [('A: hardware gathers', '1', 'Plane-1 pass, 4 lanes'), ('A: hardware gathers', '2', 'Plane-0/2 pass, 8 lanes'),
          ('A: hardware gathers', '3', 'Both passes, gathers'), ('B: scalar loads', '3', 'Both passes, scalar loads')]
clips = ['mc3', 'bbb', 'csgo', 'neon8']
fig, axs = plt.subplots(1, 2, figsize=(11, 4.2), sharey=True)
for ax, t in zip(axs, (1, 4)):
    w = 0.2
    for k, (v, m, lab) in enumerate(series):
        ys = [next(r['ratio_median'] for r in rows if r['probe'] == 'simd_lanes' and r['variant'] == v and r['mode'] == m and r['threads'] == t and r['file'] == c + '.lgf') for c in clips]
        xs = [i + (k - 1.5) * w for i in range(len(clips))]
        ax.bar(xs, [y - 1 for y in ys], w * 0.9, bottom=1, color=C[k], label=lab, edgecolor='white', linewidth=1)
    ax.axhline(1, color=INK, linewidth=1)
    ax.text(-0.48, 0.992, 'scalar = 1.00', ha='left', va='top', fontsize=8, color=INK2)
    ax.set_xticks(range(len(clips))); ax.set_xticklabels(clips); ax.set_title(f'{t} thread' + ('s' if t > 1 else ''), loc='left', fontsize=10, color=INK)
    ax.yaxis.grid(True, color=GRID, linewidth=0.8); ax.set_axisbelow(True); ax.set_ylim(0.95, 1.35)
axs[0].set_ylabel('decode time / scalar (higher = slower)')
axs[0].legend(loc='upper left', frameon=False, fontsize=8.5, ncol=2)
fig.suptitle('SIMD tile lanes are slower than scalar in every case (identical output, median of 5 rounds)', x=0.01, ha='left', fontsize=11)
fig.tight_layout(); fig.savefig(os.path.join(out, 's1_simd_time.png'), dpi=150); plt.close(fig)
# instructions vs time, csgo
fig, ax = plt.subplots(figsize=(7.5, 4))
lab = ['Plane-1 pass', 'Plane-0/2 pass', 'Both, gathers', 'Both, scalar loads']; keys = [('A: hardware gathers', '1'), ('A: hardware gathers', '2'), ('A: hardware gathers', '3'), ('B: scalar loads', '3')]
ins = [next(r['program_ratio'] for r in rows if r['probe'] == 'simd_instr' and r['variant'] == v and r['mode'] == m) for v, m in keys]
tim = [next(r['ratio_median'] for r in rows if r['probe'] == 'simd_lanes' and r['variant'] == v and r['mode'] == m and r['threads'] == 1 and r['file'] == 'csgo.lgf') for v, m in keys]
w = 0.36
for i in range(4):
    ax.bar(i - w / 2, ins[i] - 1, w * 0.92, bottom=1, color=C[0], edgecolor='white', label='Instructions / scalar' if i == 0 else None)
    ax.bar(i + w / 2, tim[i] - 1, w * 0.92, bottom=1, color=C[1], edgecolor='white', label='Time / scalar (1 thread)' if i == 0 else None)
    ax.text(i - w / 2, ins[i] - 0.012, f'{ins[i]:.2f}', ha='center', va='top', fontsize=8, color=INK)
    ax.text(i + w / 2, tim[i] + 0.008, f'{tim[i]:.2f}', ha='center', va='bottom', fontsize=8, color=INK)
ax.axhline(1, color=INK, linewidth=1); ax.set_xticks(range(4)); ax.set_xticklabels(lab); ax.set_ylim(0.65, 1.3)
ax.yaxis.grid(True, color=GRID, linewidth=0.8); ax.set_axisbelow(True); ax.set_ylabel('ratio to scalar')
ax.legend(loc='lower left', frameon=False, fontsize=8.5)
ax.set_title('csgo: up to 26% fewer instructions, yet 9–21% more time', loc='left', fontsize=11)
fig.tight_layout(); fig.savefig(os.path.join(out, 's1_simd_instr.png'), dpi=150); plt.close(fig)
print('wrote', out)
