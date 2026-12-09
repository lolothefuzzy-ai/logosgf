#!/bin/sh
# one reference-codec measurement: comp_one.sh codec threads W H clip.rgb tmpdir [frames, default 120]
# prints: bytes raw enc_s dec_s(best of 2) exact enc_mem_MB dec_mem_MB
#   times = ffmpeg -benchmark rtime (wall clock); memory = peak RSS of the ffmpeg process (maxrss.py)
#   enc_s is net of ffmpeg's own raw-input cost: the same command with the codec replaced by a null output in the
#   codec's input pixel format (demux of the raw file + rgb24 -> pix_fmt conversion) is timed right before and
#   subtracted, so encoders are compared like lp_mx (frames already in memory, in the codec's layout).
#   decode: ffmpeg decodes to its native pix_fmt into a null sink (no conversion back to rgb24).
#   exact: md5 of the decoded rgb24 frames against the input (every codec here must PASS).
# codecs (all verified lossless on ffmpeg 6.1.1; settings from the competitor scout, swarm/comp_more.sh):
#   inter:  x264 (libx264rgb veryslow qp 0), x265 (slow, lossless), vp9 (libvpx lossless, cpu-used 0), aom / aom6
#           (libaom lossless, cpu-used 5 / 6), zmbv (zlib block motion, level 9), qtrle (QuickTime RLE + skip)
#   intra:  ffv1 (level 3, range coder), jxl (libjxl distance 0 effort 7), webp (lossless level 5), png (mixed, 9),
#           qoi, utvideo / magicyuv (median), ffvhuff (plane, context), jpegls (pred 0 = NEAR 0; pred > 0 is lossy),
#           lcl (zlib 9), tiff (deflate)
#   Not usable losslessly from RGB here: libsvtav1, librav1e (no lossless/RGB mode), any yuv444p path (8-bit RGB->YUV
#   does not round-trip).
k=$1; th=$2; W=$3; H=$4; f=$5; T=$6; N=${7:-120}; WH=${W}x$H
PF=rgb24; x=mkv
case $k in
  x264) E="-threads $th -c:v libx264rgb -preset veryslow -qp 0 -pix_fmt rgb24";;
  x265) PF=gbrp; if [ $th = 1 ]; then P="pools=none:frame-threads=1"; else P="pools=$th"; fi
        E="-c:v libx265 -preset slow -pix_fmt gbrp -x265-params lossless=1:log-level=error:$P";;
  ffv1) PF=bgr0; if [ $th = 1 ]; then E="-threads 1 -c:v ffv1 -level 3 -context 1 -g 120 -pix_fmt bgr0"
        else E="-threads $th -c:v ffv1 -level 3 -context 1 -g 120 -slices 4 -pix_fmt bgr0"; fi;;
  vp9)  PF=gbrp; if [ $th = 1 ]; then M="-row-mt 0"; else M="-row-mt 1 -tile-columns 2"; fi
        E="-threads $th -c:v libvpx-vp9 -lossless 1 -pix_fmt gbrp -deadline good -cpu-used 0 -g 120 $M";;
  aom|aom6) PF=gbrp; if [ $k = aom ]; then C=5; else C=6; fi
        if [ $th = 1 ]; then M="-row-mt 0"; else M="-row-mt 1 -tile-columns 1 -tile-rows 1"; fi
        E="-threads $th -c:v libaom-av1 -pix_fmt gbrp -cpu-used $C -g 120 $M -aom-params lossless=1";;
  jxl)  E="-threads $th -c:v libjxl -distance 0 -effort 7 -f image2pipe"; x=jxl;;
  webp) PF=bgra; E="-c:v libwebp -lossless 1 -compression_level 5 -quality 100 -pix_fmt bgra -f image2pipe"; x=webp;;
  png)  E="-threads $th -c:v png -pred mixed -compression_level 9";;
  qoi)  E="-threads $th -c:v qoi -f image2pipe"; x=qoi;;
  utvideo)  PF=gbrp; E="-threads $th -c:v utvideo -pred median -pix_fmt gbrp";;
  magicyuv) PF=gbrp; E="-threads $th -c:v magicyuv -pred median -pix_fmt gbrp";;
  ffvhuff)  E="-threads $th -c:v ffvhuff -pred plane -context 1 -pix_fmt rgb24";;
  jpegls)   E="-c:v jpegls -pred 0 -pix_fmt rgb24";;
  lcl)      PF=bgr24; E="-threads $th -c:v zlib -compression_level 9";;
  tiff)     E="-threads $th -c:v tiff -compression_algo deflate -pix_fmt rgb24";;
  qtrle)    E="-c:v qtrle -pix_fmt rgb24 -g 120"; x=mov;;
  zmbv)     PF=bgr0; E="-c:v zmbv -pix_fmt bgr0 -compression_level 9 -g 120";;
  *) echo "comp_one.sh: unknown codec $k" >&2; exit 1;;
esac
o=$T/out_$k.$x
bench() { grep -o 'rtime=[0-9.]*' | cut -d= -f2; }
M="python3 $(dirname $0)/maxrss.py"
io=$(ffmpeg -nostdin -hide_banner -nostats -v info -benchmark -y -f rawvideo -pix_fmt rgb24 -s $WH -r 60 -i $f -frames:v $N -pix_fmt $PF -f null - 2>&1 | bench)
et=$($M $T/em ffmpeg -nostdin -hide_banner -nostats -v info -benchmark -y -f rawvideo -pix_fmt rgb24 -s $WH -r 60 -i $f -frames:v $N $E $o 2>&1 | bench)
d1=$($M $T/dm ffmpeg -nostdin -hide_banner -nostats -v info -benchmark -threads $th -i $o -f null - 2>&1 | bench)
d2=$(ffmpeg -nostdin -hide_banner -nostats -v info -benchmark -threads $th -i $o -f null - 2>&1 | bench)
dt=$(echo "$d1 $d2" | awk '{print ($1 < $2) ? $1 : $2}')
raw=$((W * H * 3 * N))
ref=$(head -c $raw $f | md5sum | cut -d' ' -f1)
got=$(ffmpeg -nostdin -v error -threads $th -i $o -f rawvideo -pix_fmt rgb24 - | md5sum | cut -d' ' -f1)
et=$(echo "$et $io" | awk '{d = $1 - $2; printf "%.3f", (d < 0.001) ? 0.001 : d}')
echo "$(stat -c %s $o) $raw $et $dt $([ "$got" = "$ref" ] && echo PASS || echo FAIL) $(cat $T/em) $(cat $T/dm)"
rm -f $o
