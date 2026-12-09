#!/bin/sh
# V1 test set: AOM CTC "ECF" 4:4:4 sources (media.xiph.org/video/aomctc/ecf_test_set/ctc_v1), none of which any tuning
# constant was chosen on. Why this set: the old sets stop at 1080p, so the memory default (flat 1 GiB vs scaled) and
# the 4K/8K speed curve had no data; it also adds tall phone/tablet screens and 10-bit camera/HDR sources.
# First N frames are fetched by byte range and piped straight into y4m2rgb.py (no 10-bit file on disk).
# 8K is a 2x2 mosaic of the four 4K clips (no public 8K 4:4:4 source; four different scenes keep it honest).
# usage: make_v1set.sh <out dir>
set -e
O=$1; S=$(dirname "$0"); mkdir -p $O/v1 $O/v1_8k
B=https://media.xiph.org/video/aomctc/ecf_test_set/ctc_v1
get() { # dir file W H bytes_per_sample frames outname
  out=$O/v1/$7_$3x$4.rgb
  [ -f $out ] && return
  fr=$((6 + 3 * $3 * $4 * $5))
  curl -sf -r 0-$((400 + $6 * fr)) $B/$1/$2 | python3 -I $S/y4m2rgb.py - $out.part $6 && mv $out.part $out
}
get ecf-1 CrowdRun_SDR_3840x2160p50_yuv444p10.y4m          3840 2160 2 30 crowdrun
get ecf-1 MeridianTalk_SDR_3840x2160p5994_yuv444p10.y4m    3840 2160 2 30 meridiantalk
get ecf-3 MeridianShore_HDR_3840x2160p5994_yuv444p10.y4m   3840 2160 2 30 meridianshore
get ecf-3 SparksWelding_HDR_4096x2160_5994_yuv444p10.y4m   4096 2160 2 30 sparkswelding
get ecf-6 AppBrowsing_SDR_2048x2732p120_yuv444p.y4m        2048 2732 1 60 appbrowsing
get ecf-6 PhotoBrowsing_SDR_2048x2732p60_yuv444p.y4m       2048 2732 1 60 photobrowsing
get ecf-6 MapsGoldenGateBridge_SDR_1920x2560p60_yuv444p.y4m 1920 2560 1 60 maps
get ecf-3 CosmosTreeTrunk_HDR_2048x858p24_yuv444p10.y4m    2048 858  2 60 cosmos
get ecf-1 Neon1224_SDR_1920x1080p2997_yuv444p10.y4m        1920 1080 2 60 neon
get ecf-1 Smithy_SDR_1920x1080p50_yuv444p10.y4m            1920 1080 2 60 smithy
get ecf-6 MeridianCarMixedAVMTV_SDR_1920x1080p5994_yuv444p10.y4m 1920 1080 2 60 carmixed
get ecf-1 SparksElevator_SDR_1280x720p5994_yuv444p10.y4m   1280 720  2 60 sparkselevator
get ecf-1 STARCRAFT_SDR_1280x720p60_yuv444p.y4m            1280 720  1 60 starcraft
get ecf-1 MotorCycle_SDR_640x360p2997_yuv444p.y4m          640  360  1 60 motorcycle
get ecf-1 NocturneStairs_SDR_640x360_yuv444p10.y4m         640  360  2 60 nocturne
# 8K mosaic: CrowdRun | MeridianTalk / MeridianShore | SparksWelding (centre 3840 columns)
m=$O/v1_8k/mosaic8k_7680x4320.rgb
[ -f $m ] || ffmpeg -v error -y \
  -f rawvideo -pix_fmt rgb24 -s 3840x2160 -i $O/v1/crowdrun_3840x2160.rgb \
  -f rawvideo -pix_fmt rgb24 -s 3840x2160 -i $O/v1/meridiantalk_3840x2160.rgb \
  -f rawvideo -pix_fmt rgb24 -s 3840x2160 -i $O/v1/meridianshore_3840x2160.rgb \
  -f rawvideo -pix_fmt rgb24 -s 4096x2160 -i $O/v1/sparkswelding_4096x2160.rgb \
  -filter_complex "[3]crop=3840:2160:128:0[d];[0][1]hstack[t];[2][d]hstack[b];[t][b]vstack" \
  -frames:v 30 -f rawvideo -pix_fmt rgb24 $m
ls -l $O/v1 $O/v1_8k
