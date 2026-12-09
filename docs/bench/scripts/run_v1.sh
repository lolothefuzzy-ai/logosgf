#!/bin/sh
# V1 matrix campaign on the make_v1set.sh clips. usage: run_v1.sh <v1set dir> <results dir> <bin dir>
# Lanes are set by RAM, not cores: an 8K job holds ~1 GB of frames, ~1 GB of output buffer and up to 4 GB of codec.
set -e
D=$1; R=$2; B=$3; S=$(dirname "$0"); V=$S/../versions
mkdir -p $D/small $D/k4 $R
for f in $D/v1/*.rgb; do case $f in *3840x2160*|*4096x2160*) ln -sf $f $D/k4/;; *) ln -sf $f $D/small/;; esac; done
tm() { python3 $S/tune_matrix.py --slices 0 "$@"; }
# 1. memory frontier. Below 4K the defaults fit 1 GiB and the panel budget, so the limit variants are skipped there;
#    8K keeps the variants that can change something (anything panel-heavy is clamped to 5 frames by the budget)
grep -E "^(base|panel_|hist_|big)" $S/tune_variants_mem.txt > $B/mem_small.txt
grep -E "^(base|mem_none|panel_off|panel_8|hist_off|hist_20|nobud_)" $S/tune_variants_mem.txt > $B/mem_8k.txt
tm --variants $B/mem_small.txt --bin $B/cur --out $R/mem_small --lanes 4 --frames 60 $D/small
tm --variants $S/tune_variants_mem.txt --bin $B/cur --out $R/mem_4k    --lanes 3 --frames 30 $D/k4
tm --variants $B/mem_8k.txt --bin $B/cur --out $R/mem_8k    --lanes 2 --frames 10 $D/v1_8k
# 2. encoder modes (presets, map trial)
tm --variants $S/tune_variants_modes.txt --bin $B/cur --out $R/modes_small --lanes 4 --frames 60 $D/small
tm --variants $S/tune_variants_modes.txt --bin $B/cur --out $R/modes_4k    --lanes 3 --frames 30 $D/k4
# 3. version step on unseen data: v10split (before header coding + memory cap) vs the current source
echo base > $B/base_only.txt
tm --variants $B/base_only.txt --src $V/logos_pack_v10split.c --bin $B/split --out $R/ver_split_small --lanes 4 --frames 60 $D/small
tm --variants $B/base_only.txt --src $V/logos_pack_v10split.c --bin $B/split --out $R/ver_split_4k --lanes 3 --frames 30 $D/k4
# 4. clean speed / memory vs resolution (one job at a time)
FRAMES=10 python3 $S/speed_vs_res.py $B/cur/lp_mx_base $R/speed_res.csv \
  $D/v1/motorcycle_640x360.rgb $D/v1/sparkselevator_1280x720.rgb $D/v1/starcraft_1280x720.rgb $D/v1/neon_1920x1080.rgb \
  $D/v1/smithy_1920x1080.rgb $D/v1/appbrowsing_2048x2732.rgb $D/v1/crowdrun_3840x2160.rgb $D/v1/meridiantalk_3840x2160.rgb \
  $D/v1_8k/mosaic8k_7680x4320.rgb
echo DONE
