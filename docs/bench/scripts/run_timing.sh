#!/bin/sh
# Isolated, interleaved timing: one job at a time on an otherwise idle machine.
#   1-thread jobs are pinned to CPU $PIN (default 2); 4-thread jobs get all CPUs.
#   For each repeat, for each clip, the job list runs in an order rotated by (repeat + clip index), so slow drift
#   in machine speed lands on every method equally. Bytes and exactness are recorded every time (determinism check).
# usage: run_timing.sh <clip dir> <bin dir> <jobs file> <repeats> [clips...]
# jobs file lines:
#   L label version hist slices no_pcorr threads [input suffix]      logos_pack (lp_mx_<version>)
#   C label codec threads                                            x264 | x265 | ffv1 via ffmpeg
# Canary: before every clip block the same fixed job (v0.9, pan, 30 frames) runs on the same CPU(s); its spread over
#   the whole campaign measures machine drift / interference (label canary, clip = the block's clip; NOCANARY=1 turns it off).
# output: rep label clip bytes raw enc_s dec_s exact enc_MB dec_MB
V=$1; B=$2; J=$3; R=$4; shift 4
CLIPS=${*:-"bbb clip csgo ducks hgame hui mc3 pan sc scroll"}
PIN=${PIN:-2}
REP0=${REP0:-1}
CAN=${CANARY_CLIP:-$V/pan.rgb}   # number of the first repeat (to add repeats to an existing log)
T=$(mktemp -d)
grep -v '^#' $J | grep -v '^ *$' > $T/jobs
NJ=$(wc -l < $T/jobs)
rep=$REP0
while [ $rep -lt $((REP0 + R)) ]; do
  ci=${CI0:-0}
  for c in $CLIPS; do
    case $c in ducks|sc|pan) W=1280; H=720;; *) W=1920; H=1080;; esac; N=120
    if [ -f $V/manifest.csv ]; then # name,W,H,frames,... (synthetic stress clips)
      IFS=, read _n W H N _r <<EOT
$(grep "^$c," $V/manifest.csv)
EOT
    fi
    off=$(( (rep + ci) % NJ )); ci=$((ci + 1))
    [ -f $CAN ] && [ -x $B/lp_mx_v09 ] && [ -z "$NOCANARY" ] &&
      echo "$rep canary $c $(taskset -c $PIN $B/lp_mx_v09 $CAN 1280 720 30 0 0 1 0 < /dev/null)"
    { tail -n +$((off + 1)) $T/jobs; head -n $off $T/jobs; } | while read kind label a b d e g suffix; do
      if [ "$kind" = L ]; then # label version hist slices no_pcorr threads [suffix]
        f=$V/$c${suffix:-}.rgb; [ -f $f ] || continue
        if [ $g = 1 ]; then cpu=$PIN; else cpu=0-3; fi
        echo "$rep $label $c $(taskset -c $cpu $B/lp_mx_$a $f $W $H $N $b $d $g $e < /dev/null)"
      else # C label codec threads
        f=$V/$c.rgb
        if [ $b = 1 ]; then cpu=$PIN; else cpu=0-3; fi
        echo "$rep $label $c $(taskset -c $cpu sh $(dirname $0)/comp_one.sh $a $b $W $H $f $T $N < /dev/null)"
      fi
    done
  done
  rep=$((rep + 1))
done
rm -rf $T
