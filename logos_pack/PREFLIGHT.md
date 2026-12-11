# Pre-flight: open items before release

State: v10gc, bitstream 10 (unreleased), spec §1–64. V1 ships at ≤ 1080p with the preset in RESULTS.md § V1.
Item letters match the first pre-flight list (Dec 2026); its full text is in git history.

## Open

| # | item | status / next step |
|---|---|---|
| E3 | Freeze | Freeze bitstream 10, bump the version, write a normative format document and conformance streams (encoded vectors + md5) |
| C4 | Keyframe interval and long runs | Only the first frame is a keyframe, so a damaged frame is never recovered from (§46 R2). Nothing longer than 120 frames has been tested |
| 5.3 | Batch path | `lp_encode_frames` / `lp_decode_frames` never run with the default history and panel. Make them reachable, or replace them with GOP-parallel decode once keyframe intervals exist (AUDIT_V1 5.3). With panel off they work, but the encoded bytes depend on the thread count (decisions from the frame threads + 4 back; −0.45…+0.94%, fixed per count); decoding is exact. Accepted |
| C2 | Field comparison | Still v0.10 numbers: 8 of 10 wins against the best of 16 codecs. Re-run after the freeze |
| C3 | Camera gap | Mostly the RGB conversion (spec §68): on ducks decoded from H.264, LOGOS is 1.41× FFV1 on rgb24 but 0.95× FFV1 on the native 4:2:0 planes (plane-mode estimate). Remaining: camera noise (raw low bits 26% of the bytes; VP9 wins on entropy coding) |
| C9 | Tuning data vs uploads | mc3, sc and ducks (3 of the 10 tuning clips) are YUV 4:4:4 stored as U,Y,V (spec §22); uploads are YUV 4:2:0. Superseded by C10: code uploads in their own layout rather than retune for converted RGB |
| C10 | Native colour layouts | Uploads are YUV 4:2:0; the RGB path costs 39–59% in size and is not lossless relative to the decoded video (24–73% of samples change in a round trip). Plan: layout in `.lgf`, presort by pixel format in the CLI, plane mode in the codec (APP_ROADMAP P5) |
| C11 | Bit depth | 10-bit sources (phone HDR, ProRes, AV1 10-bit) are cut to 8 bits today: not lossless. Measured (spec §69): top 8 bits as today + the low pair as a context-coded 2-bit state projects to 0.63–1.11× FFV1 10-bit; raw low bits would lose (up to 1.81×). Build in P5c; until then refuse or warn on > 8-bit input |
| C6 | Robustness | ASan+UBSan, TSan, clang -Werror, thread determinism and mutation fuzz (starcraft, sparkselevator; mask split: parallax3, sprites, text_scroll) are clean. Sustained fuzzing is still needed |
| C8 | Encoder reproducibility | Encoder decisions use doubles. Bytes are identical across thread counts and gcc/clang on x86; other platforms are untested (any output still decodes exactly) |
| A | Private clips | `clip`, `hgame` and `hui` exist only in this container. The V1 set is re-fetchable (`make_v1set.sh`) and the stress set regenerable (`gen_stress.py`) |
| E4 | Container | Audio, several streams, variable frame rate: not in `.lgf` v1 |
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
| A | Version control | Source, results and scripts are in logosgf (`logos_pack/`) |
| B | Spec debt | The spec covers every built feature (§49–64) |
| C1 | Overfitting | Tuning matrix (§55) plus the V1 held-out set (15 AOM CTC clips): no OVERFIT flags; header coding −1.27% on unseen clips |
| C5 | Fast presets | Re-measured on V1: fast1 +0.82% size for about −33% encode time; fast2 not recommended |
| C7 | Decoder memory | Memory cap built (§62); high-res panel budget (§64) |
| D | Gate wake, header coding, intra block copy, split tile, mask split | Built: §57, §61, §59, §60, §67 |
| E1, E2 | File format and CLI | `.lgf` container (header, keyframe index, `include/lgf.h`) and the `lgf` CLI (any ffmpeg input, decode, info, verify); test window and browser player in `web/` (docs/APP_ROADMAP.md) |

## Scope

The polyform / GF-kernel library (spec §1–13) and image compression through it are not used by the codec; image work is
deferred. Address tables (skip-map probabilities) are the first use of the "address expands to a table" idea.
