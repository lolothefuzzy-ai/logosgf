# Pre-flight: open items before release

State: v10gc, bitstream 10 (unreleased), spec §1–64. V1 ships at ≤ 1080p with the preset in RESULTS.md § V1.
Item letters match the first pre-flight list (Dec 2026); its full text is in git history.

## Open

| # | item | status / next step |
|---|---|---|
| E1 | File format | Frames are raw packets: no stream header (size, rate, frame count), no seek index, no container for several streams (§33 d) |
| E2 | CLI | No encode / decode / verify tool and no y4m or ffmpeg input; the tools are benchmarks (`lp_bench`, `lp_mx`) |
| E3 | Freeze | Freeze bitstream 10, bump the version, write a normative format document and conformance streams (encoded vectors + md5) |
| C4 | Keyframe interval and long runs | Only the first frame is a keyframe, so a damaged frame is never recovered from (§46 R2). Nothing longer than 120 frames has been tested |
| 5.3 | Batch path | `lp_encode_frames` / `lp_decode_frames` never run with the default history and panel. Make them reachable, or replace them with GOP-parallel decode once keyframe intervals exist (AUDIT_V1 5.3) |
| C2 | Field comparison | Still v0.10 numbers: 8 of 10 wins against the best of 16 codecs. Re-run after the freeze |
| C3 | ducks gap | Camera noise; raw low bits are 26% of the bytes, and VP9 wins on entropy coding. Not analysed |
| C6 | Robustness | ASan+UBSan, TSan, clang -Werror, thread determinism and mutation fuzz (starcraft, sparkselevator) are clean. Sustained fuzzing is still needed |
| C8 | Encoder reproducibility | Encoder decisions use doubles. Bytes are identical across thread counts and gcc/clang on x86; other platforms are untested (any output still decodes exactly) |
| A | Private clips | `clip`, `hgame` and `hui` exist only in this container. The V1 set is re-fetchable (`make_v1set.sh`) and the stress set regenerable (`gen_stress.py`) |
| — | 4K / 8K tuning | Panel budget done (§64). Next: encoder speed at 4K (`chan_cost` 41%, sub-pel 18%) |

## Compression items not built

| item | measured | status |
|---|---|---|
| 6-tap sub-pel filter | — | never probed |
| Two-part split with a cut at 4 / 8 / 12 px (§65) | real clips −0.34%, fence_pan −16%, parallax3 −10.5% | probed; build and time it |
| Coded 4×4-grid two-source mask, carried contexts; decoder-derived masks (§66) | screen −0.66%, camera −0.11% (estimate); ceiling −1.6…−5.2% | probed; measure the mask cost with a context model, then causal per-stream adaptation |
| Entropy contexts (previous-frame tile heat, adaptive top LSB) | 0.3–0.8% | rejected for decode cost; ducks may need them |
| Empty-slice state (44 B per slice per frame) | static-frame floor | open (§46 C4) |
| Weighted prediction (fade), value-map shrink, tile-scoped map, zoom | stress clips only | open |

## Closed

| # | item | resolution |
|---|---|---|
| A | Version control | Source, results and scripts are in logosgf (`logos_pack/`) |
| B | Spec debt | The spec covers every built feature (§49–64) |
| C1 | Overfitting | Tuning matrix (§55) plus the V1 held-out set (15 AOM CTC clips): no OVERFIT flags; header coding −1.27% on unseen clips |
| C5 | Fast presets | Re-measured on V1: fast1 +0.82% size for about −33% encode time; fast2 not recommended |
| C7 | Decoder memory | Memory cap built (§62); high-res panel budget (§64) |
| D | Gate wake, header coding, intra block copy, split tile | Built: §57, §61, §59, §60 |

## Scope

The polyform / GF-kernel library (spec §1–13) and image compression through it are not used by the codec; image work is
deferred. Address tables (skip-map probabilities) are the first use of the "address expands to a table" idea.
