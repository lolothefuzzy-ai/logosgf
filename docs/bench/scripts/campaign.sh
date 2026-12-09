#!/bin/sh
# Timing campaign: every job alone on the machine (run nothing else meanwhile). 1-thread jobs pinned to CPU 2.
#   1. 1-thread matrix: repeat 1 = logos_pack iterations + reference codecs interleaved; repeats 2-3 = logos_pack only
#      (reference encodes run for minutes and average out host noise; logos_pack cells run for seconds and need
#      best-of-3). 2. thread tiers (same scheme). 3. sizing sweeps (2 repeats). 4. the slow codecs (bytes measured
#      in the bytes phase on all clips) timed on mc3 and pan. A canary job runs before every clip block.
# Resumable: each (phase, repeat, clip) block is appended to its log only when complete and leaves a marker in
# <raw out dir>/done/, so rerunning after an interruption skips finished blocks.
# usage: campaign.sh <clip dir> <bin dir> <raw out dir>
V=$1; B=$2; O=$3; D=$(dirname $0)
ALL="bbb clip csgo ducks hgame hui mc3 pan sc scroll"
mkdir -p $O/done
log() { echo "$(date +%T) $*" >> $O/phase.log; }
block() { # name jobs rep clip-index clip out
  m=$O/done/$1_$3_$5; [ -f $m ] && return
  CI0=$4 REP0=$3 sh $D/run_timing.sh $V $B $D/$2 1 $5 > $m.tmp && cat $m.tmp >> $O/$6 && mv $m.tmp $m
}
phase() { # name jobs rep-from rep-to out clips...
  n=$1; j=$2; r=$3; r1=$4; out=$5; shift 5
  while [ $r -le $r1 ]; do i=0; for c in "$@"; do block $n $j $r $i $c $out; i=$((i + 1)); done; r=$((r + 1)); done
  log "$n reps $3-$4 done"
}
log "start"
phase 1t   jobs_1t.txt     1 1 timing_1t.txt $ALL
phase 1tlp jobs_1t_lp.txt  2 3 timing_1t.txt $ALL
phase mt   jobs_mt.txt     1 1 timing_mt.txt $ALL
phase mtlp jobs_mt_lp.txt  2 3 timing_mt.txt $ALL
phase sweep jobs_sweep.txt 1 2 timing_sweep.txt bbb clip csgo hui mc3 pan scroll
phase slow jobs_slow.txt   1 1 timing_slow.txt mc3 pan
log "all done"
