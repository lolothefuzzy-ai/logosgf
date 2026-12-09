# Pre-flight synthesis (before polish, hardcore testing and push)

> **Update Dec 2026 (V1):** the codec source is now in the logosgf repository (`logos_pack/`). Spec through §63.
> Held-out data exists: 15 AOM CTC clips (`make_v1set.sh`) plus 14 held-out/form-factor clips and 24 stress clips.
> The memory cap is built (§62). V1 ships at ≤ 1080p with the preset in RESULTS.md § V1. 4K/8K tuning, keyframe
> interval, seek index and the batch-path decision (AUDIT_V1.md 5.3) are next. Sections below are the earlier state.

Scope: everything measured from v0.6 through v10sk (spec §1–48 in `LOGOS_core_spec_from_notes.md`, `tests/bench/RESULTS.md`,
`tests/bench/results/*`). State of the source: `tests/bench/versions/logos_pack_v10sk.c` (bitstream 10, unreleased).

## A. Blocking: the work is not under version control
- The codec source tree is not a git repository. This repository (origin
  github.com/lolothefuzzy-ai/logosgf), holds a LICENSE and a README. The codec, results and version snapshots exist only
  in this container (23 MB).
- Test corpus: 11 GB of clips + 1.9 GB stress clips live in the session scratchpad, which is temporary. The stress set is
  regenerable (`gen_stress.py`); the AOM CTC and Xiph clips can be re-fetched (sources in tests/bench/README.md, no fetch
  script); `clip`, `hgame` and `hui` are private captures and `pan` / `scroll` are built from `clip`: not reproducible
  outside this container.
- Needed: copy into the logosgf checkout on a branch and commit locally (no push), a fetch/derive script for the corpus,
  and a durable copy of the private clips.

## B. Documentation debt
- The spec stops at §48 (v0.10). Not recorded there: multi-reference panel (v10mr..mr5), coupled-cost gate and its
  calibration, depth-aware gate fix, code audit (−373 lines, −11%), skip-map coding (v10sk), sc-gap decomposition,
  header-entropy and lookahead studies. They exist only as `tests/bench/results/*.txt`.
- RESULTS.md "against the field" and the stress tables are v0.10 / v0.10-dev numbers. README and the format comment in
  `include/logos_pack.h` are partly updated (skip map only).

## C. Not yet validated (measured on too little, or not at all)
1. **Overfitting.** Every tuned constant (MREF_* search, gate, cost model NS_* fitted on 5 clips, PC gate, skip-map
   addresses) was chosen on the same 10 clips. No held-out set.
2. **Field comparison is stale.** Last run v0.10: 8 of 10 wins against the best of 16 codecs (sc −5.3% to x264-veryslow,
   ducks −1.5% to VP9). Since then: panel, depth gate, skip map. Stress-vs-field table is v0.10-dev (pre quarter-pel).
3. **ducks gap never analysed** (natural camera noise; LSBs are 26% of its bytes and coded raw; VP9 wins on entropy coding).
   sc gap is decomposed (`sc_gap.txt`); ducks is not.
4. **Scale and duration.** 4K untested (spec §18: "untested at 4K"); nothing longer than 120 frames; the encoder makes only
   the first frame a keyframe, there is no keyframe interval, and recovery after a bad frame is "resume at the next
   keyframe" (§46 R2) — an archive with one damaged frame never recovers.
5. **Fast presets** not re-measured since the panel (sc encodes ~2× slower with it; `fast` only tightens MREF_BAR).
6. **Robustness.** Unit corruption tests are stopped by the CRC before any parser runs. A first CRC-valid mutation fuzz
   (3000 frames, panel on/off, 4 threads, ASan+UBSan, `scratchpad/fuzz/fz.c`) is clean; still needed: sustained fuzzing,
   TSan / scalar / clang runs since the panel and skip map, the batch path with the panel off at scale.
7. **Hostile-stream memory.** The decoder has no memory cap (panel up to 32 frames at any size, store up to 2^20 tiles =
   768 MiB); `hist_alloc` frees the old store before range-checking (state changes on a rejected frame).
8. **Encoder reproducibility.** Decoder is integer-only; encoder decisions use doubles (gate, skip-map address choice,
   cost model), so bytes may differ between compilers or platforms (both still decode exactly).

## D. Open compression items, by measured potential
| item | measured | status |
|---|---|---|
| panel gate wakes too late on short motion clips | forced live: subpel_pan −73%, shake −21%, fence_pan −7% (tuning matrix) | found Dec 2026, not fixed |
| header entropy coding (no lookahead: carry / exact / address, vector prediction) | headers −34…−65%: ~0.4–1.5% of file on small-header clips, ~0.7% sc | designed, not built |
| intra block copy (whole tile) | text −14%, desktop −6.5%, mc3 −1.2%, 52-clip geomean −0.63% | built Dec 2026 (v10ibc, spec §59) |
| 8×8 split: quarters with their own source (t-1, panel frame or IBC), one residual | 52-clip geomean −2.2%: text −26%, shake −13%, mc3 −2.4%, csgo −1.1%, sc −0.3% (probe said 0.9–1.2%: 1 B vectors and header coding not built) | built Dec 2026 (v10split, spec §60) |
| 6-tap sub-pel filter (x264's) | — | open since §48, never probed |
| entropy contexts (prev-frame tile heat, adaptive top LSB) | 0.3–0.8% | rejected for decode cost; ducks may need it |
| empty-slice state (44 B/slice/frame) | static-frame floor | open (§46 C4, skip-map half done) |
| weighted prediction (fade), value-map shrink, tile-scoped map, zoom | stress clips only | open |

## E. Product gaps (needed for a usable release, independent of ratio)
- No file format: frames are raw packets. No stream header (size, rate, frame count), no index for seeking, no container
  for several streams (§33 (d)).
- No CLI to encode a file, decode it and verify it; no y4m / ffmpeg input. Tools are benchmarks (`lp_bench`, `lp_mx`).
- No normative format document and no conformance streams (encoded vectors + md5) for an independent decoder.
- Bitstream 10 has changed since the benchmarked v0.10 (panel, reference prefixes, skip-map modes): freeze, then bump.

## F. Scope check
- The polyform / GF-kernel library (spec §1–13) and image compression through it are not used by the codec; image work was
  set aside for later. Address tables (skip-map probabilities) are the first use of the "address expands to a table" idea.

## Decisions since this list (Dec 2026)
- A (version control): repo stays docs-only until testing is complete; preliminary docs on branch `docs/preliminary`.
- C4: 4K is a v2 shipping requirement, tabled.
- C7: the decoder memory cap is inferred from the machine's available memory, decoder side (spec §54).
- C1: `tests/bench/scripts/tune_matrix.py` is the held-out check for new test data (spec §55).

## Suggested order
0. Version control + corpus durability (A).
1. Catch up the spec and RESULTS (B).
2. Build header coding (D1, designed); probe 6-tap (cheap) before deciding on partitions.
3. Held-out corpus, ducks gap, keyframe interval, 4K and long runs (C1, C3, C4).
4. Freeze the format: version, normative spec, conformance vectors (E).
5. Hardcore testing: fuzzing, sanitizers, field + stress re-runs, decoder memory cap (C2, C6, C7).
6. File format + CLI (E), then push.
