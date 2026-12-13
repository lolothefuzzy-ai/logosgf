#!/bin/bash
# Spec §73: halving limit of the low-pair tables. Builds lgf once per LOWPAIR_LIMIT (a copy of the source tree with
# the define changed), encodes each AOM CTC 10-bit clip (10 frames; 4K: 3) and prints bits per pair as JSON lines:
# (10-bit file - --depth8 file - 5 B per frame - 4 B) / samples.
# Usage: lowpair_limit.sh LOGOS_PACK_DIR CLIP_DIR > lowpair_limit.jsonl
set -eu
R=$1 D=$2 W=$(mktemp -d)
for c in nocturne neon cosmos sparkselevator smithy carmixed meridianshore crowdrun; do
  nf=10; case $c in crowdrun|meridianshore) nf=3;; esac
  for LIM in 1024 4096 8192 32768 65000; do
    if [ ! -x $W/$LIM/build/lgf ]; then
      cp -r $R $W/$LIM && rm -rf $W/$LIM/build
      sed -i "s/^#define LOWPAIR_LIMIT .*/#define LOWPAIR_LIMIT ${LIM}u/" $W/$LIM/include/lowpair.h
      cmake -S $W/$LIM -B $W/$LIM/build -G Ninja -DCMAKE_BUILD_TYPE=Release >/dev/null && ninja -C $W/$LIM/build lgf >/dev/null
    fi
    t8=$($W/$LIM/build/lgf encode $D/$c.y4m $W/d8.lgf --frames $nf --depth8 --json | python3 -c "import json,sys; print(json.load(sys.stdin)['lgf_bytes'])")
    $W/$LIM/build/lgf encode $D/$c.y4m $W/a.lgf --frames $nf --json | python3 -c "
import json,sys; a=json.load(sys.stdin); n=a['frames']; s=a['width']*a['height']*3*n
print(json.dumps(dict(clip='$c',limit=$LIM,frames=n,bits_per_pair=round(8*(a['lgf_bytes']-$t8-5*n-4)/s,4))))"
  done
done
rm -rf $W
