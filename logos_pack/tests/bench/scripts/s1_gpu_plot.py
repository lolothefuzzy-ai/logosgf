#!/usr/bin/env python3
"""Chart for the GPU split-point measurement (spec §82) from s1_gpu_units.jsonl: per clip, independent decode units
per frame (x, log) against the size of the split-point metadata (y, % of the file), one point per checkpoint
interval G (groups between checkpoints: 1, 2, 4, ..., 64, and slice starts only). Reference palette slots 1-6, each
line with its own marker and an end label; the numbers are in RESULTS.md. Usage: s1_gpu_plot.py IN.jsonl OUT.png"""
import json, sys
import matplotlib; matplotlib.use('Agg')
import matplotlib.pyplot as plt
rows = [json.loads(l) for l in open(sys.argv[1])]
C = ['#257de0', '#f47230', '#00b894', '#f2a600', '#ee7fac', '#008a17']; MK = ['o', 's', '^', 'D', 'v', 'P']
INK, INK2, GRID = '#191919', '#666666', '#e5e5e5'
plt.rcParams.update({'font.size': 10, 'text.color': INK, 'axes.labelcolor': INK2, 'xtick.color': INK2, 'ytick.color': INK2,
                     'axes.edgecolor': GRID, 'axes.spines.top': False, 'axes.spines.right': False})
fig, ax = plt.subplots(figsize=(9, 5))
ax.axvspan(1000, 20000, color='#f2f2f2', zorder=0)
ax.text(1050, 11.6, 'GPU-scale: 1000+ units per frame', fontsize=8.5, color=INK2, va='top')
for k, f in enumerate(['csgo', 'neon8', 'ducks', 'sc', 'mc3', 'bbb']):
    pts = [r for r in rows if r['file'] == f + '.lgf']
    xs = [r['max_units_frame'] for r in pts]; ys = [r['overhead_pct'] for r in pts]
    ax.plot(xs, ys, color=C[k], marker=MK[k], markersize=6, linewidth=2, markeredgecolor='white', markeredgewidth=1, label=f, zorder=3)
    g1 = next(r for r in pts if r['G'] == 1)
    ax.annotate(f, (g1['max_units_frame'], g1['overhead_pct']), xytext=(6, 0), textcoords='offset points', fontsize=8.5, color=INK, va='center')
ax.set_xscale('log'); ax.set_xlim(4, 6000); ax.set_ylim(-0.3, 12)
ax.set_xlabel('independent decode units in the largest frame (log scale)'); ax.set_ylabel('split-point metadata, % of file size')
ax.yaxis.grid(True, color=GRID, linewidth=0.8); ax.set_axisbelow(True)
ax.legend(loc='upper left', frameon=False, fontsize=8.5, title='clip (1080p)', title_fontsize=8.5)
ax.text(5, 0.5, 'slice starts only (today)', fontsize=8, color=INK2)
ax.set_title('GPU parallelism costs metadata: a checkpoint every group gives 900–2040 units for 2–11% extra', loc='left', fontsize=10.5)
fig.text(0.01, 0.01, 'Points from right to left: checkpoint every 1, 2, 4, 8, 16, 32, 64 groups, then slice starts only. 38 B per checkpoint (8 rANS states + 2 offsets).', fontsize=7.5, color=INK2)
fig.tight_layout(rect=(0, 0.03, 1, 1)); fig.savefig(sys.argv[2], dpi=150); print('wrote', sys.argv[2])
