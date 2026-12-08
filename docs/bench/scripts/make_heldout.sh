#!/bin/sh
# Held-out test set: clips no tuning constant was chosen on, plus form factors the tuning set lacks.
#   held/     real footage: 3 Xiph 4:4:4 camera clips (first 120 frames, fetched by byte range) and frames 120-239 of
#             the hgame / hui captures (same sources as two tuning clips, unseen frames: "semi held-out")
#   held_ff/  form factors cut from held/ only: portrait 9:16, ultrawide 21:9, 4:3, VGA, square, and widths/heights
#             that are not a multiple of the 16-pixel tile
# Names carry the size (name_WxH.rgb), so tune_matrix.py needs no manifest.
# usage: make_heldout.sh <tuning clip dir (hgame.rgb, hui.rgb; optional)> <out dir>
set -e
V=$1; O=$2; mkdir -p $O/held $O/held_ff $O/dl
FR=$((1280 * 720 * 3 + 6))  # y4m frame: "FRAME\n" + 4:4:4 720p
for c in park_joy old_town_cross in_to_tree; do
  [ -f $O/held/${c}_1280x720.rgb ] && continue
  curl -sf -r 0-$((200 + 121 * FR)) -o $O/dl/$c.y4m https://media.xiph.org/video/derf/y4m/${c}_444_720p50.y4m
  ffmpeg -v error -y -i $O/dl/$c.y4m -frames:v 120 -f rawvideo -pix_fmt rgb24 $O/held/${c}_1280x720.rgb
  rm -f $O/dl/$c.y4m
done
for c in hgame hui; do  # private captures: only if the tuning clips are present
  [ -f $V/$c.rgb ] && [ ! -f $O/held/${c}_late_1920x1080.rgb ] && \
    dd if=$V/$c.rgb of=$O/held/${c}_late_1920x1080.rgb bs=6220800 skip=120 count=120 status=none
done
mk() { # source W H filter name outW outH
  [ -f $O/held/$1 ] || { echo "skip $5 (no $1)"; return; }
  ffmpeg -v error -y -f rawvideo -pix_fmt rgb24 -s $2x$3 -i $O/held/$1 -frames:v 120 -vf "$4" \
    -f rawvideo -pix_fmt rgb24 $O/held_ff/$5_$6x$7.rgb
}
mk hui_late_1920x1080.rgb   1920 1080 "crop=608:1080:656:0"          portrait_ui       608 1080
mk hgame_late_1920x1080.rgb 1920 1080 "crop=607:1080:700:0"          portrait_game_odd 607 1080
mk hgame_late_1920x1080.rgb 1920 1080 "crop=1920:822:0:129"          ultrawide_game    1920 822
mk park_joy_1280x720.rgb    1280 720  "crop=1280:548:0:86"           ultrawide_cam     1280 548
mk old_town_cross_1280x720.rgb 1280 720 "crop=960:720:160:0"         sd43_cam          960 720
mk in_to_tree_1280x720.rgb  1280 720  "scale=640:480:flags=bicubic"  vga_cam           640 480
mk hui_late_1920x1080.rgb   1920 1080 "crop=1080:1080:420:0"         square_ui         1080 1080
mk park_joy_1280x720.rgb    1280 720  "crop=404:720:438:0"           portrait_cam      404 720
mk in_to_tree_1280x720.rgb  1280 720  "crop=1001:563:139:77"         odd_cam           1001 563
ls $O/held $O/held_ff
