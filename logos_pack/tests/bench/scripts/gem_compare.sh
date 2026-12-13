#!/bin/bash
# Review of the gem branch (spec §83): its standalone codec (logos_codec, v6.3) against logos_pack on the same clips.
# Usage: gem_compare.sh GEM_WORKTREE LGF_BINARY OUT_DIR CLIP.y4m...  (a gem checkout, e.g. git worktree add X origin/gem)
# 1. builds logos_codec (gcc, CMake Release) and runs its ctest;
# 2. per clip, 30 frames as raw yuv444p: v6.3 at N=16 and N=32 and logos_pack, 4 threads each: bytes, encode and decode
#    wall seconds (decode writes raw output to disk), and byte-exact round trip (cmp);
# 3. gem's GF(32) bucket probe on frame 0 luma (its first 5 slots are filled with the given clips, in order) next to
#    logos_pack and FFV1 (level 3, range coder) on the same luma frame.
set -u; G=$1; LGF=$2; O=$3; shift 3; mkdir -p $O/in
cmake -S $G/logos_codec -B $O/b -G Ninja -DCMAKE_BUILD_TYPE=Release >/dev/null && ninja -C $O/b >/dev/null && (cd $O/b && ctest | tail -1)
C=$O/b/logos-cli
t() { local s=$(date +%s.%N); "$@" >/dev/null 2>&1; echo "$(date +%s.%N) - $s" | bc; }
echo "clip codec bytes enc_s dec_s lossless"
for f in "$@"; do c=$(basename $f .y4m); W=$(head -c 100 $f | grep -o " W[0-9]*" | tr -d ' W'); H=$(head -c 100 $f | grep -o " H[0-9]*" | tr -d ' H')
  ffmpeg -v error -y -i $f -frames:v 30 -pix_fmt yuv444p -f rawvideo $O/raw.yuv
  for N in 16 32; do e=$(t $C enc -w $W -h $H -f i444 -N $N -t 4 -i $O/raw.yuv -o $O/g.lgs); d=$(t $C dec -i $O/g.lgs -o $O/out.yuv -t 4)
    cmp -s $O/raw.yuv $O/out.yuv && L=exact || L=DIFF; echo "$c v6.3_N$N $(stat -c%s $O/g.lgs) $e $d $L"; done
  ffmpeg -v error -y -i $f -frames:v 30 -pix_fmt yuv444p -strict -1 -f yuv4mpegpipe $O/in.y4m
  e=$(t $LGF encode $O/in.y4m $O/l.lgf --threads 4); d=$(t $LGF decode $O/l.lgf $O/out.yuv --threads 4)
  cmp -s $O/raw.yuv $O/out.yuv && L=exact || L=DIFF; echo "$c logos_pack $(stat -c%s $O/l.lgf) $e $d $L"
  ffmpeg -v error -y -i $f -frames:v 1 -pix_fmt gray -strict -1 -f yuv4mpegpipe $O/y_$c.y4m
  $LGF encode $O/y_$c.y4m $O/y.lgf --frames 1 >/dev/null 2>&1; ffmpeg -v error -y -i $O/y_$c.y4m -c:v ffv1 -level 3 -coder 1 -context 1 -g 1 -slices 4 -f nut $O/y.nut
  echo "luma0 $c pixels $((W*H)) logos_pack $(stat -c%s $O/y.lgf) ffv1 $(stat -c%s $O/y.nut)"; done
rm -f $O/raw.yuv $O/out.yuv
slots="Debugging_1920x1080_420 MobileScreen_1078x2220_420 Wikipedia_1920x1080_420 NoiseOcean_1920x1080_420 DucksTakeOff_1280x720_444"; i=0
for f in "$@"; do s=$(echo $slots | cut -d' ' -f$((i + 1))); [ -n "$s" ] && ln -sf $(readlink -f $f) $O/in/$s.y4m; i=$((i + 1)); done
gcc -std=c11 -O2 -w -include stddef.h $G/docs/bench/scripts_v63/gf_bucket_probe.c -o $O/probe -lm && $O/probe $O/in | grep -E "^\[|MED Rice"
