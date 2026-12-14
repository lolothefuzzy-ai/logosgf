# logos_pack benchmark results

All numbers are measured on this machine:
- 4-core Xeon VM at 2.1 GHz, ffmpeg 6.1.1, libaom 3.8.2;
- every cell verified lossless (memcmp or md5).

Method and reproduction: [README.md](README.md). Raw tables: `results/*.csv`. Charts: `charts/*.png` (and `.svg`).

Interactive: `dashboard.html` (Overview, Compare any two configurations, Frontier per clip, Versions, Tuning heat
map (any tuning or V1 run; size, encode/decode time or decoder memory), Memory frontier (per resolution class), Speed vs
resolution, V1 step (header coding, encoder speed), Stress, Reliability; hover for values, table view, light/dark). Chart panel, one question each:

| question | chart |
|---|---|
| Are we winning on balance (speed and size together)? | `charts/q1_quadrant` |
| Win or loss per clip against the best of 16 codecs | `charts/q2_size_vs_best` |
| What is the speed/size frontier on each clip? | `charts/q3_frontier_encode`, `q3_frontier_decode` |
| What did each iteration buy, and what did it cost the decoder? | `charts/q4_versions` |
| Which feature buys what ratio, at what encode time? | `charts/q5_waterfall` |
| Can the timings be trusted? | `charts/q6_reliability` (+ `results/interference.csv`) |
| Does it scale with threads? | `charts/q7_threads` |
| Where does extra effort stop paying? | `charts/q8_sweeps` |
| Is every codec actually lossless? | `charts/q9_lossless_status` |
| V1: what does decoder memory buy? | `charts/q11_mem_frontier` |
| V1: ratio per unseen clip | `charts/q12_v1_ratio` |
| Mask split: gain per clip, search variants, review panel | `charts/mask_findings.html` |
| V1: did header coding hold on unseen data? | `charts/q13_v1_version` |
| V1: what do presets / value-map modes cost? | `charts/q14_v1_modes` |
| V1: speed and memory vs resolution | `charts/q15_speed_res`, `q16_mem_res` |
| Heat map: every knob × every clip (tuning matrix) | `charts/q17_tune_heatmap` |
| Heat map: V1 variants × unseen clips | `charts/q18_v1_heatmap` |

## V1 held-out set, 1080p preset (Dec 2026; spec §63)

15 AOM CTC 4:4:4 sources no constant was tuned on (`scripts/make_v1set.sh`). V1 ships at ≤ 1080p; 4K/8K tuning is
deferred. 11 clips in scope (360p–1080p, tall 2048×2732 / 1920×2560 screens, 10-bit camera, game, CG), 60 frames,
auto slices. 209 cells, all lossless. Data: `results/v1/`; charts `q11`–`q16`.

| question | answer | chart |
|---|---|---|
| Does more decoder memory pay? | No. panel 32 + history 2^20 (5× memory): −0.009%. panel 8: +0.021%, panel 4: +0.088%, panel off: +0.885% (starcraft +3.4%, smithy +2.9%); history off +0.033% | `q11_mem_frontier` |
| Default mem_limit? | **Flat 1 GiB stays.** Defaults need 112–406 MiB counted (1080p 214 MiB). At 8K the panel budget already holds it under 1 GiB (872 MiB) | `q11`, `q16_mem_res` |
| Header coding on unseen data (v10split → current)? | **−1.27% geomean, every clip smaller**: nocturne −2.82%, appbrowsing −2.59%, carmixed −1.56%, maps −1.53%, cosmos −1.28%, starcraft −1.22%, photobrowsing −1.03%, sparkselevator −0.85%, motorcycle −0.47%, smithy −0.44%, neon −0.16% | `q13_v1_version` |
| fast presets? | fast1 +0.82% size for about −33% encode time (lanes, contended); fast2 +2.56% for about −45%, but photobrowsing +12.8%, maps +4.8% | `q14_v1_modes` |
| Value map trial? | Never loses: always-on +0.000…+0.014%, off = trial on all 11 | `q14_v1_modes` |
| Speed at 1080p (1 / 4 threads)? | encode 2.1–3.1 / 6.2–7.9 fps; decode 14–20 / 38–55 fps; 720p encode 3.4 / 8.4–9.9, decode 27–40 / 72–101 | `q15_speed_res` |
| Memory touched vs counted? | 1080p: 164–212 MiB RSS growth vs 214 MiB counted | `q16_mem_res` |
| Compression ratio | screens 23–250:1, camera 2.6–6.8:1, game / CG 3.6–6.1:1 | `q12_v1_ratio` |

**High resolution (spec §64):**
- At 4K/8K (camera and a 4K screen mosaic), panel depth 4–5 equals 16 to within 0.001%, and history off costs ≤ 0.02%.
- The encoder panel budget is now 128 MiB with a floor of 4 frames.
- Effect: decoder memory 4K 553 → 293 MiB, 8K 872 → 777 MiB. Bytes are identical on all 17 V1 clips except 8K (+0.001%).

**Encoder speed (v10gc):**
- A G-channel cost cache cuts encoder instructions by 5.2–5.5% with identical bytes.
- A lower-bound pre-check was tried and rejected: the bound was too loose and cost +12% (`results/v1/encoder_speed.txt`).

**Rectangular partitions (probe, spec §65, `results/rect_probe.txt`):** off-centre two-part splits (cut at 4 / 8 / 12
px, two vectors) −0.34% geomean on 11 real clips (mc3 −1.4%, csgo −0.65%), fence_pan −16%, parallax3 −10.5%. Four
strips add only 0.05%. Joint-searched halves in today's syntax: −0.14%. Not built.

**Shape families per content / resolution (probe, spec §66, `results/shape_probe.txt`):** the same shapes win in every
class and resolution (free 4×4-grid mask, then cuts); gains differ by content: screen −0.66%, cg −0.45%, game −0.43%,
camera −0.11% geomean, against a free-mask ceiling of −1.6…−5.2%. Class dictionaries do not beat a global one in
leave-one-clip-out cross-tests; per-stream adaptation is the lever. Not built.

**Presets dialed for V1 (1080p):**
- **default**: hist 17, panel 16, vmap 0 (trial), mem_limit 1 GiB, auto slices, fast 0.
- **fast**: `fast = 1` (+0.8% size, about a third less encode time).
- **fast = 2 is not recommended** (up to +12.8% on screen content).

## Main-line steps since v0.10 (bitstream 10; spec §49–67)

Field and stress tables further down are still v0.10 / v0.10-dev numbers; re-run once the format is frozen.

| step | what | measured (120 frames, h17, 1 slice; size vs previous step) | results file |
|---|---|---|---|
| v10mr4 | multi-reference panel t-2..t-17 + coupled decode-cost gate | sc −3.10%, pan −1.80%, clip −1.21%, csgo −0.83%, mc3 −0.11%, scroll −0.10%; decode flat (noise) | `multiref_probe.txt`, `timing_v10mr4.txt` |
| v10mr5 | gate depth fix (judge a live panel only once it holds the deepest winning frame) | scroll −1.12%, mc3 −0.38%, bbb −0.02%; decode 0.998× / 1.005× (cache-sim) | `code_audit.txt` |
| audit | dead / reasonless code removed (−373 lines, −11%), batch path tested with panel off | bytes identical | `code_audit.txt` |
| v10sk | skip map coded: 3 contexts (left, above, previous frame), 6-bit address per context into a fixed probability table, binary rANS | pan −2.55%, hui −1.92%, clip −1.83%, scroll −1.71%, mc3 −0.79%, bbb −0.64%, hgame −0.51%, sc −0.10%; stress text_scroll / desktop_idle −15.6%; decode +0.6% (cache-sim) | `skipmap_coding.txt` |
| v10sk2 | call/tail-call check: no recursion, call overhead < 0.3%; panel slots no longer zeroed at allocation; value-map remap only of readable buffers | bytes identical; ~1–1.5 ms less per decoder open; memcheck 1.3M errors → 0 | `call_profile.txt` |
| v10sk3 | panel gate starts live after a keyframe, no backoff for that start, probes every 4th frame | subpel_pan −73.1%, shake −9.9%, fence_pan −7.4%, rotate −3.4%; tuning clips −0.13% (worst bbb +0.065%); real held-out / form factors ≤ 0.25%, never larger; encode +3%, decode +0.5% (game) | `gate_start.txt` |
| v10ibc | intra block copy (0xB_, 4 B): exact 16×16 copy from the reconstructed part of the frame, any slice above; table gated by copies per coded tile | auto slices, 52 clips: −0.63% (held-out −0.79%); text_scroll −13.95%, checker_dither −7.71%, desktop_idle −6.51%, mc3 −1.22%; camera 0; worst parallax3 +0.077%. Encode +0.5…+4.5% (scroll +12.8%), decode instructions −7…−42% where used | `ibc_build.txt` |
| v10split | split tile (0x9_): four 8×8 quarters, each from t-1, a panel frame (ref in the quarter's nibble) or the current frame, one 16×16 residual; both composites (t-1 only, panel allowed) costed exactly | auto slices, 52 clips: t-1 quarters −1.96% (held-out −2.30%), panel quarters a further −0.29%: text_scroll −26.1%, shake −8.8% / −4.4%, fence_pan −9.5% / −2.4%, parallax3 −7.6% / −1.9%, sprites −6.6%, mc3 −2.4%, hgame −2.0%, csgo −1.1%, bbb −0.8%, sc −0.3%, camera −0.15…−0.3%; worst +0.004%. Encode +14…+18% (SSE2 quarter SAD), fast preset +1…+5%; decode instructions flat to −32% | `split_build.txt` |
| v10mask | mask split: a split tile carrying two sources (t-1 / panel vector or colocated) and a 16-bit 4×4-block mask; candidates include the neighbour vectors | 49 clips, 30 frames, auto slices: real −0.55% (tuning −0.68%, held-out −0.37%), stress −2.33%: fence_pan −22.4%, parallax3 −10.6%, sprites −7.1%, mc3 −1.68%, csgo −0.98%, bbb −0.94%; worst fade +0.007%. 60-frame windows: held-out −0.39% (95% CI −0.51…−0.27). Encoder instructions +5.6…+10.7%; decode time and memory unchanged | `mask_split.txt` |

Studies: sc gap to x264 decomposed (`sc_gap.txt`); tile-header entropy coding (`header_entropy.txt`), later built (§61).

Robustness this round: new tests `test_far_ref` (long-distance reference, exposed the gate bug), `test_batch` and
`test_integrity` with panel −1; a CRC-valid mutation fuzz (3000 frames, panel on/off, ASan + UBSan) found nothing.

### Tuning matrix, first run (v10sk, `scripts/tune_matrix.py`, `results/tune_*.csv`)

24 variants × 38 clips (10 tuning clips + 4 value-mapped variants = "tuned"; 24 synthetic stress clips = "held-out"),
≤ 120 frames, h17, 1 slice; 912 cells, all verified lossless. Geometric-mean size change vs shipped settings
(negative = smaller):

| variant | tuned | held-out | all |
|---|---|---|---|
| panel_off | +0.961% | +6.798% | +4.610% |
| panel_8 | +0.040% | -0.024% | -0.000% |
| panel_32 | +0.124% | +0.095% | +0.106% |
| lambda_05 | -0.160% | -0.072% | -0.104% |
| lambda_2 | +0.313% | +0.043% | +0.143% |
| decay_075 | -0.044% | +0.000% | -0.016% |
| decay_094 | +0.116% | +0.000% | +0.043% |
| ramp_2 | +0.000% | +0.000% | +0.000% |
| ramp_8 | +0.000% | -0.000% | -0.000% |
| patience_2 | +0.064% | +0.000% | +0.024% |
| patience_8 | -0.089% | -0.000% | -0.033% |
| wake_200 | +0.029% | +0.000% | +0.011% |
| wake_500 | +0.000% | +0.000% | +0.000% |
| force_live | -0.539% | -7.089% | -4.727% |
| top_2 | +0.091% | +0.087% | +0.088% |
| top_5 | -0.030% | -0.106% | -0.078% |
| eval_1 | +0.096% | +0.052% | +0.068% |
| eval_3 | -0.014% | -0.021% | -0.018% |
| bar_12 | +0.607% | +0.172% | +0.332% |
| pcgate_3 | +0.253% | +0.058% | +0.130% |
| pcgate_12 | -0.027% | -0.088% | -0.066% |
| qfilt_bil | +0.193% | +0.527% | +0.404% |
| qfilt_bic | +0.428% | +0.126% | +0.237% |

Findings:
- **The gate woke too late on short motion clips** (fixed in v10sk3). Panel forced live: subpel_pan −73.1%, shake −21.2%, fence_pan −7.4%
  (30–60 frames). The panel starts asleep and the dry-run probe runs every 8th frame, so on short clips it wakes late or
  not at all. Panel off: subpel_pan +183%, fence_pan +31.5%: the panel itself is the mechanism; the gate is the gap.
- No OVERFIT flags: no knob step helps the tuning clips while hurting held-out ones.
- Small consistent wins: MREF_LAMBDA 0.5 (−0.16% / −0.07%; weighs decode cost less: needs a decode-cost check),
  MREF_TOP 5, MREF_EVAL 3, PC_GATE 12 (−0.03…−0.11%, encode cost not measured here).
- Shipped settings confirmed: panel 16 (8: ±0.04%, 32: +0.1%), both quarter-pel filters (+0.2…+0.5% for one),
  MREF_BAR 16 (12: +0.3%), MREF_RAMP / MREF_WAKE flat.
- Real held-out clips: see § V1.


<!-- MATRIX -->
## v0.10 against the field (isolated timing, 1 thread)

`v0.10+h17+S1`: bitstream 10 (CRC-32C, value map with in-frame extension, phase-correlation gate 6, direct symbol table +
16-bit rANS refill, quarter-pel motion with a per-tile bilinear/bicubic filter), history 2^17, 1 slice, 120 frames, best of 3,
pinned to CPU 2 with nothing else running. Competitors: best of the 16 reference codecs on each clip by ratio (slow codecs'
sizes from the bytes phase, their speed only timed on mc3 and pan). Every cell lossless.

| clip | logos_pack v0.10 ratio | enc fps | dec fps | best other codec | its ratio | its enc / dec fps | ratio vs best |
|---|---|---|---|---|---|---|---|
| bbb | 41.544 | 19.6 | 113.6 | x264-veryslow | 38.619 | 3.23 / 48.5 | ✓ +7.6% |
| clip | 130.141 | 75.4 | 289.6 | aom-lossless-c6 | 113.828 | — / — | ✓ +14.3% |
| csgo | 2.758 | 2.6 | 17.9 | jxl-e7 | 2.576 | — / — | ✓ +7.1% |
| ducks | 1.859 | 7.0 | 42.7 | vp9-lossless | 1.887 | 0.24 / 6.47 | ✕ -1.5% |
| hgame | 56.138 | 21.2 | 99.4 | vp9-lossless | 37.176 | 1.0 / 39.55 | ✓ +51.0% |
| hui | 133.565 | 82.1 | 343.5 | vp9-lossless | 115.533 | 2.63 / 129.59 | ✓ +15.6% |
| mc3 | 56.416 | 24.5 | 105.4 | x264-veryslow | 56.097 | 4.71 / 64.83 | ✓ +0.6% |
| pan | 179.128 | 55.0 | 407.8 | aom-lossless-c6 | 161.026 | 4.0 / 265.49 | ✓ +11.2% |
| sc | 6.361 | 11.2 | 47.9 | x264-veryslow | 6.719 | 3.4 / 21.24 | ✕ -5.3% |
| scroll | 125.665 | 53.1 | 245.9 | vp9-lossless | 112.023 | 2.12 / 120.24 | ✓ +12.2% |

**8 wins of 10** (was 6 before this round: csgo and mc3 flipped). Losses: sc −5.3% to x264-veryslow (detailed texture;
x264 has 6-tap sub-pel, multi-reference and partitions), ducks −1.5% to VP9 (natural camera noise). Where that rival
was timed at 1 thread (8 clips), we encode 3.3–31× and decode 1.5–6.6× faster than it.

### What this round changed (same session, against v0.10-dev re-timed alongside)

| clip | size | encode speed | decode speed | 4 threads, auto slices: enc / dec |
|---|---|---|---|---|
| bbb | −6.75% | 0.64× | 1.29× | 1.20× / 3.23× |
| csgo | −12.01% (value map + quarter-pel) | 0.59× | 1.34× | 1.62× / 3.47× |
| sc | −3.16% | 0.82× | 1.42× | 1.99× / 3.88× |
| mc3 | −1.94% | 0.75× | 1.05× | 1.18× / 2.24× |
| ducks | −1.35% | 0.71× | 1.61× | 1.79× / 3.84× |
| hgame | −0.19% | 0.84× | 1.26× | 1.66× / 2.89× |
| pan | −0.09% | 0.72× | 1.08× | 1.05× / 1.34× |
| clip / hui / scroll | −0.02 to −0.04% | 1.32× / 1.30× / 1.01× (gate) | 1.15× / 1.26× / 1.10× | 1.9× / 2.1× |

- **Decode:** 1.05–1.61× faster. The direct slot→symbol table and the 16-bit refill each give 1.07–1.27×, together
  1.15–1.51× (`results/decode_ab_lut_r16.txt`). Against v0.6 the decoder is back to ×0.69 (was ×0.52), see `q4_versions`.
- **Encode:** quarter-pel search with both filters costs 16–41% on motion clips; the gate saves 0–32% on static ones.
  `fast1` recovers only 3–17%: it does not touch the sub-pel search. A fast preset needs a single-filter search.
- **Session drift:** the same v0.10-dev build ran 0.94–1.13× (encode) and 1.01–1.18× (decode) the campaign's speed in this
  session (`results/v10_session_drift.csv`), so cross-session speed comparisons carry about ±15%. The table above compares
  within one session only.

### Measured this round (results/*.txt)

| change | result | file |
|---|---|---|
| PC gate 3 → 6 quiet frames | mc3 +2.75% → 0.00%, bbb +1.0% → +0.04% vs always-on; keeps 22–51% encode saving on static clips | — (in-source comment) |
| Preset sweep | fast1 ≤ 0.2% size except bbb +2.6%; fast2 +5–9% (rejected); history off +4–10% (rejected) | `bytes_presets` (raw) |
| Symbol table + 16-bit refill | decode 1.15–1.51×, size −0.001…−0.008% | `decode_ab_lut_r16.txt` |
| Quarter-pel, bilinear | bbb −6.6%, csgo −4.2%, sc −2.5%, mc3 −1.7%, ducks −1.3% | `qpel_ab.txt` |
| + bicubic, chosen per tile | bbb −6.8%, csgo −4.5%, sc −3.2%, mc3 −1.9%, ducks −1.4% | `qpel_ab.txt` |
| Entropy contexts (prev-frame heat, tile border, top low bit) | all < 1% even scored generously; would cost decode speed: rejected | `entropy_context_probe.txt` |
| 8×8 motion partitions | 0.2–2.0% at honest header cost, encode +20–40%: rejected | `partition_probe.txt` |
| Value-map extension instead of drop | 1-pixel overlay +4.29% → +0.05% | `smoke_overlay.txt`, `smoke_vmap_matrix.txt` |

### Open flaws (measured, not fixed)

- **Value map keeps unused ranks:** 12 one-frame values cost csgo +2.6% for the rest of the stream (a map never shrinks).
- **Composite streams:** a 384×216 full-range webcam inset on csgo removes the whole value-map gain (one map per channel per
  frame is the wrong scope). Bicubic-scaled game windows have no value lattice at all.
- **Encode speed on motion content:** csgo 2.6 fps, ducks 7 fps at 1 thread. Realtime capture is out of reach; we are an
  archive transcoder.
<!-- /MATRIX -->

## Stress suite: which mechanism breaks which codec

24 synthetic clips (`scripts/gen_stress.py`; manifest in the generator's output), each isolating one mechanism:
- 1 thread;
- 7 logos_pack configurations and 13 reference codecs;
- 480 cells, sizes only (deterministic).

Charts: `charts/stress_matrix.png` (every codec × every clip, size relative to the clip's best) and
`charts/stress_gaps.png` (logos_pack vs the best other codec, per mechanism). Table: `results/stress_summary.csv`.

**Average gap over the 24 mechanisms** (geometric mean of size ÷ best size on that clip):

| codec | mean gap | best on | worst clip (gap) |
|---|---|---|---|
| **logos_pack v0.10-dev hist 17, 1 slice** | **×1.29** | 8 | subpel_pan (×12.9) |
| logos_pack v0.10-dev hist 17 (9 slices) | ×1.31 | 0 (ties the 1-slice row) | subpel_pan (×12.9) |
| x264 veryslow qp 0 | ×1.38 | 3 | grain_pan_fast (×3.41) |
| logos_pack v0.10-dev, no history | ×1.38 | 0 | subpel_pan (×12.9) |
| x265 slow lossless | ×1.43 | 4 | text_scroll (×3.17) |
| logos_pack v0.10-dev, no phase correlation | ×1.45 | 0 | subpel_pan (×12.9) |
| VP9 lossless (cpu-used 0) | ×1.47 | 1 | checker_dither (×5.83) |
| logos_pack v0.9 | ×1.53 | 0 | subpel_pan (×12.9) |
| AV1 libaom lossless (cpu-used 6) | ×1.54 (22 clips) | 3 | checker_dither (×6.67); **2 FAIL** |
| logos_pack v0.6 | ×1.75 | 0 | subpel_pan (×15.4) |
| ZMBV | ×3.60 | 3 | subpel_pan (×26.9) |
| JPEG XL e7 / WebP / FFV1 / PNG / UT Video / JPEG-LS / QOI / QT RLE | ×4.7 to ×8.9 | 0–1 | static, desktop_idle (×50 to ×195) |

- logos_pack has the smallest average gap of any codec, but also the single worst cell of any inter codec.
- The trend across iterations is monotone: v0.6 ×1.75 → v0.9 ×1.53 → v0.10 ×1.29.
  - Phase correlation alone: ×1.45 → ×1.31.
  - History: ×1.38 → ×1.31.

### Where logos_pack loses (ranked) and why

| clip | gap | winner | mechanism | evidence / probe |
|---|---|---|---|---|
| subpel_pan | ×12.9 | x264 | 0.5 px/frame pan: frame t−2 is an exact 1-px shift of t. x264 reaches it with 16 references; LOGOS has 1. | Probe `mref`: 98.7% of changed tiles have an exact match only in t−2. Synthetic: on real clips only 0–1.4% (see Direction probes). |
| fence_pan | ×1.99 | x265 | disocclusion: background uncovered behind moving posts, visible 3–4 frames earlier off-grid; motion edges inside 16×16 tiles | `mref`: 6.2% of changed tiles exact only in t−3/t−4; 34% have no exact match anywhere (needs partitions smaller than 16×16) |
| tiny (40×24) | ×1.59 | ZMBV | fixed per-frame cost (header, skip map, 44 B per slice) | review C4: about 100 B/frame floor at tiny sizes |
| shake | ×1.54 | x264 | random camera jumps of up to ±24 px | `mref`: 8.6% exact only in t−2..t−4 |
| checker_dither | ×1.49 | ZMBV | 1-px patterns and 4-level dither: MED mispredicts every pixel; LZ (zlib) wins | review C5: no palette / value-map mode |
| zoom / rotate / fade | ×1.47 / ×1.42 / ×1.39 | x265 | no sub-pel, no affine motion, no weighted prediction | review C3; `subpel` probe |
| desktop_idle | ×1.28 | AV1 | per-frame floor: raw skip-map bits (1020 B at 1080p) | review C4 |
| water | ×1.15 | JPEG XL | natural texture with no block motion: the intra context model decides | JPEG XL's MA-tree contexts beat MED + heat-context rANS; FFV1 ×1.13 |
| parallax3 | ×1.12 | VP9 | 3 motion layers; LOGOS sends 2 global vectors | — |

### Where logos_pack wins and why

- **cuts_abab ×0.47 vs VP9:**
  - The scenes return 19 frames later, beyond x264's 16 references; x264 is at ×2.67 and AV1 at ×2.41.
  - The v0.9 tile store re-finds them. Without history LOGOS is at ×2.28.
- **gray_grain ×0.93:** R = G = B. libx264rgb, x265, VP9 and AV1 code 3 independent planes and land at ×2.8–2.9. LOGOS codes R and B from G; FFV1's RCT gives ×1.10.
- **two_fast_layers ×0.91, grain_pan_fast ×0.99:**
  - Phase correlation finds ±150 px vectors. Without it LOGOS is at ×2.47 and ×4.11.
  - x264 is at ×3.41 on grain_pan_fast because the motion is beyond its search range.
- **static ×0.90, odd_size ×0.89, hue_shift ×0.96, int_pan_large ×0.99:** skips, edge tiles, cross-channel temporal residuals, and global vectors.

### Competitors' flaws exposed

- **AV1 (libaom 3.8.2, `lossless=1`) is not reliably lossless:**
  - **noise:** the encoder emitted 1 of 30 frames, with no error at warning level; that frame is +42% larger than raw.
  - **tiny (40×24):** frames 26, 36, 46 and 59 are off by ±1 on 29 values. The dav1d and libaom decoders agree, so the encoder wrote it.
  - **Real clip sc (StarCraft, 720p, 120 frames):** frame 61 has 24,968 values off by ±1; the other 119 frames are exact.
    It is the only failure on the 10 real clips. Its size is reported but excluded from "best" and from averages.
- **RGB as three independent planes** (libx264rgb, x265 gbrp, VP9, AV1): ×2.8–2.9 on monochrome content.
- **Transform-based lossless on 1-px patterns:** VP9 ×5.83 and AV1 ×6.67 on checker_dither (4×4 WHT).
- **x265:** ×3.17 on text_scroll and ×2.76 on desktop_idle (screen content).
- **ZMBV:** best on 3 screen clips (text_scroll, checker_dither, tiny), but ×10–41 on natural motion (shake ×18, fence ×10).
- **Intra-only codecs:** ×12 to ×195 on anything temporal. JPEG XL is the best intra codec (it wins water).

## Adversarial review (spec §46)

- **No losslessness bug found.** Checked with ASan, UBSan and TSan, scalar and clang builds, and edge sizes from 1×1 to 4K.
- **Fixed:**
  - **C1:** the phase-correlation refinement missed up to 111/128 fast pans on grain, noise and text. The refinement is now an exhaustive ±d window; real clips are neutral at −0.04% to +0.09%. The pre-fix build is benchmarked as `v0.10-dev+h17+hc`.
  - **R1:** batch decode's success count depended on the thread count.
  - Stale spectra after a batch encode.
- **Open:**
  - **A1 (fixed after this campaign, bitstream 10):** the campaign builds have no integrity check. Now every frame carries a CRC-32C (4 B) and a corrupted frame is rejected before it changes decoder state.
  - **C2–C6, S1–S3:** see spec §46.

## Long runs and the app end to end (Dec 2026; spec §85)

`scripts/long_run.py` + `scripts/long_check.js`, `results/long_runs.jsonl`; 4 threads, `--key auto`.

| input | frames | encode fps | decode fps | encoder / decoder memory | keyframes | WebAssembly decode |
|---|---|---|---|---|---|---|
| real camera 720p50 4:2:0 (4 Xiph sequences joined) | 2000 | 10.3 | 82.4 | 258.5 / 187.4 MiB, flat | 40 (1.0 s, 2.4% of bytes) | all frames, 40 seeks identical; 3 damaged frames resumed at the next keyframe |
| synthetic 720p60 4:2:0 | 3600 | 30.7 | 348.8 | 168.9 / 105.5 MiB, flat | 60 (1.0 s, 2.2%) | all frames, 60 seeks identical; 3 damaged frames resumed |
| synthetic 360p30 10-bit 4:2:0 | 1200 | 20.2 | 181.9 | 68.9 / 56.6 MiB, flat | 40 (1.0 s, 3.6%) | (in the app test) |

App end to end: `logos_pack/web/tests/test_app.py` (`ctest -L app`), 38 checks pass in about 20 s, including the
browser player's canvas compared pixel for pixel with the native decoder after seeks (WebGL, 2D canvas, one thread).

## Review of the gem branch (Dec 2026; spec §83)

`scripts/gem_compare.sh`, `results/gem_compare.txt`. Its standalone codec (v6.3) against logos_pack, 30 frames 4:4:4,
4 threads, byte-exact: v6.3 is 1.81× (sc), 2.84× (mc3), 1.69× (csgo), 1.65× (bbb), 1.09× (ducks) larger, encodes
4–7× faster, decodes at parity. Its GF(32) bucketing on frame-0 luma: 0–1.5% over its own MED + Rice, and 3–47%
behind logos_pack in bits per pixel. Build issues found: clang `-Werror` (POSIX clock, unused function), probe needs
`<stddef.h>` on gcc/Linux.

## GPU split points (Dec 2026; spec §82, measured, nothing built)

`scripts/s1_gpu_units.py`, `results/s1_gpu_units.jsonl`, chart `charts/s1_gpu_units.png` (`scripts/s1_gpu_plot.py`).
A checkpoint (8 rANS states + 2 offsets, 38 B) at a group boundary makes that group an independent decode unit.
Largest-frame units and metadata cost, checkpoint every group: csgo 2040 / 3.3%, neon8 1799 / 6.4%, bbb 1530 / 7.4%,
mc3 1404 / 10.7%, ducks 900 / 2.3%, sc 858 / 6.6%. Every 4 groups: 355–512 units, 0.6–2.6%. Today: 6–9 (slices).

## SIMD tile lanes (Dec 2026; spec §81, probe, nothing built)

`scripts/s1_simd_probe.py`, `results/s1_simd.jsonl`, charts `charts/s1_simd_time.png` and `charts/s1_simd_instr.png`
(`scripts/s1_simd_plot.py`). Identical output in every run. Time / scalar, median of 5 alternating rounds:

| variant | file | 1 thread | 4 threads |
|---|---|---|---|
| plane-1 pass, 4 lanes | mc3 / bbb / csgo / neon8 | 1.12 / 1.04 / 1.18 / 1.17 | 1.08 / 1.05 / 1.10 / 1.06 |
| plane-0/2 pass, 8 lanes | | 1.05 / 1.15 / 1.09 / 1.12 | 1.11 / 1.07 / 1.02 / 1.00 |
| both, gathers | | 1.23 / 1.18 / 1.21 / 1.31 | 1.11 / 1.19 / 1.19 / 1.21 |
| both, scalar loads | | 1.15 / 1.15 / 1.18 / 1.13 | 1.03 / 1.12 / 1.10 / 1.08 |

csgo instructions / scalar (callgrind): 0.92, 0.83, 0.74, 0.80. Fewer instructions, more time: lanes put the 4 tile
chains into one longer chain.

## Symbol speed: per-symbol cost (Dec 2026; spec §80, nothing built)

Breakdown by removal (`scripts/s1_symbol_ablation.py`, `results/s1_symbol_cost.jsonl`; replayed symbols, identical
pictures; share of the frame at 1 thread): `slut` read 7–14%, rANS update + refill 13–25%, counts + context 5–15%,
loop skeleton 4–14%; the group decoder 40–58% in all (mc3, bbb, csgo, neon8). csgo: 66 instructions per symbol
(callgrind), at near the core's retire width. One-load `cum` and a single 64-byte context stride cut 4.5% of the
instructions and are time-neutral (0.98–1.03×).

## S1 probes: keeping the symbol table hot (Dec 2026; spec §79, nothing built)

Three patched copies of the S1 tree against S1 (`scripts/s1_lut_probes.py`, `results/s1_lut_probes.jsonl`;
median after/before ratio over mc3, bbb, csgo, neon8; identical output in every run):

| probe | 1 thread | 4 threads |
|---|---|---|
| decoder context in a 2 MiB huge page | 0.94–1.00× | 0.97–1.01× |
| pool workers pinned to cores | 0.98–1.01× | 0.94–1.03× |
| L1 first-level symbol table (64 blocks per context; 6.9–11.0% of symbols fall back) | 1.03–1.18× | 1.02–1.16× |

The first two are within noise; the third is slower. The table's L2 reads are hidden by the four lockstep tile
chains, so it is already hot enough.

Perfect-prefetch ceiling (`scripts/s1_oracle_probe.py`, `results/s1_oracle.jsonl`; symbols replayed from a log
instead of read from the table, identical pictures; another host, 7 rounds): 1 thread 0.89–0.95×, 4 threads
0.87–0.98×. At most 5–11% is in the lookup; prefetching it is not built.

## S1 built: base-layer decoder speed, output-identical (Dec 2026; spec §78)

The 8-bit decoder (also the top 8 bits of 10-bit files) without any format or model change. Decoded pictures and
encoded bytes are identical to the P5d build on every test file (spec §78, Checks).

Changes:
- slice jobs write the output planes directly (`lp_decode_planes`), instead of a serial deinterleave after the
  frame;
- tile-store update in parallel hash and copy passes around the serial table pass;
- the store in huge pages (Linux): most of its update time in short clips was first-touch page faults;
- SIMD residual rows in reconstruction;
- a branch-free low-bit reader when the group's bits are known to lie in the buffer;
- the symbol table is rewritten only where a boundary moved (it stays in the slice threads' caches).

Setup:
- This VM after a restart: 4 vCPUs, Xeon at 2.3 GHz. Absolute times differ from the tables below; compare only
  within this table.
- Each cell alternates the P5d and S1 builds, 5 rounds. Each run is 6 decodes of the file; time = the sum of
  each frame's fastest decode.
- Data and scripts: `results/s1_bench.jsonl`, `results/s1_phases.jsonl`, `scripts/s1_bench.py`, `scripts/s1_dt.c`,
  `scripts/s1_phases.py`.

| clip | 1 thread: ms/frame | ratio | 4 threads: ms/frame | ratio | 4 threads: fps |
|---|---|---|---|---|---|
| mc3 1080p screen | 11.5 → 9.3 | 0.79× | 6.5 → 4.2 | **0.61×** | 155 → 240 |
| bbb 1080p cg | 7.3 → 5.9 | 0.77× | 4.1 → 2.7 | **0.70×** | 243 → 366 |
| sc 720p game | 20.6 → 18.6 | 0.90× | 8.6 → 6.9 | **0.80×** | 116 → 145 |
| ducks 720p camera | 23.8 → 20.0 | 0.84× | 10.7 → 7.8 | **0.72×** | 93 → 128 |
| csgo 1080p game | 54.4 → 47.7 | 0.90× | 22.4 → 16.7 | **0.76×** | 45 → 60 |
| neon8 1080p (10-bit source, top 8 bits) | 56.6 → 44.5 | 0.79× | 22.5 → 15.7 | **0.70×** | 44 → 64 |
| neon 1080p 10-bit 4:4:4 (whole file, 4 frames) | 134.1 → 122.7 | 0.92× | 48.6 → 42.1 | **0.87×** | 21 → 24 |

- Ratio: median over 5 alternating rounds (ranges in the data file). ms/frame: the best of the rounds.
- 4:4:4 sources, 30 frames (neon8: 10). The pictures hash the same before and after in every run.
- The 10-bit file gains less: its low pair (`src/lowpair4.c`) is not part of S1.
- Phases at 4 threads after S1 (`results/s1_phases.jsonl`):
  - frame setup 0.2–0.6 ms;
  - slices busy 76–90%;
  - store update 0.4–1.9 ms with a new codec, 0.3–1.0 ms once the store is mapped.

**Decode**
- 4 threads: 0.61–0.80× the time on the 8-bit clips (mc3 155 → 240 fps, bbb 243 → 366, csgo 45 → 60).
- 1 thread: 0.77–0.90×.
- The 10-bit file: 0.92× (1 thread) and 0.87× (4 threads); its low pair is not part of S1.
- Browser module: +9.5 KiB (120.6 → 130.0 KiB).

**Measured and not kept**
- Symbol from the 34 B cumulative table instead of the slot table: 99% fewer simulated L1 misses, but 7–16% slower.
  The L2 hits were already hidden by the 4 interleaved tile chains.
- Left-neighbour symbol held in a register with a combined context table: 1–5% slower.
- Entropy loop specialised for full groups and unrolled: neutral at `-O3`, +19 KiB in the browser module.

**Limits** (phase timers, 4 threads)
- The slice jobs keep the threads 76–90% busy: 9 slices on 4 threads.
- Each job also runs about 1.5× slower when four run at once (shared host cores or memory bandwidth).
- The entropy decode is latency-bound, about 12 cycles per symbol on csgo.
- Next, S2 (not built): frames in flight with the tile store.

## P5d built: static low-pair tables, kernel tiles, bands, pipelined decode (Dec 2026; spec §77)

`.lgf` version 4 for 10-bit files (`src/lowpair4.c`); version 3 files still decode. Contents:
- static tables (S3 coding; each frame either keeps the tables or sends new ones fitted to it, by enumeration);
- speculative next contexts and 8×8 kernel tiles;
- low-pair restarts at keyframes only;
- planes split into bands of about 256K samples, each decoding on its own thread;
- `lgf_codec_push`: the low pair of frame t decodes while the base of t+1 decodes.

Setup:
- P5c and P5d builds on the same frames, as in the P5c table below: 10 frames, 4K: 3.
- Every file verified identical to its source at 1 and 4 threads.
- Decode fps from `lgf verify`.
- Data and script: `results/p5d_bench.jsonl`, `scripts/p5d_bench.py`. Low-pair harness, bands and cuts:
  `results/lowpair4_{rt,bands,cut}.jsonl`, `scripts/lowpair4_{rt,cut}.c`.

| clip | format | file vs P5c | low pair, bits | decode fps, 4 threads (P5c → P5d) | 1 thread |
|---|---|---|---|---|---|
| carmixed | 4:4:4 | −0.05% | 0.0013 → 0.0002 | 16.1 → **35.7** | 7.4 → 18.5 |
| carmixed | 4:2:0 | +0.03% | 0.458 → 0.458 | 19.3 → **41.4** | 11.3 → 18.2 |
| nocturne | 4:4:4 | +0.32% | 1.325 → 1.334 | 109.6 → **181.5** | 54.1 → 68.2 |
| nocturne | 4:2:0 | +0.47% | 1.241 → 1.252 | 126.8 → **190.5** | 85.0 → 107.3 |
| neon | 4:4:4 | +0.01% | 1.248 → 1.248 | 14.5 → **28.5** | 5.9 → 7.3 |
| neon | 4:2:0 | +0.09% | 1.481 → 1.484 | 15.7 → **33.4** | 9.2 → 11.0 |
| cosmos | 4:4:4 | +0.06% | 1.798 → 1.800 | 16.9 → **30.4** | 6.7 → 8.2 |
| cosmos | 4:2:0 | +0.06% | 1.887 → 1.890 | 19.1 → **37.2** | 10.1 → 12.0 |
| sparkselevator | 4:4:4 | +0.02% | 1.944 → 1.945 | 31.6 → **48.8** | 12.7 → 15.3 |
| sparkselevator | 4:2:0 | +0.04% | 1.963 → 1.965 | 36.6 → **77.0** | 21.2 → 23.7 |
| smithy | 4:4:4 | +0.02% | 1.904 → 1.905 | 14.9 → **25.5** | 5.9 → 7.4 |
| smithy | 4:2:0 | +0.00% | 1.896 → 1.896 | 16.1 → **32.7** | 9.5 → 11.1 |
| meridianshore (4K) | 4:4:4 | +0.03% | 1.828 → 1.829 | 3.2 → **5.7** | 1.3 → 1.6 |
| meridianshore (4K) | 4:2:0 | +0.01% | 1.936 → 1.936 | 3.2 → **6.9** | 2.1 → 2.4 |
| crowdrun (4K) | 4:4:4 | −0.01% | 1.998 → 1.998 | 3.3 → **5.5** | 1.3 → 1.5 |
| crowdrun (4K) | 4:2:0 | −0.01% | 1.998 → 1.997 | 3.6 → **6.7** | 2.1 → 2.4 |

**Size**
- Total bytes are +0.016% (4:4:4) and +0.028% (4:2:0).
- The FFV1 and x264 ratios of P5c are unchanged.

**Decode with 4 threads**
- 1.5–2.2× faster than P5c (4K: 1.65–2.2×; 3-frame runs).
- Neon 1080p 4:4:4: 28.5 fps; the top 8 bits alone decode at about 35 fps.
- Two full runs differed by up to 25% in single cells (VM); the ranges hold in both.

**Low-pair loop on one thread**
- 18–20 → 9.2–10.6 ns per sample.
- On carmixed it is 14.8 → 0.6 (all kernel tiles).

**Encode** is −10…+10% of P5c's time.

**Measured during the build**
- Restarts every 8 frames cost 0.3–0.5%, while bands of 144 rows cost +0.01% on neon. So bands replace restart chunks.
- Restarting at scene cuts saves only 0.06% per cut with static tables (−3.5% with the adaptive coder of §74), so it
  is not built.
- A third table candidate (fitted to all counts since the restart) gained ≤ 0.001% and cost 3–13% of the encode
  time, so it was removed.

## Static low-pair tables: compact coding (Dec 2026; spec §76, P5d step 0)

Restart every 8 frames; bits per pair against the adaptive coder with the same restarts. Table period chosen per chunk
(1, 2 or 8 frames). `results/lowpair_tables.jsonl`, `scripts/lowpair_tables.c`.

| clip | raw 12-bit tables (bound) | compact (S3: precision choice, Elias-gamma differences, previous-table prior) |
|---|---|---|
| nocturne (360p) | +1.87% | +0.49% |
| neon | +0.54% | +0.36% |
| smithy | +0.55% | +0.04% (per-frame tables) |
| cosmos | +0.24% | +0.07% |
| sparkselevator, meridianshore, crowdrun | +0.0–0.3% | −0.04…+0.01% |

What is left on neon and smithy is lost within-chunk adaptation, not table cost (the ideal static coder is already
above adaptive there). Adaptive entropy coding of the table differences gains ≤ 0.0002 bits more, so S3 is the format.

## Flashed low-pair kernels (Dec 2026; spec §75, measured; built in P5d, §77)

8×8 tiles whose whole low pair is zero, the previous frame's, or `hi >> 6`, filled with vector stores before the sample
loop (static tables + speculative contexts). `results/lowpair_kernels.jsonl`, `results/lowpair_kernel_dec.jsonl`.

| clip | kernel tiles | decode ns per sample, without → with | bits per pair, without → with |
|---|---|---|---|
| carmixed (8-bit source, zero-padded) | 100% | 9.78 → **0.36** | 0.0011 → 0.0001 |
| neon | 21% | 11.69 → 10.72 | 1.1448 → **1.1301** |
| nocturne | 4% | 11.01 → 11.12 | 1.3522 → 1.3534 |
| smithy, cosmos (grain) | 0% | unchanged | unchanged |

## 10-bit decode speed: overlap, chunks, scene tables (Dec 2026; spec §74, measured; built in P5d, §77)

PREFLIGHT C13. Full tables in spec §74. `results/lowpair_{overlap,chunk,static_dec,fast_dec,iso,spec_dec,static_spec}.jsonl`, `results/cpu_clock.txt`;
`scripts/lowpair_overlap.{sh,c}`, `scripts/lowpair_{chunk,static_dec,fast_dec,iso,spec_dec,static_spec}.c`,
`scripts/{cpu_clock,mem_bw}.c`.

| idea | result |
|---|---|
| Overlap: base of frame t+1 while the low pair of t decodes (no format change) | 1.20–1.64× at 4 threads, 1.35–1.80× with 1 thread per stage; output identical. The low stage is then the limit |
| Low-pair restart every N frames (base unchanged): chunks decode on separate cores | N = 8: +0.0–0.5% low-pair bits; N = 4: +0.0–1.0%. 4-core budget: about 22 fps 1080p 4:4:4, 33 fps 4:2:0 (today 12.0 / 13.8; top 8 alone 36 / 37) |
| Restart at scene cuts (neon → smithy → carmixed → neon, 4 frames each) | **−3.5%** low-pair bits against the coder as built |
| Static two-pass tables per scene (table sent) | +0.1–1.1% (per frame: +1.0–8.0%; one table across scenes: +10%) |
| Decoder: static tables / static + K interleaved row coders (first test, generic context code) | No speed gain (18.1–20.4 vs 18.5–20.2 ns per sample; K = 2–8: at most −10%). **Superseded by the fair test below** |
| Decoder: speculative next context (4 candidates computed while the left sample decodes; same format) | 13.1–17.1 vs 14.9–20.0 ns per sample (−13…−25%), output identical |
| Decoder: **static tables + speculative contexts (fair test)** | **8.9–10.9 vs 14.7–20.3 ns per sample (1.65–1.95×)**; two-pass bits before table cost −1.0…+0.7% |
| Machine check | 3.81 GHz effective on all 4 cores; the adaptive decoder spends about 74 cycles per sample, compute-bound (same ns per sample in cache) |
| Decoder: leaner adaptive loop (same format) | 7–12% faster, output identical |

Proposed P5d (revised, spec §74 addendum; as built, restart chunks became bands, see the P5d section above): a low-pair restart bit (every 8 frames and at cuts), a decoder pipeline with
chunk workers, speculative contexts, and static tables per scene or chunk (+0.1–1.1% with the upper-bound table cost;
measure compact table coding first). Projection on 4 cores: about 30 fps 1080p 4:4:4, about 37 fps 4:2:0 (the top-8 speed).

## P5c built: 10-bit sources stored losslessly (Dec 2026; spec §73)

`lgf encode` now keeps all 10 bits of 10-bit YUV and gray sources: the top 8 bits through the 8-bit codec, the low
pair through `src/lowpair.c` (the §72 final key, adaptive range coder). `.lgf` version 3, 10-bit files only.
8 AOM CTC 10-bit clips, as delivered (4:4:4) and converted to 4:2:0, 10 frames (4K: 3), every file verified identical
to its source. FFV1 level 3 and x264 `-qp 0 -preset medium` on the same samples. Decode fps from `lgf verify`
(4 threads); the top-8 column is the `--depth8` file. `results/p5c_bench.jsonl`, `scripts/p5c_bench.py`.

| clip | format | low pair, bits | LOGOS / raw 10-bit | / FFV1 | / x264 | decode fps (10-bit / top 8) |
|---|---|---|---|---|---|---|
| carmixed | 4:4:4 | 0.001 | 0.215 | 0.940 | **0.609** | 14.4 / 38.5 |
| carmixed | 4:2:0 | 0.458 | 0.255 | 0.919 | 0.729 | 16.8 / 43.3 |
| nocturne | 4:4:4 | 1.325 | 0.260 | 0.886 | 0.984 | 90.8 / 211.0 |
| nocturne | 4:2:0 | 1.241 | 0.238 | 0.854 | 1.032 | 103.8 / 215.8 |
| neon | 4:4:4 | 1.248 | 0.259 | 1.068 | 0.912 | 13.0 / 33.2 |
| neon | 4:2:0 | 1.481 | 0.337 | 1.041 | 0.940 | 14.1 / 36.3 |
| cosmos | 4:4:4 | 1.798 | 0.429 | 1.001 | 0.941 | 13.5 / 35.4 |
| cosmos | 4:2:0 | 1.887 | 0.496 | 1.011 | 0.953 | 15.1 / 36.0 |
| sparkselevator | 4:4:4 | 1.944 | 0.455 | 0.986 | 0.973 | 24.6 / 66.0 |
| sparkselevator | 4:2:0 | 1.963 | 0.469 | 0.925 | 0.984 | 27.1 / 64.9 |
| smithy | 4:4:4 | 1.904 | 0.381 | **0.650** | 1.046 | 10.8 / 34.2 |
| smithy | 4:2:0 | 1.896 | 0.406 | **0.631** | 1.021 | 13.0 / 31.8 |
| meridianshore | 4:4:4 | 1.828 | 0.424 | 1.076 | 0.958 | 2.5 / 7.1 |
| meridianshore | 4:2:0 | 1.936 | 0.474 | 1.041 | 0.959 | 3.1 / 7.9 |
| crowdrun | 4:4:4 | 1.998 | 0.631 | 1.012 | 0.891 | 3.0 / 7.4 |
| crowdrun | 4:2:0 | 1.998 | 0.616 | 1.007 | 0.910 | 3.0 / 7.1 |

- **Totals:** 4:4:4 **0.943× FFV1**, **0.903× x264**; 4:2:0 **0.926× FFV1**, **0.928× x264**. Per clip 0.63–1.08×
  FFV1, 0.61–1.05× x264 (§69 projection: 0.63–1.11× FFV1).
- **Low pair vs the §72 projection:** equal or better on every clip (nocturne 1.325 vs 1.334, neon 1.248 vs 1.258,
  smithy 1.904 vs 1.911); grain stays at or below 2.00 bits per pair.
- **Halving limit 4096:** within 0.1% of the best limit on every clip (`results/lowpair_limit.jsonl`,
  `scripts/lowpair_limit.sh`).
- **Encode:** +8–36% over the top 8 bits alone.
- **Decode (open, PREFLIGHT C13):** 0.35–0.45× the top-8 speed. The low pair costs 17–19 ns per sample on one
  thread (range decoding 10, contexts and updates 6, loop 1, per-frame work 2).

## Low pair by section (Dec 2026; spec §72, P5c design)

Bits per sample of the 10-bit low pair (raw 2.00). Sections are 64×64 blocks; activity is the decoder-visible
top-8 residual per section. `results/lowpair_sections.jsonl`, `scripts/lowpair_sections.py`.

| clip | per section, fresh | seeded from the previous frame | activity × relative state | + previous-frame pair | two modes |
|---|---|---|---|---|---|
| carmixed | 0.014 | 0.003 | 0.000 | 0.000 | 0.000 |
| nocturne | 1.365 | 1.351 | 1.406 | 1.370 | 1.351 |
| neon | 1.288 | 1.286 | 1.349 | 1.320 | 1.286 |
| cosmos | 1.813 | 1.799 | 1.822 | 1.820 | 1.799 |
| meridianshore | 1.846 | 1.835 | 1.833 | 1.833 | 1.833 |
| sparkselevator | 1.964 | 1.948 | 1.947 | 1.949 | 1.948 |
| smithy | 1.984 | 1.970 | 1.970 | 1.909 | 1.909 |
| crowdrun | 2.014 | 2.005 | 1.998 | 1.998 | 1.998 |

Sections correlate weakly (seeding −0.5…−1.0%); activity explains the section cost (r 0.53–0.86) and keeps grain at or
below raw.

Final P5c key (spec §72 addenda), bits per pair, warm models: 64 activity bins (16×16 tiles) × previous-frame pair ×
relative state, coarse 8 bins × previous pair until an entry holds 64 samples. `results/lowpair_flat_prev.jsonl`,
`results/lowpair_tree.jsonl`, `results/lowpair_binary.jsonl`, `results/lowpair_modes.jsonl`.

| clip | 8 × 8, no previous pair | final key | nested (Morton) tree | per-section mode (a) |
|---|---|---|---|---|
| carmixed | 0.003 | 0.003 | 0.003 | 0.051 |
| nocturne | 1.347 | 1.334 | 1.332 | 1.367 |
| neon | 1.264 | 1.258 | 1.257 | 1.320 |
| cosmos | 1.799 | 1.799 | 1.799 | 1.806 |
| meridianshore | 1.828 | 1.829 | 1.829 | 1.847 |
| sparkselevator | 1.942 | 1.943 | 1.943 | 1.947 |
| smithy | 1.964 | 1.911 | 1.911 | 1.969 |
| crowdrun | 1.998 | 1.998 | 1.998 | 2.002 |

The gain is the previous-frame pair (smithy −2.7%, nocturne −1.0%), not the nesting: a flat key matches the tree
within 0.2% at 2 table updates per sample instead of 9. The per-section mode never wins once the key carries the
previous pair, so it is dropped. Binary entry points (b1, then b0 given b1) code the same bits as one 4-symbol step.

## Native colour layouts built (Dec 2026; spec §71, P5)

`lgf encode` with the automatic layout (planar yuv420p: luma as (128, Y, 128), chroma as (U, V, 128) at its own
size), 30 frames, the 10 stream test files; every file verified identical to ffmpeg's native decode.
`results/planar_bench.jsonl`, `scripts/planar_bench.py`.

| clip | LOGOS MB | vs RGB path | vs FFV1 4:2:0 | vs plane estimate (§68) | verify |
|---|---|---|---|---|---|
| bbb | 1.75 | −48.2% | 0.11× | +0.6% | ✓ |
| clip | 0.45 | −39.8% | 0.06× | +2.5% | ✓ |
| csgo | 25.29 | −38.6% | 0.79× | +0.1% | ✓ |
| ducks | 12.58 | −52.7% | 0.95× | −0.1% | ✓ |
| hgame | 1.28 | −42.6% | 0.09× | +0.9% | ✓ |
| hui | 0.57 | −37.6% | 0.04× | +1.8% | ✓ |
| mc3 | 3.80 | −59.2% | 0.17× | −1.3% | ✓ |
| pan | 0.60 | −40.7% | 0.16× | +1.3% | ✓ |
| sc | 4.05 | −57.5% | 0.45× | 0.0% | ✓ |
| scroll | 0.53 | −40.6% | 0.07× | +2.1% | ✓ |
| **total** | 50.9 | −46.9% | 0.36× | | |

- Luma packed as three bands across the channels instead of (128, Y, 128): larger on all 10 files (+0.3 … +115%)
  though 41% faster to encode; rejected (`results/luma_bands.jsonl`).
- Speed, 10 files × 30 frames: encode RGB 16.4 s → planar 21.8 s (+32%, the constant channels; PREFLIGHT C12),
  decode 2.33 s → 2.48 s (+6%).
- Every presort route verified (yuv420p, yuvj420p, nv12, nv21, yuv422p, yuvj422p, yuyv422, uyvy422, yuv440p,
  yuv411p, yuv444p, yuvj444p, gray, rgb24, bgr24, gbrp; alpha formats flagged; yuv410p, pal8 → RGB, flagged;
  > 8 bits refused, or `--depth8`: exactly the top 8 bits).
- Player colour: within 1 level of zimg on every layout and siting (`results/player_colour.txt`).

## Complement-collapsed contexts for the low pair (Dec 2026; spec §70, rejected)

Low bits coded with their 3 neighbours as context; 6 states = 000 ≡ 111, 010 ≡ 101. Bits per low pair, adaptive
cost (`results/gf8_collapse.jsonl`, `scripts/gf8_collapse.py`):

| clip | 8 patterns | 6 states | 8 + relative state | 6 + relative state | 4-symbol pair, relative state, 64×64 statistics |
|---|---|---|---|---|---|
| nocturne | 1.579 | 1.638 | 1.385 | 1.408 | **1.365** |
| neon | 1.605 | 1.641 | 1.328 | 1.383 | **1.288** |
| cosmos | 1.947 | 1.949 | 1.823 | 1.843 | 1.813 |
| meridianshore | 1.991 | 1.991 | 1.838 | 1.881 | 1.846 |
| grain (3 clips) | 2.000 | 2.000 | 1.958–1.998 | 1.976–1.999 | 1.964–2.014 |

Collapsing loses 1–4% wherever the low bits have structure: inversion symmetry does not hold. P5c keeps the 4-symbol
pair with per-block adaptation and needs a raw escape for grain (> 2.00 bits otherwise).

## 10-bit sources: low pair as a contextual 2-bit state (Dec 2026; spec §69, not built)

8 AOM CTC 10-bit clips, all bits kept. Top 8 bits through LOGOS as today; low 2 bits as a 4-symbol state by context.
`results/tenbit_lsb.txt`, `scripts/tenbit_lsb.py`.

| clip | low pair raw → best context (bits/sample) | LOGOS 10-bit raw / context, vs FFV1 10-bit |
|---|---|---|
| carmixed (8-bit content) | 2.00 → 0.00 | 1.81× / 0.94× |
| nocturne | 1.92 → 1.37 | 1.12× / 0.90× |
| neon | 1.95 → 1.36 | 1.38× / 1.11× |
| smithy | 2.00 → 1.79 | 0.67× / 0.63× |
| sparkselevator, crowdrun, cosmos, meridianshore | 2.00 → 1.84–2.00 | 1.00–1.12× / 0.99–1.09× |

## Native colour layouts, measured (Dec 2026; spec §68; built: see above)

Same codec, yuv420p sources (the 10 stream test files, 30 frames), coded in different layouts. MB for 30 frames.
`results/native_layout.txt`, `scripts/native_layout.py`.

| clip | RGB path (today) | U,Y,V 4:4:4 | plane mode (estimate) | plane vs RGB | FFV1 4:2:0 | plane / FFV1 4:2:0 |
|---|---|---|---|---|---|---|
| bbb | 3.38 | 2.20 | 1.74 | −48.5% | 15.54 | 0.11× |
| clip | 0.74 | 0.51 | 0.44 | −41.3% | 7.87 | 0.06× |
| csgo | 41.19 | 30.58 | 25.27 | −38.6% | 32.12 | 0.79× |
| ducks | 26.59 | 15.91 | 12.59 | −52.7% | 13.19 | 0.95× |
| hgame | 2.23 | 1.48 | 1.27 | −43.1% | 14.37 | 0.09× |
| hui | 0.91 | 0.62 | 0.56 | −38.6% | 15.74 | 0.04× |
| mc3 | 9.31 | 5.83 | 3.85 | −58.7% | 22.96 | 0.17× |
| pan | 1.02 | 0.73 | 0.59 | −41.5% | 3.73 | 0.16× |
| sc | 9.51 | 6.07 | 4.04 | −57.5% | 9.03 | 0.45× |
| scroll | 0.90 | 0.63 | 0.52 | −41.8% | 7.92 | 0.07× |

The RGB path also changes 24–73% of the decoded samples (yuv420p → rgb24 → yuv420p), so it is not lossless relative
to the decoded video. Coded in its own planes, camera content (ducks) is smaller than FFV1 on the same frames.

## Direction probes (measure before building)

`probes/mref.c`, `probes/subpel.c`.

**Extra reference frames (t−2..t−4).** Share of changed tiles by the first category that applies:

| clip | exact in t−1 | already in tile store | **new: off-grid, only in t−2..t−4** | no exact match |
|---|---|---|---|---|
| clip | 2.2% | 38.3% | **0.0%** | 59.5% |
| scroll | 44.5% | 20.1% | **0.0%** | 35.4% |
| mc3 | 7.6% | 24.2% | **0.2%** | 68.0% |
| pan | 83.1% | 8.4% | **1.4%** | 7.1% |
| other 6 real clips | 0–4% | — | ≤ 0.2% | 96–100% |
| subpel_pan (synthetic) | 0.1% | 0.0% | **98.7%** | 1.3% |
| shake / fence_pan (synthetic) | 81% / 55% | 0.7% / 4.8% | **8.6% / 6.2%** | 9.5% / 34% |

**Verdict:** on real content the v0.9 tile store already captures what extra references would. Multi-reference
frames would only fix the synthetic cases, so they are **not a priority**.

**Sub-pel motion.** Residual cost proxy Σ log2(1+2|r|), with each tile taking the best of intra, integer MC and
half-pel or quarter-pel bilinear (an exact integer filter):

| clip | half-pel vs integer | quarter-pel vs integer |
|---|---|---|
| mc3 | −2.6% | **−6.2%** |
| ducks | −2.3% | −3.7% |
| sc | −2.5% | −3.4% |
| csgo | −1.6% | −2.6% |
| clip / scroll / pan / hgame / hui / bbb | −0.3 … −1.1% | −0.6 … −2.2% |
| subpel_pan (synthetic) | −48% | −50% |

**Verdict:** quarter-pel is worth about 1–6% on real content (an upper bound on the motion part). It costs a bilinear
filter on sub-pel tiles in the decoder: a real but second-tier item.

## Value map (v0.10-dev, bitstream 10)

`lp_config.vmap`:
- **Keyframes:** a channel that uses ≤ 232 values is coded as ranks, signalled by a 33-byte bitmap.
- **New value later:** if the channel's values still fit (≤ 232), the map is extended inside an ordinary frame (1 byte +
  32-byte bitmap per channel); only an overflow drops the channel's map (1 byte). Encoder and decoder both convert the
  reference frame and the tile store (rank → new rank, or rank → value) and rehash the store. A forced keyframe would cost
  far more: it threw away the reference and history, and mc3 grew by 16%. Drop-on-first-new-value cost csgo +4.29% for a
  single stray pixel; extension costs +0.05% (`results/smoke_overlay.txt`).
- **vmap = 0 (default):** the map is kept only if a trial of the keyframe coded both ways comes out smaller (the sign
  matched the whole clip's on every test clip).
- **vmap = 1:** always map.
- **vmap = −1:** off.
- Batch calls code frame by frame only while a map is live, so multithreaded batches lose nothing when the trial declines.

Sizes, 1 thread, history 17, 1 slice, every cell lossless:

| clip | off (−1) | always map (1) | trial (0, default) |
|---|---|---|---|
| csgo | 307,632,904 | 283,370,150 (−7.9%) | **−7.9%** |
| checker_dither | 2,300,650 | 1,872,670 (−18.6%) | **−18.6%** |
| sparse_hist | 33,082,189 | 30,427,600 (−8.0%) | **−8.0%** |
| text_scroll | 143,297 | +19.6% (per-channel ranks break R = G = B on gray text) | **±0** |
| desktop_idle | 159,296 | +15.3% (all of it in the keyframe) | **±0** |
| mc3 / ducks / sc / tiny / water | — | +18 B … +0.15% | **±0** |
| bbb, hui, 19 other stress clips | — | identical (no channel qualifies) | identical |

The trial never loses. It costs 2 extra intra encodes per keyframe, plus a histogram pass per frame while a map is live.
A shared map across channels (union) fixed text_scroll but halved the checker_dither gain, so it is not used.
