# logos_pack version history

Every saved source is in `versions/logos_pack_<tag>.c`; each compiles against the current header with `scripts/lp_mx.c`.
Bitstream 10 is unreleased, so versions after v0.10 changed the format without a version bump.

**Status key**
- **IN USE**: the live source, `src/logos_pack.c`.
- **ANCHOR**: superseded, but kept as a benchmark reference that results are measured against.
- **LINEAGE**: superseded step of the main line, kept so every gain in RESULTS.md can be reproduced.
- **RESEARCH**: an experiment, probe or rejected branch. Never in the main line, or removed from it. Kept for its
  measurements; do not build on it.

## Current

| tag | status | what |
|---|---|---|
| `src/logos_pack.c` | **IN USE** | = v10mask |
| v10mask | **IN USE** (last snapshot) | mask split: two sources + 16-bit 4×4-block mask in the split tile (escape SAME…SAME), neighbour vectors as candidates. Real clips −0.55%, held-out −0.39% at 60 frames, stress −2.33%. Spec §67, `results/mask_split.txt` |
| v10gc | LINEAGE | G-channel cost cache in the encoder: −5.2…−5.5% encoder instructions, bytes identical. clang -Werror clean (dead find_sym removed). `results/v1/encoder_speed.txt` |
| v10hr | LINEAGE | encoder panel budget 128 MiB with a 4-frame floor (4K P5, 8K P4): 4K decoder memory −47%, bytes identical up to 1080p. Spec §64 |
| v10v1 | LINEAGE (V1 snapshot) | v10mem + `PAN_BUDGET_MB` compile knob (encoder panel budget, default 512 MiB; bytes identical). V1 preset: RESULTS.md § V1 |
| v10mem | LINEAGE | decoder memory cap: counted allocator, `mem_limit` (1 GiB default), lazy encoder/decoder buffers, LP_E_MEMLIMIT, `lp_decode_mem` / `lp_frame_info`. Spec §62 |

## Main line (newest first)

| tag | bitstream | status | what it added | spec |
|---|---|---|---|---|
| v10mask | 10 | IN USE | mask split (two sources, 4×4-block mask) | §67 |
| v10gc | 10 | LINEAGE | G-channel cost cache (encoder only, bytes identical) | — |
| v10hr | 10 | LINEAGE | encoder panel budget 128 MiB, floor 4 | §64 |
| v10v1 | 10 | LINEAGE | `PAN_BUDGET_MB` compile knob | §63 |
| v10mem | 10 | LINEAGE | decoder memory cap (see above) | §62 |
| v10hdr | 10 | LINEAGE | tile headers: per-slice MTF vector index + near codes (LP_VIDX), header nibbles entropy-coded in 66 carried contexts (LP_HAC) | §61 |
| v10split | 10 | LINEAGE | split tile (0x9_): four 8×8 quarters, each from t-1, a panel frame or IBC, one 16×16 residual | §60 |
| v10ibc | 10 | LINEAGE | intra block copy (header 0xB_), sources in any slice above, gated table build | §59 |
| v10sk3 | 10 | LINEAGE | panel gate starts live after a keyframe, no probe backoff for that start, probes every 4th frame | §57 |
| v10sk2 | 10 | LINEAGE | panel slots not zeroed at allocation, value-map remap only of readable buffers (memcheck clean) | §56 |
| v10sk | 10 | LINEAGE | skip map coded: L/U/previous-frame contexts, 6-bit probability address per context, binary rANS | §52 |
| v10mref5 | 10 | LINEAGE | gate depth fix + code audit (−373 lines; all removed code is in v10mr4_preaudit) | §49–50 |
| v10mref4 | 10 | LINEAGE | coupled decode-cost gate (decayed sums, cache-sim-fitted cost model) | §49 |
| v10mref3 | 10 | LINEAGE | per-frame live flag, dry-run gate with backoff and patience, starts asleep | §49 |
| v10mref2 | 10 | LINEAGE | first panel gate (bytes saved) + decoder panel prefetch (prefetch later removed: no gain) | §49 |
| v10mref | 10 | LINEAGE | multi-reference panel t-2..t-17, no gate | §49 |
| v10 (= v10qfilt) | 10 | **ANCHOR** | v0.10 release candidate: CRC-32C per frame, value map with in-frame extend, PC gate 6, symbol LUT + 16-bit rANS refill, quarter-pel with bilinear/bicubic chosen per tile. The field comparison in RESULTS.md was run on this. The two files are identical | §48 |
| v10qpel | 10 | LINEAGE | quarter-pel motion, bilinear only | §48 |
| v10r16 | 10 | LINEAGE | decoder slot→symbol LUT and 16-bit rANS renormalisation (decode 1.15–1.51× faster) | §48 |
| v10ext | 10 | LINEAGE | value map extends in an ordinary frame instead of dropping | §48 |
| v10gate6 | 10 | LINEAGE | phase-correlation gate, 6 quiet frames (shipped) | §48 |
| v10vmap | 9 | LINEAGE | value map (keyframe rank coding of channels with ≤ 232 values) | §46 |
| v10dev | 9 | **ANCHOR** | v0.10-dev: phase-correlation global vectors, exhaustive refinement window. Stress and sweep tables are on this | §46 |
| v09 | 9 | LINEAGE | tile history: content-addressed store, kind 7 HIST | §39 |
| v08c | 8 | LINEAGE | frame-parallel batches: shared slot buffers (2 fewer frame passes) | §33–34 |
| v08b | 8 | LINEAGE | frame-parallel decoder damage tracking (skip copies only where needed) | §33 |
| v08a | 8 | LINEAGE | frame-parallel coding (separate in time): LP_DELAY carried model | §33 |
| v07c | 7 | LINEAGE | persistent thread pool | §32 |
| v07b | 7 | LINEAGE | slices (up to 16 per frame), per-context tables sent or carried | §31 |
| v07a | 7 | LINEAGE | MSB/LSB payload: bit-length symbol rANS-coded in heat × base-channel context, low bits raw | §30 |
| v06 | 6 | LINEAGE | width-side modelling (k prediction, persistence, trellis) | §20 |

## Research archive (not in the main line)

| tag | what it was for | outcome | where the numbers are |
|---|---|---|---|
| v10mr4_preaudit | v10mref4 with every compile-time path the audit removed (LP_R16=0, LP_SYMLUT=0, PC_EXH=0, LP_CURPF, LP_PANPF, LP_PPROBE, LP_MRPROBE) | removed: never ran, or ran with no measured reason | `results/code_audit.txt` |
| v10mrprobe | LP_MRPROBE multi-reference study: best match in t-2..t-32 per tile, ref-index cost, bi-prediction, cheap ref selection | led to the panel design (v10mref) | `results/multiref_probe.txt` |
| v10gate | phase-correlation gate at 3 quiet frames | rejected: −2.75% lost on mc3; 6 shipped (v10gate6) | spec §48 |
| v10hc | v0.10-dev with the hill-climb refinement of phase-correlation peaks | replaced by the exhaustive window (v10dev) | `README.md`, sweeps |
| gate-start variants (not saved; the code is in v10sk3 behind MREF_START / MREF_NOINITFAIL / MREF_PROBE, except dense early probing) | dense probing after a keyframe (MREF_START 1, MREF_EARLY 8/16), start live without the backoff fix | start live + no backoff + probe 3 shipped; dense probing rejected | `results/gate_start*.{txt,csv}` |

Analysis switches still in the live source (off by default, produce no bitstream change): `LP_IBCPROBE` (IBC / 8×8 quarter probe, §58), `LP_IBCLOG` (IBC hits per frame), `LP_IBC` / `IBC_XSLICE` / `IBC_NOSEARCH` / `LP_SPLIT` / `SPLIT_PAN` (encoder ablations; `LP_IBCLOG` also prints split wins per frame), `LP_PTPROBE` (8×8 partition
probe), `LP_DUMP` (entropy-context dumps), `LP_HDUMP` (header and skip-map dumps), `MREF_FORCE` (panel always live,
gate calibration), `LP_SUBPEL` / `LP_QFILT` / `LP_MREF` (encoder ablations).

Rejected without a saved version (measured, spec section): split SAD pre-gate and split win-rate gate (§60), 8×8 partitions at single reference (§48, superseded by the split tile, §60), frame/tile
entropy contexts (§48; reopened by the sc gap, §51), fast2 preset (§48), panel prefetch (§50), complexity-class
header presets (§53).
