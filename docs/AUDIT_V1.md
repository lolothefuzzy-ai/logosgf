# V1 audit: every functionality, with its "why"

State audited: `src/logos_pack.c` after the memory cap (snapshot `tests/bench/versions/logos_pack_v10mem.c`, plus the
`PAN_BUDGET_MB` knob added for this audit; bitstream 10, unreleased). Evidence comes from `tests/bench/results/` and
the new V1 matrix (`tests/bench/results/v1/`, unseen 4K / 8K / tall-screen / 10-bit / HDR clips, see §V1 below).

Each entry answers five questions:
- **What**: the mechanism, in one line.
- **Why**: the problem it exists to solve. If that problem is gone, the feature should go.
- **Evidence**: the measurement that justified it.
- **Cost**: code size, encode time, decode time, memory.
- **Verdict**: KEEP, KEEP (watch), REVISIT, or REMOVE candidate.

Line counts are approximate (function bodies, not counting shared plumbing).

## V1 (held-out set, ≤ 1080p): the numbers the verdicts below use

- Memory: panel off +0.885%, panel 4 +0.088%, panel 8 +0.021%, panel 32 −0.009%; history off +0.033%, 2^20 −0.000%.
  The default 1 GiB limit stays flat. Defaults need 112–406 MiB; nothing larger pays.
- Header coding (v10split → current): −1.27% geomean, every clip smaller.
- fast1 +0.82% (about −33% encode time); fast2 +2.56% (photobrowsing +12.8%); value-map trial never loses.
- Details: `tests/bench/RESULTS.md` § V1, `tests/bench/results/v1/`, charts q11–q16.

## 1. Core coding path

| # | functionality | what | why | evidence | cost | verdict |
|---|---|---|---|---|---|---|
| 1.1 | 16×16 tile grid, kinds CODED / COPY / MCRES / REPEAT | Every frame is cut into 16×16 tiles. Each tile is skipped, copied, motion-compensated, or coded from scratch. | One decision unit keeps the decoder a simple row loop, and lets slices, batches and the skip map share the same addressing. | All later gains are measured per tile. Tile size is the reason for the per-frame floor on tiny clips (stress `tiny` ×1.59). | Baseline. | KEEP |
| 1.2 | Cross-channel prediction (G base, R/B from G; kinds +8) | R and B residuals are predicted from G's residual. | Real RGB is strongly correlated. Codecs that code three planes independently lose ×2.8–2.9 on monochrome content. | stress `gray_grain` ×0.93 vs ×2.8 for libx264rgb / x265 / VP9 / AV1. | A few branches per tile. | KEEP |
| 1.3 | MSB/LSB payload, heat × base-channel context rANS (v0.7a) | The bit length is entropy-coded in a context; the low bits go raw. | A per-symbol context model on full bytes is slow. Bit length carries almost all the entropy that cheap contexts can model. | v0.7a step (VERSIONS). The entropy-context probe found a further < 1% at a decode-speed cost (`entropy_context_probe.txt`). | ~450 lines. The decode hot path. | KEEP. ducks (camera noise, raw LSBs = 26% of bytes) is the known limit. |
| 1.4 | Symbol LUT + 16-bit rANS refill | Slot-to-symbol table; 16-bit renormalisation. | Decode speed. | Decode 1.15–1.51× faster, size −0.001…−0.008% (`decode_ab_lut_r16.txt`). | 256 B LUT per context. | KEEP |
| 1.5 | Carried model with LP_DELAY = 4 | A frame's symbol counts join the model 4 frames later; tables are explicit per frame and reset at a keyframe. | Lets frames be entropy-decoded in parallel (frame-parallel batches) without giving up adaptation. | v08a step. Batch decode 3.2–3.9× at 4 threads. | Up to 4 frames of pending counts. | KEEP |
| 1.6 | Width-side modelling (k prediction, persistence, trellis; v0.6) | Predicts and persists per-tile bit widths. | Header and width overhead dominated small tiles in v0.5. | v0.6 baseline of every comparison. | Small. | KEEP |
| 1.7 | CRC-32C per frame (4 B) | Hardware CRC over the frame. A bad frame is rejected before it changes decoder state. | Without it, a damaged archive decodes silently wrong (adversarial review A1). | `test_integrity`; the fuzz harness needs it to reach the parsers only with valid CRCs. | 4 B per frame; ~0 time. | KEEP |

## 2. Motion and references

| # | functionality | what | why | evidence | cost | verdict |
|---|---|---|---|---|---|---|
| 2.1 | Block motion search ±8 + candidates | Small search around candidate vectors. | Ordinary motion. | Baseline. | Encode hot path. | KEEP |
| 2.2 | Global vectors from row/column profiles | Two global candidates per frame. | Camera pans in one cheap pass. | v0.7-era; `int_pan_large` ×0.99. | ~60 lines. | KEEP |
| 2.3 | Phase-correlation global vectors, gate 6 | FFT peak search on decimated G, gated off after 6 quiet frames. | Fast pans beyond the search range (±150 px). | Without it: two_fast_layers ×2.47, grain_pan_fast ×4.11. Gate 3 lost mc3 −2.75%; gate 6 keeps a 22–51% encode saving on static clips. | ~290 lines, encoder only. | KEEP |
| 2.4 | Quarter-pel motion, bilinear or bicubic per tile | Sub-pel MC with the filter chosen per tile. | Real motion is off-grid. | bbb −6.8%, csgo −4.5%, sc −3.2%, mc3 −1.9% (`qpel_ab.txt`). One filter only: +0.2…+0.5%. | Encode +16–41% on motion clips; a filter in the decoder. | KEEP. Encode cost is the target for a fast preset. |
| 2.5 | Tile history store (kind 7 HIST), 2^17 default | Content-addressed store of past tiles. | Content that returns after more than t-1 (scene cuts, UI). | cuts_abab ×0.47 vs VP9 (×2.28 without). Stress mean gap ×1.38 → ×1.31. | 2^17 × 788 B ≈ 103 MiB allocated; mostly untouched on short clips. | KEEP (watch). V1 shows only +0.033% when off (camera/screen with no returns); its case is UI states and scene returns (cuts_abab ×0.47). It also blocks the batch path (5.3). |
| 2.6 | Multi-reference panel t-2..t-17 | 16 past frames addressable per tile. | Off-grid content that is exact only in t-2.. (sub-pel pans, disocclusion). | subpel_pan −73%, fence_pan −7.4%, sc −3.1%, pan −1.8% (v10mr4/sk3). | 16 frames of memory (4K: 398 MiB; 8K: budget-clamped to 5). | KEEP. V1: off +0.885% (game +3.4%, camera +2.9%); 4–8 frames hold nearly all of it. High-res: shallower panel, later version. |
| 2.7 | Coupled decode-cost gate (dry run, patience, decay, wake) | The panel goes live only when bytes saved outweigh the modelled decode cost. | A live panel costs decode bandwidth. Static or simple clips should not pay for it. | Tuning matrix: knobs flat ±0.1%, no OVERFIT. Gate start/depth fixes: scroll −1.1%, shake −9.9%. | ~150 lines; floating point in the encoder (reproducibility caveat). | KEEP (watch: 7 tuned constants) |
| 2.8 | Panel budget, encoder: 512 MiB of panel frames | The encoder drops panel frames until P × frame ≤ 512 MiB. | Predates the memory cap. It bounded the encoder's own panel before decode memory was counted. | **V1**: see the memory section. | One line. Now a compile knob (`PAN_BUDGET_MB`). | KEEP, retuned (§64). Now 128 MiB with a 4-frame floor: 4K P5, 8K P4. Bytes identical (8K +0.001%); 4K decoder memory −47%. |

## 3. Screen and synthetic content

| # | functionality | what | why | evidence | cost | verdict |
|---|---|---|---|---|---|---|
| 3.1 | Value map, trial mode (vmap 0) | Channels with ≤ 232 values are coded as ranks. The map is kept only if a keyframe trial wins, and it is extended in place when a new value appears. | Games and UI use few values per channel. | csgo −7.9%, checker_dither −18.6%; the trial never loses; extension costs +0.05% instead of +4.29%. | 2 extra intra encodes per keyframe, plus a histogram per frame while live. | KEEP. Open: the map never shrinks; composite streams. |
| 3.2 | Skip map coding (3 contexts, 6-bit address, binary rANS) | Coded skip bits instead of raw ones. | The per-frame floor on static or idle content (1020 B at 1080p raw). | text_scroll / desktop_idle −15.6%, pan −2.55%, hui −1.9%; decode +0.6%. | ~150 lines. | KEEP |
| 3.3 | Intra block copy (0xB_) | Exact 16×16 copy from the already-decoded part of the frame. | Repeated glyphs and widgets inside one frame. | text_scroll −14%, checker_dither −7.7%, desktop_idle −6.5%, mc3 −1.2%; camera 0. | Encode +0.5…+4.5% (scroll +12.8%); decode instructions −7…−42% where used. | KEEP |
| 3.4 | Split tile (0x9_): four 8×8 quarters, own source each | Quarters from t-1, a panel frame or IBC, with one 16×16 residual. | Motion edges inside a tile; the sc gap to x264 (partitions). | 52 clips −2.2%: text_scroll −26%, shake −13%, mc3 −2.4%, csgo −1.1%; worst +0.004%. | Encode +14…+18%; decode flat to −32%. ~690-line encoder section. | KEEP |

## 4. Headers

| # | functionality | what | why | evidence | cost | verdict |
|---|---|---|---|---|---|---|
| 4.1 | Header run persistence (REPEAT) | Repeated tile headers are coded as runs. | Static regions repeat their header. | Baseline. | Small. | KEEP |
| 4.2 | Indexed headers (LP_VIDX): per-slice 16-entry MTF list + near entries | Vectors are coded as a list index or "near entry 0" (±7 quarter-pel). | Vectors repeat within a slice; raw 4-byte vectors dominated small-tile headers. | Part of the header step below. | Header walker ~300 lines (shared with 4.3). | KEEP |
| 4.3 | Header entropy coding (LP_HAC, 66 contexts) | Header nibbles are rANS-coded with frame tables in the carried model. The H length word carries the HAC flag. | Headers were 0.4–1.5% of the file after the payload got smaller. | Tuning clips 30f: mc3 −2.54%, parallax3 −1.80%, csgo −1.11%, text_scroll −12.7%; decode +0.5–0.7% instructions (`hdr_build.txt`). V1 held-out: −1.27%. | ~140 lines + 66 contexts. | KEEP. V1 confirmed: −1.27%, every unseen clip smaller. |

## 5. Parallelism

| # | functionality | what | why | evidence | cost | verdict |
|---|---|---|---|---|---|---|
| 5.1 | Persistent thread pool | Workers created once; the calling thread works too. | Per-frame thread creation cost dominated small frames. | v07c step. | ~90 lines. | KEEP |
| 5.2 | Slices (≤ 16 per frame, auto count) | Independent rows of tiles with their own entropy state. | Parallel encode and decode within one frame. | 4 threads auto: enc 1.05–1.99×, dec 1.34–3.88×. 1 slice vs 9 on stress: ×1.29 vs ×1.31. | 44 B per slice per frame (the floor on tiny clips). | KEEP |
| 5.3 | Frame-parallel batches (lp_encode_frames / lp_decode_frames) | Several frames in flight, with damage tracking and shared slots. | Throughput on many cores, beyond what slices give. | Batch decode 3.2–3.9× at 4 threads (v08). Tests: test_batch, test_integrity(panel=-1). **Reachability:** `batch_frames()` requires history off, no live value map and panel off; encode also requires `!enc_P`. With the shipped defaults (hist 17, panel 16) the path never runs, so every default stream decodes serially (slices only). V1: turning panel + history off costs +0.9% geomean (starcraft +3.4%, smithy +2.9%). | ~410 lines, the largest single path, with its own threading and damage logic. | REVISIT. Either make it reachable with defaults (history/panel state handed along the chain, as the carried model already is), or replace it with GOP-parallel decoding once keyframe intervals exist (independent segments need no chain). Until then it serves only an explicit "throughput" configuration. |

## 6. Safety and resource limits

| # | functionality | what | why | evidence | cost | verdict |
|---|---|---|---|---|---|---|
| 6.1 | Memory cap (counted allocator, mem_limit 1 GiB default) | Every decoder allocation is counted. Over the limit means refusal with LP_E_MEMLIMIT. The encoder shapes panel/hist so that a serial decoder fits. | A hostile or oversized stream must not make the decoder allocate unbounded memory (panel 32 × 8K + store 2^20 = 4.1 GiB). | `mem_build.txt`: serial 1080p 68.7 → 19.6 MiB, batch at 8 threads 892 → 254 MiB; bytes unchanged. V1: flat 1 GiB kept; defaults use ≤ 406 MiB. | ~140 lines; lazy buffers. | KEEP |
| 6.2 | Error codes, lp_frame_info, lp_decode_mem | Callers can tell bad data from too-much-memory, and can size memory before decoding. | Players need to choose a fallback, not crash. | test_memcap. | Small. | KEEP |
| 6.3 | Encoder lazy buffers (not counted) | Encoder-only buffers are allocated on first encode. | A decoder should not pay for encoder state. | Part of the 68.7 → 19.6 MiB result. | — | KEEP |

## 7. Encoder presets and switches

| # | functionality | what | why | evidence | cost | verdict |
|---|---|---|---|---|---|---|
| 7.1 | fast = 1 | Full search every 8th frame; MREF_BAR 12. | Encode speed. | v0.10: ≤ 0.2% size except bbb +2.6%; recovers only 3–17% of encode time. V1: +0.82% for about −33% encode time. | — | KEEP as the V1 "fast" preset. |
| 7.2 | fast = 2 | Faster gating. | Encode speed. | v0.10: +5–9% size. V1: +2.56%, photobrowsing +12.8%. | — | REMOVE candidate (or redesign); not a V1 preset. |
| 7.3 | Analysis switches (LP_PTPROBE, LP_DUMP, LP_HDUMP, LP_IBCPROBE, LP_IBCLOG, MREF_FORCE, ablation macros) | Compile-time probes. | Future measurement. | Each produced a results file. | Dead code in release builds. | DONE (spec §84): analysis probes removed, −421 lines, output identical. Tuning constants kept for the tuning matrix. |

## 8. Measurement tooling (not shipped, but it decides everything above)

| tool | why |
|---|---|
| `lp_mx.c` | One harness that links every saved version, so each version step is measured the same way. It now reports counted decoder memory and the keyframe's hist/panel. |
| `tune_matrix.py` | Size-only matrix on parallel lanes, with tuned vs held-out groups and an OVERFIT flag. Sizes are deterministic, so lanes do not bias them. |
| `run_timing.sh`, `speed_vs_res.py` | Speed only from isolated, one-job-at-a-time runs; matrix timings are contended. |
| `make_heldout.sh`, `make_v1set.sh`, `y4m2rgb.py` | Data no constant was tuned on, reproducible from public sources. |
| callgrind on dec_frame | Instruction counts are stable to 0.1% where wall-clock drifts ±15% between sessions. |
