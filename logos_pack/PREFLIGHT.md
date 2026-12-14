# Pre-flight: open items before release

State: v10gc, bitstream 10 (unreleased), `.lgf` v2 (8-bit) and v4 (10-bit; v3 read), spec §1–85. V1 ships at ≤ 1080p with the preset in RESULTS.md § V1.
Item letters match the first pre-flight list (Dec 2026); its full text is in git history.

## Open

| # | item | status / next step |
|---|---|---|
| E3 | Freeze | Freeze bitstream 10, bump the version, write a normative format document and conformance streams (encoded vectors + md5) |
| 5.3 | Batch path | `lp_encode_frames` / `lp_decode_frames` never run with the default history and panel. Make them reachable, or replace them with GOP-parallel decode once keyframe intervals exist (AUDIT_V1 5.3). With panel off they work, but the encoded bytes depend on the thread count (decisions from the frame threads + 4 back; −0.45…+0.94%, fixed per count); decoding is exact. Accepted |
| C2 | Field comparison | Still v0.10 numbers: 8 of 10 wins against the best of 16 codecs. Re-run after the freeze |
| C3 | Camera gap | Closed for YUV sources by the native layouts (spec §71): ducks is 0.95× FFV1 in its own 4:2:0 (1.41× on rgb24). Remaining: RGB sources (an RGB crop of ducks is 1.46× FFV1: FFV1's RCT on chroma upsampled from 4:2:0) and camera noise (raw low bits 26% of the bytes; VP9 wins on entropy coding) |
| C12 | Encoder speed, planar files | The constant channels of the planar layout (spec §71) cost +32% encode time against the RGB path (decode +6%). Skip their search and residuals in the encoder; no bitstream change |
| C13 | 10-bit decode speed | Built (spec §77, P5d, `.lgf` v4): static low-pair tables (compact records chosen per frame), speculative next contexts, 8×8 kernel tiles, planes in bands of about 256K samples on worker threads, and the low pair of frame t decoded while the base of t+1 decodes (`lgf_codec_push`). 4 threads: 1.5–2.2× P5c (neon 1080p 4:4:4 28.5 fps vs 14.5; 4:2:0 33.4 vs 15.7; the top 8 bits alone about 35); 1 thread 1.12–1.26× (low-pair loop 18–20 → 9–11 ns per sample; carmixed 0.6). Size +0.016% (4:4:4) / +0.028% (4:2:0) total, worst nocturne +0.32% / +0.47%. Measured during the build: bands cost +0.01% where restarts every 8 frames cost 0.3–0.5%, so restarts stay at keyframes; cut restarts gain 0.06% per cut with static tables, not built. Next: the 10-bit decode is now limited by the base layer (S1, spec §78: top 8 bits 0.70× at 4 threads on neon, whole 10-bit file 0.87×); SIMD for activity / join / copies (about 8 ms per 1080p 4:4:4 frame); a deeper pipeline for 4K |
| S2 | 8-bit decode speed | S1 built (spec §78): output-identical decoder speed-ups; 0.61–0.80× the time at 4 threads, 0.77–0.90× at 1 (mc3 1080p 240 fps, csgo 60). Left: slices 76–90% busy at 4 threads (9 slices); the group decoder is throughput-bound: about 66 instructions per symbol at near the core's retire width (spec §80); latency changes (§79) and instruction-level rewrites (−4.5% instructions) do not show in time. SIMD tile lanes probed (§81): 40% fewer group instructions but 1.0–1.3× slower; the limit is the number of independent chains (4 tiles). Next lever: two slices' groups interleaved per thread, not built. GPU route (§82): contexts reset per group, so group checkpoints as side metadata (38 B each) give 900–2040 units per 1080p frame for 2–11% of the file, paid only by GPU-bound streams; no GPU in this environment, not started. gem branch reviewed (§83): its v6.3 codec is 1.1–2.8× larger, 4–7× faster to encode; nothing merged; its rectangular partitions were already measured here (§65, under 0.4%). Probe code removed from src (§84). Next: frames in flight with the tile store (the model already lags `LP_DELAY` frames; the batch decoder runs only without store, map or panel) |
| C6 | Robustness | ASan+UBSan, TSan, clang -Werror, thread determinism and mutation fuzz (starcraft, sparkselevator; mask split: parallax3, sprites, text_scroll) are clean. `.lgf` v2 layouts (spec §71): ASan+UBSan damage fuzz of planar / 4:4:4 / gray / RGB / truncated files at 1 and 4 threads (606 runs) and TSan (threaded damaged decode, CLI decode / verify / encode, unit tests) are clean. `.lgf` v3 10-bit (spec §73): ASan+UBSan damage fuzz of 4:2:0 / 4:2:2 / 4:4:0 / 4:4:4 / gray / real-clip files at 1 and 4 threads, including mutations of the low-pair section alone, plus 8-bit regression files (540 runs), TSan (threaded damaged decode, plane threads, CLI decode / verify / encode, unit tests) and ASan CLI per 10-bit route are clean. `.lgf` v4 10-bit (spec §77): ASan+UBSan damage fuzz of v4 4:2:0 / 4:2:2 / 4:4:0 / 4:4:4 / gray / 1080p real-clip files (8 bands per plane), v3 and 8-bit regression files, through decode and the pipelined push at 1 and 4 threads, including mutations of the low-pair section alone (596 runs, 4340 damaged frames), clang UBSan fuzz subset, TSan (threaded damaged decode and push, CLI decode / verify / encode, unit tests), ASan CLI per 10-bit route at 1 and 3 threads, gcc / clang and 1 / 4 thread byte identity are clean. The ASan unit-test run found a leak in `lowpair4_copy` (encoder only, not used by `lgf`), removed with the counts it copied. S1 (spec §78): the same suite on the S1 source (596 fuzz runs, 0 faults; TSan; ASan CLI; clang ctest), and decoded pictures and encoded bytes identical to P5d on every test file, also from a baseline x86-64 build without SSSE3. Sustained fuzzing is still needed |
| C8 | Encoder reproducibility | Encoder decisions use doubles. Bytes are identical across thread counts and gcc/clang on x86; other platforms are untested (any output still decodes exactly) |
| W | Windows | The CLI's Windows paths (child processes without a shell, binary stdout, clock) build with MinGW-w64 `-Werror`, argument quoting verified by round trip (spec §85); not yet run on Windows (Wine does not start here). Next: `python3 web/tests/test_app.py` on a Windows machine (MSVC and MinGW builds) |
| A | Private clips | `clip`, `hgame` and `hui` exist only in this container. The V1 set is re-fetchable (`make_v1set.sh`) and the stress set regenerable (`gen_stress.py`) |
| E4 | Container | Audio, several streams, variable frame rate: not in `.lgf` (v2) |
| — | 4K / 8K tuning | Panel budget done (§64). Next: encoder speed at 4K (`chan_cost` 41%, sub-pel 18%) |

## Compression items not built

| item | measured | status |
|---|---|---|
| 6-tap sub-pel filter | — | never probed |
| Two-part split with a cut at 4 / 8 / 12 px (§65) | real clips −0.34%, fence_pan −16%, parallax3 −10.5% | covered by the mask split (§67): straight cuts are 4×4-block masks |
| Decoder-derived mask modes in the spare mask codes: average of A and B, causal per-pixel switch (§67) | screen −0.96% with signalled masks vs −0.62% (probe estimate) | probed; the switch adds serial per-pixel decoder work |
| Mask cost: REPEAT pricing, per-row mask contexts (§67) | < 0.05% (contexts) | open |
| Entropy contexts (previous-frame tile heat, adaptive top LSB) | 0.3–0.8% | rejected for decode cost; ducks may need them |
| Empty-slice state (44 B per slice per frame) | static-frame floor | open (§46 C4) |
| Weighted prediction (fade), value-map shrink, tile-scoped map, zoom | stress clips only | open |

## Closed

| # | item | resolution |
|---|---|---|
| C4 | Keyframe interval and long runs | `.lgf` keyframes (`--key auto`, 1–10 s) reset the decoder, so damage costs at most the rest of a segment. Long runs (spec §85): 2000 real camera frames, 3600 synthetic, 1200 10-bit; exact, memory flat, every keyframe seek and damaged-frame recovery identical in the WebAssembly decoder |
| P2/P3 test | App end to end | `web/tests/test_app.py` (`ctest -L app`): 38 checks over server, CLI, WebAssembly decoder and Chromium UI; found and fixed a script injection through file names, a job list broken by long non-ASCII names, percent-encoded download names (spec §85) |
| A | Version control | Source, results and scripts are in logosgf (`logos_pack/`) |
| B | Spec debt | The spec covers every built feature (§49–64) |
| C1 | Overfitting | Tuning matrix (§55) plus the V1 held-out set (15 AOM CTC clips): no OVERFIT flags; header coding −1.27% on unseen clips |
| C5 | Fast presets | Re-measured on V1: fast1 +0.82% size for about −33% encode time; fast2 not recommended |
| C7 | Decoder memory | Memory cap built (§62); high-res panel budget (§64) |
| D | Gate wake, header coding, intra block copy, split tile, mask split | Built: §57, §61, §59, §60, §67 |
| E1, E2 | File format and CLI | `.lgf` container (header, keyframe index, `include/lgf.h`) and the `lgf` CLI (any ffmpeg input, decode, info, verify); test window and browser player in `web/` (docs/APP_ROADMAP.md) |
| C9, C10 | Tuning data vs uploads; native colour layouts | Built (spec §71): `.lgf` v2 records the layout and colour tags; the CLI stores each source in its own pixel format (planar 4:2:0 / 4:2:2 / 4:4:0 / 4:1:1, YUV 4:4:4, gray, RGB; 20 formats verified); the player converts for display only (within 1 level of zimg). 0.41–0.62× the RGB path; smaller than FFV1 on native 4:2:0 on all 10 stream files |
| C11 | Bit depth | Built (spec §73, P5c): 10-bit YUV and gray stored losslessly (top 8 bits + the low pair, §72 key); `.lgf` v3 (adaptive range coder) since P5d written as v4 (spec §77: static tables, bands, pipelined decode; ±0.03% size) and still decoded; 0.943× FFV1 / 0.903× x264 on 4:4:4, 0.926× / 0.928× on 4:2:0. 12-bit, 10-bit RGB and 10-bit 4:1:1 still need `--depth8`. Decode speed: C13 |

## Scope

The polyform / GF-kernel library (spec §1–13) and image compression through it are not used by the codec; image work is
deferred. Address tables (skip-map probabilities) are the first use of the "address expands to a table" idea.
