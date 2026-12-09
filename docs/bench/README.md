# logos_pack benchmarks

Measured results, the scripts that produce them, and the charts. Findings and analysis: [RESULTS.md](RESULTS.md).

```
tests/bench/
  RESULTS.md            findings, tables, anomalies, chart index
  results/*.csv         every measured number (the table view behind each chart)
  dashboard.html        interactive view of every results table (offline, one file: scripts/dashboard.py)
  charts/q*_*.png|svg   question-driven panel (scripts/panel.py): one chart per question, see RESULTS.md
  charts/*.png|svg      reference heatmaps and stress charts (scripts/plot.py)
  VERSIONS.md           version history: what each saved source is, and whether it is in use, an anchor or research
  versions/             the saved source of each iteration (v0.6 .. v10sk2)
  scripts/
    lp_mx.c             links any iteration (shared API only): encode timed once, decode best of 2 timed passes after a
                        verifying pass (memcmp), peak-RSS growth of encoder and of decoder (decoder in a forked child)
    comp_one.sh         one reference codec through ffmpeg (17 lossless codecs, md5-verified, same output format)
    maxrss.py           peak RSS of a child process
    run_timing.sh       timing runner: one job at a time, 1-thread jobs pinned to CPU 2, order rotated per repeat and
                        clip, a canary job before every clip block (drift check)
    campaign.sh         the timing campaign: 1-thread matrix, thread tiers, sizing sweeps, slow codecs
    bytes_phase.py      size-only runs on parallel lanes (sizes are deterministic; its times are never used)
    make_heldout.sh     held-out set: new real clips (Xiph 4:4:4, unseen capture frames) + 9 form factors (portrait,
                        ultrawide, 4:3, VGA, square, non-tile-aligned sizes)
    gen_stress.py       24 synthetic stress clips, each isolating one mechanism (manifest.csv says what it attacks)
    jobs_*.txt          job lists (L = logos_pack configuration, C = reference codec)
    collect.py          raw logs -> results/*.csv
    plot.py             results/*.csv -> charts/ (heatmaps, stress)
    panel.py            results/*.csv -> charts/q*_* (RAW=<raw dir> adds the per-repeat view)
    dashboard.py        results/*.csv + results/v1/ -> dashboard.html
    make_v1set.sh       V1 held-out set: 15 AOM CTC 4:4:4 sources (4K, tall phone/tablet screens, 10-bit, HDR, 360p-1080p)
                        fetched by byte range, plus an 8K mosaic (y4m2rgb.py: 10-bit -> top 8 bits, U,Y,V order)
    run_v1.sh           V1 campaign: memory matrix (tune_variants_mem.txt), encoder modes (tune_variants_modes.txt),
                        v10split vs current, speed_vs_res.py (clean speed/memory per resolution); plot_v1.py -> q11-q16
    tune_matrix.py      tuning matrix: every encoder knob variant (tune_variants.txt) vs the shipped settings on any clip
                        dirs, split into tuned clips and held-out clips (new data, stress set); flags OVERFIT
```

## Test set

10 real clips, 120 frames each, raw RGB24 (`ffmpeg -i in -frames:v 120 -f rawvideo -pix_fmt rgb24 clip.rgb`):

| clip | size | source | content |
|---|---|---|---|
| bbb | 1920x1080 | BigBuckBunnyStudio, gbrp (AOM CTC) | RGB animation / screen mix |
| clip | 1920x1080 | stream capture, H.264-decoded | desktop UI + webcam |
| csgo | 1920x1080 | CSGO_SDR gbrp (AOM CTC) | native RGB game, noisy |
| ducks | 1280x720 | ducks_take_off_444_720p50 (Xiph) | camera, 4:4:4, high texture |
| hgame | 1920x1080 | Hades capture, H.264-decoded | game |
| hui | 1920x1080 | Hades capture, H.264-decoded | game UI |
| mc3 | 1920x1080 | MissionControlClip3 yuv444p (AOM CTC) | screen content |
| pan | 1280x720 | built from `clip` | window moving (+4,+2) per frame |
| sc | 1280x720 | STARCRAFT yuv444p (upsampled from 4:2:0) | game, scrolling |
| scroll | 1920x1080 | built from `clip` | list region scrolling 6 px per frame |

`_cm` variants (csgo, ducks, mc3, sc): each channel's used values remapped to 0..k-1 (value map; the map itself is
< 1 KB and not counted).

24 synthetic stress clips (`gen_stress.py OUTDIR`, 30-60 frames, 40x24 to 1280x720) cover: sub-pel motion, zoom,
rotation, fade, parallax, long-range repeats, grain, noise, static, idle desktop, text scroll, sparse histogram,
dither, hue shift, odd size, tiny, sprites, water, monochrome, fence (disocclusion), camera shake, fast grainy pan,
and two fast layers.

V1 held-out set: 15 AOM CTC 4:4:4 clips (360p to 8K, tall screens, 10-bit, HDR), fetched and converted by
`scripts/make_v1set.sh`; run with `scripts/run_v1.sh`. Results: `results/v1/`.

## New test data

Drop raw rgb24 clips into a directory, with either a `manifest.csv` (`name,W,H,frames`) or names like
`name_1920x1080.rgb` (frames taken from the file size), then:

```sh
python3 tests/bench/scripts/tune_matrix.py --frames 120 clips/ newclips/ stress/
```

Any clip that is not one of the 10 tuning clips counts as held-out. `results/tune_summary.csv` gives the geometric-mean
size change per variant on tuned and held-out clips; a knob setting that helps only the tuned clips is flagged OVERFIT.

## Method (fairness)

- **Sizes are exact and deterministic.**
  - Every cell is verified lossless: lp_mx compares every decoded frame with memcmp, and comp_one.sh compares the md5 of
    the decoded rgb24 stream.
  - A configuration's bytes must be identical in every repeat; collect.py flags it otherwise.
- **Timing: one job on the machine at a time.** 1-thread jobs are pinned to CPU 2; 4-thread jobs get all 4 CPUs.
  This VM shows about ±25% run-to-run noise even when idle (host contention, not visible as steal time). So:
  - per cell the best repeat is kept and the spread is reported;
  - repeats are interleaved, with the job order rotated per repeat and clip, so drift lands on every method alike;
  - a fixed canary job before every clip block measures drift over the campaign (`results/canary_summary.csv`);
  - logos_pack cells (seconds each) get 3 repeats; reference encodes (minutes each, self-averaging) get 1.
- **Same work measured.**
  - lp_mx times only encode and decode, with the frames already in memory.
  - Reference encode time is ffmpeg wall time minus a null run that demuxes the same raw file and converts it to the
    codec's input pixel format. That way ffmpeg's own input handling is not charged to the codec.
  - Reference decode is ffmpeg decoding to its native pixel format into a null sink.
- **Memory:**
  - logos_pack: the growth of peak RSS while coding.
  - Reference codecs: the ffmpeg process peak, which includes ffmpeg itself (about 55 MB).
- **Slow codecs** (AV1 aom, JPEG XL, WebP, PNG, LCL): sizes on all clips come from the bytes phase; throughput is timed
  alone on mc3 and pan only.
- **Excluded or adjusted** (from the competitor scout):
  - libsvtav1 and librav1e have no lossless RGB mode.
  - No yuv444p path from RGB is exact.
  - jpegls is lossless only with `-pred 0`; that option is really NEAR.

## Reproduce

```sh
# one binary per iteration (each saved logos_pack.c compiles against the current header)
for v in v06 v07a v07b v07c v08a v08b v08c v09 v10hc v10dev; do
  cc -O3 -DNDEBUG -std=c11 -march=native -D_GNU_SOURCE -DLP_THREADS=1 -Iinclude tests/bench/versions/logos_pack_$v.c \
     tests/bench/scripts/lp_mx.c -o bin/lp_mx_$v -lm -lpthread
done
# sweep variants (the v10dev source plus one define each):
#   pc128 / pc256      -DPC_MAXSIDE=128 / 256
#   pk1 / pk2 / pk8    -DPC_PEAKS=1 / 2 / 8
#   smp128 / smp1024   -DPC_SAMPLE=128 / 1024
#   pcw32 / pcw384     -DPC_WSAMPLE=32 / 384
python3 tests/bench/scripts/gen_stress.py stress/
python3 tests/bench/scripts/bytes_phase.py bin raw/bytes_stress.txt 4 tests/bench/scripts/jobs_stress.txt stress
python3 tests/bench/scripts/bytes_phase.py bin raw/bytes_extra.txt 4 tests/bench/scripts/jobs_extra.txt clips
sh tests/bench/scripts/campaign.sh clips bin raw          # hours; run nothing else meanwhile
python3 tests/bench/scripts/collect.py raw && python3 tests/bench/scripts/plot.py && RAW=raw python3 tests/bench/scripts/panel.py
python3 tests/bench/scripts/dashboard.py
```

Versions: v10hc = v0.10-dev before the phase-correlation refinement fix (hill climb); v10dev = current source.
