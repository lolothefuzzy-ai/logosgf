# LOGOS Core Spec — transcribed from Notes 2025-26 (handwritten)

Status: draft v0.1. Every rule marked **[verified]** was checked exhaustively by script.
Items marked **[open]** need the author's confirmation before they are coded.

---

## 1. Units

| Unit | Bits | Field / structure |
|---|---|---|
| bit | 1 | GF(2). `0` = Persist (P, identity), `1` = Change (X, invert) |
| tib | 2 | 4 states `00 01 10 11` |
| trib | 3 | 8 states |
| nibble | 4 | 16 states = root tib + leaf tib |
| byte | 8 | 4 tibs / 2 nibbles |

## 2. The tib transition rule (notes p.3, p.16) — the core of the 8→6 claim

`result = first ⊕ next` (2-bit XOR). **[verified]** The table on p.16 is exactly XOR:

```
      00 01 10 11
  00  00 01 10 11     00 × any = any            P   (persist)
  01  01 00 11 10     01 × [1,2] = hold 1 flip 2 PX
  10  10 11 00 01     10 × [1,2] = flip 1 hold 2 XP
  11  11 10 01 00     11 × any = flip both       X
```

- "Without contention" = this table is a **Latin square** (every row and column is a
  permutation). That is the property that makes any two of {context, input, result}
  recover the third. XOR (Klein 4-group) is one choice; addition mod 4 (Z4) is the other
  group-based Latin square of order 4 (p.3 shows both `|i−j|` / `i+j` considerations).
  - XOR preserves **bit** structure (bitplanes, flags, UI masks).
  - Z4 add preserves **arithmetic** structure (gradients, pixel deltas).
  - **[open]** Make the operator selectable per tile/stream: `op ∈ {XOR, ADD4}`.
- 8→6 condition (p.16): "if the context and/or output buckets are maintained".
  Information-theoretically: 2 of the 8 bits are elided **only when the decoder can
  derive them from state it already holds**. Savings are bounded by how often that
  prediction is right, and the mode decision must be signalled (see §6).

## 3. Root-tib buckets (p.7, p.13) — this is Morton (Z-order) de-interleave

Bucket of a nibble `b3 b2 b1 b0` = `(b3, b1)`; leaf = `(b2, b0)`. **[verified]**

```
bucket 00: 0000 0001 0100 0101
bucket 01: 0010 0011 0110 0111
bucket 10: 1000 1001 1100 1101
bucket 11: 1010 1011 1110 1111
```

Implementation: `bucket = pext(nib, 0b1010)`, `leaf = pext(nib, 0b0101)` (BMI2, 1 cycle),
or SWAR masks `0xAA…/0x55…` over 64-bit words. Same op = 2-D Morton code, so a 4×4 tib
grid indexed this way is Z-curve ordered → cache-friendly tiling for free.

## 4. Nibble→byte expansion (p.14) — a linear [8,4,2] code

Rule: output tib k = `(b_k, b_{(k−1) mod 4})`. **[verified]** against all 16 rows; the map is
linear over GF(2) **[verified]**; minimum distance 2 **[verified]**.

```
0000→00000000  0100→01100000  1000→10000001  1100→11100001
0001→00000110  0101→01100110  1001→10000111  1101→11100111
0010→00011000  0110→01111000  1010→10011001  1110→11111001
0011→00011110  0111→01111110  1011→10011111  1111→11111111
```

Consequence: a byte is a valid expansion iff its 4-bit **syndrome** is 0
(low bit of tib k == high bit of tib k−1). A codeword byte costs 4 bits (8:4);
any byte = (codeword, syndrome) — this is syndrome source coding.
**[open]** Compare against extended Hamming [8,4,4] (same rate, better distance) and
choose whichever has higher syndrome-0 hit rate on real data.

## 5. Kernel lattice (p.7, p.9)

| Kernel | Descriptor | Descriptor count | Notes |
|---|---|---|---|
| 2×2 | 1 B | 256 | = raw cost; never compresses — use only as a building block |
| 3×3 | 1.5 B | 4,096 | 2×2 core + top tib + low tib + corner |
| 4×4 | 2 B | 65,536 | 2×2 + top/low nibble + top×low |
| 5×5 | 2.5 B | 1,048,576 | 4×4 + top tib + low tib |
| 6×6 | 3 B | 16,777,216 | 4×4 + top/low nibble |
| 8×8 / 12×12 (p.14) | 2 B / 3 B | 65,536 / 16.7M | via 4→8 expansion of top/low nibbles |

Generated kernels collide (p.11: "4,096 generated, some colliding (wrap/symmetrical)").
**[open]** Canonicalise descriptors to remove collisions — for rank-1 forms this saves
~1.6 bits (GF(4)) to ~3.9 bits (GF(16)) per descriptor.

## 6. Packing / header nibble (p.18, p.21–22)

Each byte = 6-bit body + 2-bit tail. A 4-bit header code selects how many tails in a
group are elided (tail implied by bucket state) and nests groups recursively:

| Header | Pattern | Ratio |
|---|---|---|
| 1000 | 6+2 | 8:8 (passthrough) |
| 0000 | 6+6+2 | 14:16 |
| 0001 | 6+6+2+2 | 16:16 |
| 0010 / 0011 | 6+6+6+2+2 | 22:24 |
| 0100 | 6+6+6+2+2+2 | 24:24 |
| 0101 / 1001 | (0101)(0101) | 28:32 |
| 0110 / 1010 | (0101)(0001) | 30:32 |
| 0111 | (0001)(0001) | 32:32 |
| 1011 | (0111)(0111) | 64:64 |
| 1100 | (0111)(1001) | 60:64 |
| 1101 | (0111)(1010) | 62:64 |
| 1110 | (1011)(1011) | 128:128 |
| 1111 | (1110)(1110) | 256:256 |

Ceiling = 6:8 (25%) when every tail is implied. Header nibble amortises over 16–256 bits.
**[open]** (a) Which tib is the tail — MSB or LSB tib? (b) Exactly what state predicts it?
Recommendation: apply to **prediction residuals** (MED / ∂²f/∂x∂y, zigzagged); there the
**top** tib is almost always `00`, so eliding the top tib is cheap and reliable, whereas the
low tib of raw pixels is the noisiest bit pair.

## 7. Selector-indexed 4→8 tables (p.18–20)  **[open]**

Pages list (tib pair, 4-bit selector) → byte. Reading: 16 selectors × 16 data values =
256 → bijective iff the 16 coset tables partition the byte space. Compression arises when
a selector **persists** across many bytes (send once, then 4 bits/byte). Harness will
check the partition property automatically once the tables are typed in.

## 8. MTL operations (p.17) — kernel instruction set

`Call C[k]`, `Index I[K]n`, `Hold/Open H`, `Delta Δ[kn,ki] = |kn−ki| ± prefix`,
`Grab G`, `Connect X[ki,kn]`, `NOT N(A)`, `Select S`, `Key E`, `Bind B`,
`Position/Move P_i/P_n/P_k` (permutations of [ni,nn,nk]).
Codec relevance: Delta, Connect, Position/Move, NOT map onto decoder ops. `Select`,
`Key`, `Bind` (model tuning / text tokens) belong to the wider LOGOS system — out of scope
for the video codec.

## 9. Corrections vs. the Gemini diagram

- Tibs `00..11` are **not** the GF(4) subfield of GF(16) under x⁴+x+1
  (e.g. 2·3 = 6 in GF(16), = 1 in GF(4)). Subfield is {0000,0001,0110,0111}.
  Use an explicit embedding map or a tower construction.
- "Persist8" set (Rule A) = even-parity nibbles = [4,3] parity code; the "catalyst" bit
  is its syndrome. Consistent with §4.

## 10. Test plan (harness, in order)

1. Exhaustive unit tests for §2–§4, §7 (bijectivity, round-trip, Latin-square property).
2. On real frames, per tile and per content class:
   - tail-predictability rate for §6 (MSB-tib vs LSB-tib, raw vs residual)
   - syndrome-0 rate: §4 code vs Hamming [8,4,4]
   - XOR vs ADD4 operator hit rate (§2)
   - generator hit rate: GF(16) rank-1+bias, outer-XOR, outer-sum mod 16
3. Net bits incl. headers vs. Rice / zstd baselines; encode/decode MB/s.

---

## 11. Results run 1 — top-tib drop on real frames (2026-12-05)

Source: `2021-12-27_17-02-21.mkv`, 1920×1080p60 stream capture (desktop UI + webcam),
H.264-decoded → RGB24, 12 sampled frames. Caveat: source is lossy H.264, so the webcam
region carries codec noise; true lossless capture will differ. Python/numpy, ratio only
(no throughput numbers — those need the C build).

Bits per byte (8.00 = no gain). Group header = 4 bits.

| Stream (full frame) | Top-tib drop G32 | Rice64 | Adaptive width G16 | Order-0 H | zstd-1 |
|---|---|---|---|---|---|
| raw | 6.66 | 5.79 | — | 5.51 | 1.00 |
| MED residual | 6.22 | 1.79 | **1.30** | 1.36 | 0.85 |
| temporal residual | 6.13 | 1.08 | **0.18** (G64) | 0.12 | 0.06 |

| Region | MED: tib-drop / Rice / adaptive | Temporal: tib-drop / Rice / adaptive | Exact 16×16 skip |
|---|---|---|---|
| webcam | 6.23 / 2.73 / **2.87** (G8) | 6.13 / 1.56 / **1.21** (G16) | 58.8% |
| UI | 6.21 / 1.64 / **1.06** (G16) | 6.12 / 1.05 / **0.09** (G64) | 94.0% |

Findings:
1. Top-tib persistence is real: on residuals 95–100% of 32-byte groups have top tib = 00.
   Fixed 6:8 therefore hits its ceiling (~6.13 b/B) — but the ceiling is the limit.
2. Persistence goes deeper than one tib: top **nibble** is zero in most groups (4.1–4.5 b/B).
3. Generalising the drop to **adaptive width** (header nibble = bit width 0–8 of the group)
   beats Rice on every stream except MED-webcam, and beats order-0 entropy on MED-full.
   It is fixed-width-per-group → SIMD bit-packing (cf. Lemire SIMD-BP128 / FastPFor,
   multi-GB/s decode) instead of Rice's serial unary loop.
4. 94% of desktop tiles are exact skips — skip layer dominates stream capture.
5. Syndrome-code membership (p.14 code vs Hamming) is high on residuals only because 0 is
   a codeword; not discriminating. Deprioritise.

Decision proposal: header nibble codes 0–8 = bit width, 9–15 = modes (skip, op XOR/ADD,
const, raw). Group size G=16 spatial, G=32–64 temporal.

## 12. Results run 2 — header-shaped packages, C reference (`logos_pack/`)

Header layout implemented: skip bit per tile; tile nibble = op(MED/LEFT/TSUB/TXOR) × shape
(row 16×1 / col 1×16 / 4×4 / 8×2); width nibble per 16-value group; group payload =
w bitplanes × 16 bits = exactly 2w bytes (byte-aligned, SSSE3 movemask pack/unpack).

Same 120 frames (1080p60 RGB24, 712 MiB), one thread, this machine:

| Codec | Ratio | Enc fps | Dec fps |
|---|---|---|---|
| **logos_pack v0.1** | 68.2:1 | **161** | **614** |
| x264 lossless ultrafast | 75.6:1 | 69 | 195 |
| x264 lossless medium | 107.2:1 | 24 | — |
| FFV1 L3 | 16.0:1 | 24 | — |
| UtVideo | 5.5:1 | 42 | — |
| zstd -1 per frame | 8.0:1 | 83 | — |

(ffmpeg figures include raw read; logos figures exclude I/O. Bit-exact verified on all frames.)
Tests: unit (SIMD == scalar pack), round-trip at odd sizes, truncation/bit-flip fuzz under
ASan+UBSan, GCC/Clang, scalar-only build.

Shape selection used every one of the 16 nibble codes; TSUB/4x4 most common (26%).
Gap to x264-ultrafast ratio (≈10%) is motion: no motion vectors yet (GMV/IBC next).

## 13. Results run 3 — N = T·L(D)·O(S) · n!·sⁿ·p (polyomino package space)

p = polyomino count for n cells (fixed, n=16: 104,592,937 → 26.6 header bits/group if free).
Tested whether richer partitions pay for their header (same frames, bits/byte, skip included):

| Partition library (per tile, + op MED/TSUB) | log2 K | full | webcam | UI |
|---|---|---|---|---|
| 4 rectangles (current) | 3.00 | 0.0731 | 0.7835 | 0.0304 |
| + 2×8 | 3.32 | 0.0725 | 0.7779 | 0.0300 |
| + 2 diagonal bands | 3.81 | 0.0724 | 0.7778 | 0.0300 |
| quadtree: each 8×8 picks {8×2,2×8,4×4} (sⁿ, n=4) | 7.34 | 0.0729 | 0.7791 | 0.0311 |
| square group size n ∈ {4,16,64,256} | 3.00 | 0.0744 | 0.7853 | 0.0337 |
| shapes × sizes | 4.00 | 0.0717 | 0.7677 | 0.0302 |

Conclusion: group geometry saturates fast — best case ≈2% over the 4-shape library.
n! (group order) gives 0 by construction (payload = sum of widths). Arbitrary-polyomino
groups cannot recover 26.6 bits/group from widths of 16 values. Keep: 5 rectangles + size
choice (≤16 codes). Spend effort on operators/motion and width-header coding instead.

## 14. Results run 4 — motion modes (logos_pack v0.2)

Added: frame header with two global vectors (G0 = row/column profile match, G1 = dominant
vector of previous frame); tile kinds COPY(candidate), MC_RES(candidate), COPY(mv),
MC_RES(mv); candidates = G0, G1, left-tile MV, top-tile MV (merge-style, 2 bits);
explicit MV via candidate-seeded diamond search with AVX2 SAD. Encoder residuals rewritten
branch-free on deinterleaved planes (MED = median(a,b,a+b−c)); shape cost via 64-bit OR folds.

Test clips built from the real capture: `pan` = 1280×720 window moving (+4,+2)/frame over
the live clip; `scroll` = list region scrolling 6 px/frame, rest of frame live.
One thread, bit-exact on all frames:

| Clip | logos v0.2 ratio | enc fps | dec fps | x264 ultrafast ratio / enc / dec | x264 medium ratio / enc / dec |
|---|---|---|---|---|---|
| clip (static desktop) | 69.0 | 136 | 605 | 75.6 / 69 / 195 | 107.2 / 24 / — |
| pan 720p | 70.8 | 282 | 1445 | 90.5 / 239 / 410 | 137.6 / 48 / 288 |
| scroll 1080p | 62.0 | 135 | 503 | 66.6 / 109 / 191 | 98.2 / 25 / 114 |

Motion detection works: pan G0 = (4,2) exact, 63% of tiles are header-only copies;
scroll G1 = (0,6).

Byte share (pan): MC_RES payload 66%, width nibbles 25%, tile header bytes 7%.
Remaining ratio gap vs x264 = entropy coding (x264 CABAC vs our raw fixed-width groups)
+ uncoded side info (width nibbles, repeated tile headers).
Next: (1) header persistence — run-length of repeated tile headers ("same as previous");
(2) width-nibble prediction from neighbour groups; (3) optional fast entropy stage
(rANS/tANS) on side info first, payload only in an archival profile.

## 15. Results run 5 — side-info persistence (logos_pack v0.3)

Frame split into three streams (H tile headers / W widths / P payload).
- H: kind 6 REPEAT(n) = "same entry as previous tile" run (persistence principle on headers).
- W: per tile (min,max) byte, then each width as (w−min) in bitlen(max−min) bits
  (the adaptive-width rule applied recursively to its own side information).

| Clip | v0.2 ratio | **v0.3 ratio** | x264 ultrafast | x264 medium | v0.3 byte share hdr / widths / payload |
|---|---|---|---|---|---|
| clip | 69.0 | **74.0** | 75.6 | 107.2 | 0.7% / 9.9% / 88.1% |
| pan | 70.8 | **84.5** | 90.5 | 137.6 | 2.2% / 16.8% / 79.6% |
| scroll | 62.0 | **66.8** | 66.6 | 98.2 | 0.7% / 10.1% / 88.0% |

Speed unchanged within noise (shared VM varies ±30% run to run: pan 245–271 enc fps,
1020–1390 dec fps). Now at parity with x264-ultrafast on ratio (ahead on scroll), with
2–3× faster decode. Remaining gap to x264-medium is payload entropy (88% of bytes).

## 16. Gemini "heat / multi-stage" ideas vs measured payload slack

Gemini (v4.0–4.2) proposed: Stage-0 heatmap (Meta Heat = residual energy) routing modes
without search; k-depth from energy `k = ⌊log2(0.7μ)⌋`; HEAT_DELTA_FOLD = fixed low-k bit
section + separate anchor/overflow section; multi-stage seed→expand keys; GF4→16→8 cascade
(gains measured on raw bitplanes only).

Measured on non-skip-tile residuals (heat-gated MED vs temporal/MC per tile), payload bits
per residual byte:

| Packing | clip | pan |
|---|---|---|
| max-width groups (current) | 1.246 | 0.671 |
| **PFor: searched k + exceptions (index + high bits)** | **0.939** | **0.452** |
| heat rule k=⌊log2(0.7μ)⌋, no search | 1.814 | 1.383 |
| Rice, best k per group | 1.678 | 1.422 |
| order-0 entropy, per-tile model (rANS bound) | 0.858 | 0.431 |

Findings:
1. Current packing is 45–56% above the entropy bound; the cause is one outlier setting
   the whole group's width.
2. Two-stage package (base low-k planes + exception patch) gets within 5–10% of the bound
   → entropy coding (rANS) is not worth its decode cost; PFor captures nearly all of it.
3. The 0.7μ heat formula is a Rice-parameter rule; wrong for bit-packing (worse than current).
   Keep heat only as an encoder router (energy estimate → skip hopeless candidates);
   choose k by exact search (9 candidates, OR/compare ops — cheap).
4. Expected effect: payload −25% (clip) / −33% (pan) → ratio ≈ 95:1 clip, ≈ 115:1 pan
   (side-info for k/exceptions not yet modelled precisely).

## 17. Results run 6 — two-stage package (logos_pack v0.4)

Group = stage 1 base (low k bitplanes, payload stream) + stage 2 exception patch (high parts
of values exceeding k, side stream). k by exact per-group cost search; shape chosen by exact
two-stage cost; exception count coded 1/3/6 bits (1 / 2–3 / 4–16).

| Clip | v0.3 | **v0.4** | x264 ultrafast | x264 medium | v0.4 enc / dec fps (1T) |
|---|---|---|---|---|---|
| clip | 74.0 | **80.7** | 75.6 | 107.2 | ~85 / ~510 |
| pan | 84.5 | **95.5** | 90.5 | 137.6 | ~155 / 800–1175 |
| scroll | 66.8 | **72.9** | 66.6 | 98.2 | ~77 / ~440 |

Now ahead of x264-ultrafast on all three clips (+5–10%), with faster encode and 2–3× decode.
Gain smaller than the §16 model predicted (−9% bytes vs −25%): side info for k and
exceptions costs more than modelled (k coding ~9%, exception count/hw/indices ~18% of bits).
Encode slowed (exact shape costing); decode ~25% slower (patch loop + side bitstream).
Open levers: k prediction across channels (R/G/B groups correlate), cheaper exception
indices, SIMD patch.

## 18. Gulp sizing (recovered notes) → codec mapping

Notes: Gulp = output batch window, stepped 8/8 → 14/16 → 16/16 → 28/32 → 32/32 (… 256);
"Generation cycles per gulp" caps search passes; "Buckets define level of decomp";
heat (Meta H0–H3, Delta ΔH) sets persistence density; heat-map granularity scales with canvas.

Search-space curve N(n) = n!·Sⁿ·p with S = 4: 4, 32, 768, 43,008, 2,211,840 for n = 1..5
→ implies p = 1, 1, 2, 7, 18 = **one-sided polyomino counts** (verified). Header cost if
all options are signalled: log2 N = 2, 5, 9.6, 15.4, 21.1 bits.

| Note concept | Codec element (v0.4) | Status |
|---|---|---|
| Gulp ratio table (6+2 tails) | §6 header table; generalised to adaptive k + exceptions | built |
| Bucket = level of decomposition | base width k per group (persistence level) | built |
| ΔH = 0 → idle | skip map / COPY / header repeat runs | built |
| Meta heat per scope | residual energy (SAD / L1) per tile | computed, not used for routing |
| Generation cycles per gulp | encoder search budget (ops × candidates × shapes × k) | fixed, not tunable |
| Velocity vs density under stress | live vs archival profiles | not built |
| Granularity ∝ canvas size | tile 16 at 1080p, 32 at 4K | untested at 4K |
| Gulp as output batch | transport batch / FEC block (LTP-RS) | transport not integrated |

## 19. v0.5 — cross-channel residuals (R,B relative to G)

Flag = bit 3 of the tile kind (kinds 0/2/4); the encoder tries cc ∈ {0,1} per op (TXOR is excluded) and keeps the exact cheaper package.
Decoder: `ev = unzz(res); if cc: R += G, B += G; cur = pred + ev`.
Tests: ctest, ASan+UBSan, scalar (-mno-ssse3 -mno-avx2), and clang -mavx2 all pass. Every clip is bit-exact.

| Clip | v0.4 | **v0.5** | Δ | x264 ultrafast | x264 medium | cc tiles | v0.5 enc / dec fps (1T) |
|---|---|---|---|---|---|---|---|
| hgame (Hades gameplay) | 23.5 | **35.0** | +49% | 22.9 | 28.8 | 21.4% | 36.7 / 207 |
| hui (Hades UI) | 92.3 | **113.1** | +23% | 83.9 | 105.2 | 3.8% | 95 / 507 |
| clip | 80.7 | **99.0** | +23% | 75.6 | 107.2 | 5.1% | 89 / 490 |
| pan | 95.5 | **122.0** | +28% | 90.5 | 137.6 | 9.0% | 154 / 858 |
| scroll | 72.9 | **92.3** | +27% | 66.6 | 98.2 | 5.8% | 83 / 466 |

- v0.5 beats x264-medium on both Hades clips. On clip/pan/scroll it is 6–11% behind x264-medium.
- Caveat: the sources are H.264 4:2:0 decodes, so the chroma is smoothed and the cc gain is inflated. True RGB/4:4:4 capture needs re-testing.
- New bottleneck: the **W (width) stream is 40.1% of bytes** on hgame (payload 58.2%, headers 1.1%). The next target is k prediction: per group, from the neighbouring group and the same group in the G channel, then code k−pred.

## 20. v0.6 — width-side modelling (k prediction + persistence + trellis)

**Offline diagnosis (hgame, bits per payload tile).**
- Old W stream: 264 bits. That is k 101 + exception flags 42 + exception patches 120 (count 16, hw 16, indices 48, high parts 40). Payload: 365 bits.
- k residual against the previous group in the same channel: R/B are zero 85% of the time, G 62%.
- Context matters: H(r | previous r = 0) = 0.71 bits, against 2.92 bits after a nonzero r.
- Persistence: the R/B k-vector equals the previous payload tile's vector 37–41% of the time. A 32-entry most-recently-used list hits 60–63%.
- Static prefix codes alone were worth only 5–9% (Python model).

**Format (v0.6).** Each channel (coded in order G, R, B) picks one mode:
- REPEAT: reuse the previous payload tile's vector;
- FLAT: one k for all 16 groups;
- TRELLIS: per-group delta symbols, with the exception flag merged into the symbol alphabet.

The encoder chooses k exactly, by Viterbi search over 9 k states using real code lengths. Exceptions are coded as:
- index sets as combinatorial ranks, ⌈log2 C(16,n)⌉ bits (the n-choose-k view);
- hw with a 2-bit / 5-bit prefix code.

The persistence state resets every frame. Pruning the trellis transitions (|Δ| ≤ 2 plus escape) is exact.

| Clip | v0.5 | **v0.6** | Δ | x264 medium | enc fps (1T) |
|---|---|---|---|---|---|
| hgame | 35.0 | **39.4** | +12.6% | 28.8 | 31 (was 37) |
| hui | 113.1 | **122.0** | +7.9% | 105.2 | 80 |
| clip | 99.0 | **108.0** | +9.1% | 107.2 | 74 |
| pan | 122.0 | **146.1** | +19.8% | 137.6 | 132 |
| scroll | 92.3 | **101.5** | +10.0% | 98.2 | 62–74 |

- **All five clips now beat lossless x264-medium.** The same caveat as §19 applies: the sources are H.264 4:2:0.
- Byte shares: the side stream is now 37–58% of bytes. This is by design: the trellis moves bits from planes into cheaper patches. The "widths" label in lp_bench now means k plus patches.
- **Costs:**
  - encode is about 15% slower. Profile: write_tile's cost table plus best_shape_exact recompute the same histograms; that can be fused.
  - **REPEAT creates a serial dependency** between payload tiles. Threading must reset pk per slice (tile row band), as is already done per frame.
- **Next levers:**
  - MRU list of k-vectors: top-4 covers 53–56% for R/B, against 37–41% for repeat-last;
  - an adaptive binary coder for the trellis symbols. The context-entropy bound suggests about 25% more on the k part;
  - fusing the histograms (speed);
  - slice-parallel encode.

## 21. Depth-decision heatmaps (v0.6), what they show

Figures are in logos_pack/viz/ (built with -DLP_DUMP and the kviz.py harness in the scratchpad).

1. **Stage 1 is mostly empty.**
   - Mean chosen k is 0.3–0.8 (G) and 0.1–0.6 (R/B).
   - P(k=0 → k=0) = 0.97.
   - The two-stage package now behaves as a *sparse position+value code*: the combinatorial rank gives the positions, the high parts give the values. Bitplanes only carry dense/edge regions.
2. **The source codec grid leaks in.**
   - Column 0 of every tile is deepest; rows 0/15 are slightly deeper.
   - Shifting the frame 8 px moves the peak to column 8.
   - Ratio drops from 47.8 to 40.1 (−16%) on the same 120 frames.
   - Our 16×16 grid sits on the H.264 macroblock grid, so skips and residuals align with the source's blocks.
   - **All numbers on these clips are flattered by grid alignment** (x264 shares that benefit).
3. **Even/odd column striping in R/B** comes from 4:2:0 chroma upsampling: the interpolated chroma columns are cheaper. It is a source artifact.
4. **Cross-channel coding** pins R/B at k=0 almost independent of G's depth. R/B channels are REPEAT 64–89% of the time.
5. **Transitions:**
   - Jumps *to* 0 from any k are frequent (8–45%) but cost the 8-bit escape. A cheap "reset to 0" symbol is an easy win.
   - Decay (k−1) is more likely than growth (k+1).
6. **scroll: rows 8–15 are much deeper than rows 0–7.** The bottom half of each tile is mispredicted (the vertical motion fits half a tile), which points at a 16×8 motion split. Its per-frame k also alternates frame to frame (duplicated/cadenced source frames).
7. **hgame frames ~190–240:** R depth exceeds G. In this red-dominant scene G is the wrong base; choosing the base channel adaptively (G or R) would fix it.
8. **Mode map:** REPEAT forms spatial blobs, FLAT is isolated tiles, TRELLIS follows edges and texture.

## 22. Pristine test set + cross-frame depth heat

**Sources** (AOM extended-chroma-format CTC set on media.xiph.org, plus Xiph derf):
- CSGO_SDR_1920x1080p60_gbrp: native RGB game.
- BigBuckBunnyStudio gbrp: RGB mixed animation/screen.
- MissionControlClip3 yuv444p: screen content.
- STARCRAFT 1280x720 yuv444p: game. The chroma fingerprint (60% of horizontal chroma pairs equal vs 32% for luma) says it was **upsampled from 4:2:0**. Treat as semi-pristine.
- ducks_take_off_444_720p50: camera, 4:4:4.

First 120 frames of each. Native planes are interleaved without colour conversion (gbrp → R,G,B; YUV → U,Y,V with Y in the G slot).

| Clip | LOGOS v0.6 | x264 ultrafast | x264 medium | FFV1 | LP enc fps |
|---|---|---|---|---|---|
| CS:GO (RGB) | 2.20 | 1.76 | 2.22 | **2.30** | 7.8 |
| BBB studio (RGB) | 32.1 | 27.3 | **36.3** | 6.0 | 43 |
| MissionControl (444) | 35.5 | 31.2 | **45.1** | 5.7 | 37 |
| StarCraft (444*) | 4.6 | 5.0 | **6.5** | 3.7 | 20 |
| ducks (444 camera) | 1.70 | 1.61 | 1.81 | **1.86** | 18.5 |

**On pristine content LOGOS sits between x264-ultrafast and x264-medium. It does not beat medium.** The earlier "beats medium" result came from the H.264-sourced test clips (grid alignment + 4:2:0 chroma; see §21).
- Noisy content (CS:GO, ducks): FFV1's context-adaptive residual coding wins by 4–9%. The payload is 80–89% of our bytes, so the gap is in residual *entropy coding*, not side info.
- Screen/game content: x264-medium is 13–41% ahead. Likely causes: sub-pel and multi-ref motion, smaller partitions, CABAC.
- Cross-channel prediction is 0% on YUV inputs, as expected. It should only run on RGB, or the encoder should learn the plane relation.
- Encode speed collapses to 8–20 fps when nothing skips.

**Cross-frame depth heat.** Conditional entropy of the chosen k (bits/group) for each context:

| Clip | spatial (previous group) | temporal, same pixel | temporal, motion-compensated | spatial + MC temporal + MC tile heat |
|---|---|---|---|---|
| CS:GO | 1.13 | 1.66 | 1.61 | 0.99 (−13%) |
| ducks | 0.94 | 1.13 | 1.13 | 0.77 (−18%) |
| StarCraft | 0.55 | 1.02 | 0.99 | 0.48 (−12%) |
| MissionControl | 0.51 | 0.82 | 0.81 | 0.45 (−11%) |
| Hades | 0.49 | 0.71 | 0.71 | 0.47 (−4%) |

- Temporal heat alone is always a *worse* predictor than spatial. k describes the residual left *after* temporal prediction, so the part of it that persists across frames has already been removed.
- As an *extra context* on top of spatial it is worth 11–18% of the k-entropy on pristine content.
- Motion-compensating the sample point adds very little (CS:GO 1.035 → 1.020) even though the kymographs show heat moving with content. A coarse MC tile-heat (3×3 tile mean) carries about as much information as the exact pixel sample.
- k is ≤ 5–10% of bytes on the hard clips, so cross-frame heat as a k-context is worth ~1% overall.
- **Its real value is elsewhere:**
  1. as the context selector for an adaptive coder of the *residual payload*. That is the FFV1/CABAC gap, and the largest byte share;
  2. as an encoder-effort router: skip expensive searches where the MC heat is cold.

Figures: viz/*_temporal.png and viz/temporal_context_summary.png.

## 23. Up-folded kernels and traces (Gemini thread, re-tested on real data)

**Claims from the Gemini thread being tested:**
- GF(4)→GF(16) up-fold followed by a GF(16)→GF(8) + 1-bit catalyst down-fold "rescues 6–40% of blocks with no GF(4) symmetry".
- Sum-trace keys and trace caching raise library hit rates.

Those numbers were measured on *raw* screenshot bit planes (G>>6, (G>>4)&3), never on what a predictive codec actually codes.

**Method.**
- The same cascade (CONST / GF4 outer-XOR / outer-MUL → GF16 outer-XOR / outer-MUL / affine → GF8 MSB- or parity-split with catalyst; Gemini's byte-cost model) was run on 8×8 blocks of two kinds of plane:
  - (a) raw planes, Gemini's setting;
  - (b) the real LOGOS residual tib planes (v&3 = stage-1 payload; (v>>2)&3).
- Data: 5 clips (CS:GO, ducks, StarCraft, MissionControl, Hades), frames 1–7.
- Exact-block LRU-256 trace cache persisting across frames, sum-trace key precision, and a complement (persistence) fold.
- Baselines: order-0 entropy H0, and order-1 entropy with the left neighbour as context (H1).

**Results, bytes per 8×8 tib block (raw = 16):**

| Clip / plane | cascade | H0 | H1 | LRU hit (from earlier frame) |
|---|---|---|---|---|
| CS:GO raw top tib | 11.1 | 15.6 | **4.9** | 29% (12%) |
| CS:GO residual tib0 | 15.9 | 15.4 | 15.2 | 0.7% (0%) |
| ducks residual tib0 | 16.0 | 15.9 | 15.9 | 0% (0%) |
| MissionControl raw top tib | 7.0 | 13.9 | **4.6** | 63% (0.3%) |
| MissionControl residual tib0 | 10.2 | 7.0 | **6.2** | 31% (23%), mostly all-zero blocks |
| Hades residual tib0 | 5.4 | 4.3 | **3.2** | 67% (60%), mostly all-zero blocks |

1. **The up-fold claim replicates qualitatively on raw planes** (18–65% fold hits). The Gemini figures were not invented, but they answer the wrong question. On raw planes a plain order-1 context coder beats the fold cascade by 1.5–2.7×.
2. **On codec residuals the folds find almost nothing:** 0.0–0.1% on CS:GO and ducks; 3–19% elsewhere, mostly constant blocks. In every residual case the cascade costs *more* than even the order-0 entropy. Prediction (MED/TSUB/motion) has already consumed the symmetry the up-fold would expose. Hop-up-to-fold-down works on the source, not on the residual.
3. **Traces:**
   - Sum-trace key precision equals the exact-hit rate within 1–3 points, so the sum trace adds no information beyond exact matching.
   - Cross-frame trace-cache hits on residuals come almost entirely from all-zero blocks, which our k=0 / skip / REPEAT paths already code for ~free.
   - The complement (persistence) fold adds ≤0.3%.
   - Trace caching does not pay on residual data.
4. **Where the gap actually is:** entropy of the residual values given a *local heat* context. Heat = log-quantized |left|+|top|+|topleft|/2, already-decoded neighbours, 16 levels, plus the base channel's same-pixel magnitude.

| Clip | H0 | H given heat | H given heat + base channel | LOGOS v0.6 actual | FFV1 |
|---|---|---|---|---|---|
| CS:GO | 3.87 | 3.59 | **3.49** | 3.68 | 3.48 |
| ducks | 4.40 | 4.32 | **4.29** | 4.69 | 4.30 |
| StarCraft | 2.11 | 1.81 | 1.77 | (payload only) | |
| MissionControl | 1.18 | 0.90 | 0.87 | | |
| Hades | 0.82 | 0.55 | 0.51 | | |

All values are bits per residual value. The LOGOS and FFV1 columns are whole-stream bits per byte, which is comparable here because CS:GO and ducks have 0% skip.

The heat-context entropy lands **exactly on FFV1** for CS:GO and ducks, so it accounts for the whole FFV1 gap (5% on CS:GO, 9% on ducks). On structured residuals (screen, game) heat contexts are worth 23–38% of the payload entropy.

**Decision:**
- Fold cascades and trace caches stay as encoder-side *analysis* tools only. Not on the wire.
- The next format step is an adaptive binary or range coder of the stage-1/stage-2 values, with context = local heat (+ base channel; + MC tile heat from §22 as a coarse prior). In GF terms, this is "heat selects the kernel" applied to the probability model instead of to an algebraic generator.

## 24. Heat-context entropy coder: prototype results

**Setup.**
- Prototype: scratchpad hc.c. Input: real v0.6 residual tiles, 12 frames × 6 clips, each with v0.6's exact per-tile bit cost (payload + side).
- Binarization: zigzag value → bucket = bitlen(v) (unary bins), then mantissa top bit (context), then remaining bits (bypass).
- Contexts:
  - heat = log-quantized |L|+|T|+|TL|/2 of decoded neighbours, 16 levels;
  - base-channel same-pixel magnitude (R/B), 5 levels;
  - optional tile prior (previous tile's mean magnitude);
  - optional 4×4 zero-block flags with left/top/base contexts (dead-space exploit).

**A. Adaptive binary range coder (LZMA-style, bit-exact decode verified), bits per value on payload tiles:**

| Clip | v0.6 | order-0 adaptive | + heat | + heat + base | + tile prior | + zero-block flags |
|---|---|---|---|---|---|---|
| CS:GO | 3.900 | 3.633 | 3.593 | **3.523 (−9.7%)** | 3.523 | 3.523 |
| ducks | 4.635 | 4.365 | 4.369 | **4.346 (−6.2%)** | 4.346 | 4.347 |
| StarCraft | 2.227 | 1.882 | 1.808 | **1.777 (−20.2%)** | 1.778 | 1.778 |
| MissionControl | 1.190 | 1.099 | 1.013 | **0.968 (−18.6%)** | 0.972 | 0.968 |
| Hades | 0.848 | 0.868 | 0.770 | 0.749 | 0.751 | **0.746 (−12.0%)** |
| Hades UI | 1.071 | 1.057 | 0.989 | 0.958 | 0.961 | **0.947 (−11.5%)** |

- The tile prior and zero-block flags are worth ≤1%: the adaptive heat contexts already absorb the dead space. A cold context drives P(0) towards 1, so zeros cost ~0.02–0.05 bits.
- Decode speed is 30–130 MB/s. That is too slow for 1080p60 (373 MB/s raw) on noisy content.

**B. Static tables, fast path.**
- Model: per-context 16-symbol alphabet (bucket + mantissa top bit), remaining mantissa bits raw, ideal static code length (rANS reaches it within ~0.1%).
- Tables are **carried across frames** as a decayed running table: no table cost after the first frame.

| Clip | v0.6 | Static heat tables, carried across frames | Δ |
|---|---|---|---|
| CS:GO | 3.900 | 3.542 | −9.2% |
| ducks | 4.635 | 4.321 | −6.8% |
| StarCraft | 2.227 | 1.811 | −18.7% |
| MissionControl | 1.190 | 1.025 | −13.9% |
| Hades | 0.848 | 0.777 | −8.3% |
| Hades UI | 1.071 | 0.983 | −8.1% |

- Using the previous frame's tables instead of the current frame's costs ≤0.6%. **The heat statistics repeat frame to frame**, so the model is effectively free to transmit and can be a persistent per-stream state.
- Static carried tables keep 75–95% of the adaptive gain while allowing a table-driven, interleavable rANS decoder: the multi-hundred-MB/s class.
- Projected whole-stream effect (payload tiles are 100% of CS:GO/ducks):
  - CS:GO 2.20 → ~2.42 (FFV1 2.30, x264-medium 2.22);
  - ducks 1.70 → ~1.82 (FFV1 1.86);
  - StarCraft 4.6 → ~5.6 (x264-medium 6.5; the remaining gap is motion).

**Decision for v0.7.** Replace the two-stage bitplane payload *and* the k/exception side stream with:
- per value: a heat-context symbol (16-alphabet) via 4-way interleaved static rANS, plus raw mantissa bits;
- context = heat(16) × base-channel(6) = 96 tables of 16 symbols, carried across frames;
- tables refreshed only when drift exceeds a threshold, with a header flag.

The k-depth structure survives only as an encoder-side analysis view. The skip, copy and motion layers are unchanged.

## 25. Gradient-hash mask patching (texture matching), tested

**Test.** Each 8×8 G/Y block of a payload tile is matched against every earlier position, using a rolling 2D polynomial hash computed at all positions. Three keys:
- (1) exact block;
- (2) offset-invariant: hash of the horizontal + vertical gradient field, so the patch = candidate + DC;
- (3) coarse "gradient mask": sign of gradients with a ±4 dead zone, best of up to 16 bucket candidates after DC alignment.

The candidate pool is the previous frame plus the causal part of the current frame. The patch is chosen only if its proxy cost (Σlog2(1+2|r|) + 20-bit vector, +8 bits DC) beats the codec's actual residual for that block. Hash correctness was verified: 2412/2412 identical blocks agree, 0 false collisions, and offset invariance holds.

| Clip | P-frames: exact / offset / coarse wins | P-frame Δ bits | Keyframe: exact / coarse wins | Keyframe Δ bits |
|---|---|---|---|---|
| MissionControl (screen) | 0.1 / 0.0 / 1.0% | −1.7% | **9.1 / 2.7%** | **−20.5%** |
| Hades | 0.4 / 0.1 / 0.3% | −0.6% | 0.3 / 0.1% | −0.1% |
| StarCraft | 0 / 0 / 0.2% | −0.1% | 0 / 0.2% | 0 |
| CS:GO | 0 / 0 / 0.1% | 0 | 0 / 0.1% | 0 |
| ducks | 0 / 0 / 0 | 0 | n/a | n/a |

**Conclusions.**
- **Offset-invariant (gradient) matching finds nothing**: 0.0–0.1% everywhere. Texture recurring with a brightness shift does not occur in these sources at 8×8.
- **The coarse gradient mask** finds 0.1–2.7% marginal wins. Not worth a mode.
- **In P-frames** the skip/copy/motion layer has already taken every repeat.
- **Exact-hash intra block copy on screen content keyframes is the one real win: −20.5%** (text and UI glyph repeats). This matches what HEVC-SCC hash IBC and AV1 IntraBC exploit.
- Action: add a block-copy kind with an in-frame vector for keyframes and newly exposed regions. The encoder pays a rolling-hash parse tax (O(pixels)); decode is a memcpy. Gradient and offset hashing: dropped.

## 26. Motion-vector trends across blocks, tested

**Setup.**
- Motion field: full integer search ±12 per 16×16 tile on G/Y, frames 1–3, 5 clips.
- (A) Vector predictability: exact-hit rate and entropy of mv − pred for these predictors:
  - none;
  - left;
  - median(L, T, TR);
  - linear trend 2L − LL;
  - causal local affine fit over L, LL, TL, T, TR.
- (B) Residual payoff, measured as G proxy bits Σlog2(1+2|r|) relative to the integer vector:
  - half-pel and quarter-pel refinement (bilinear);
  - affine warp: a per-pixel vector interpolated from the 3×3 tile vector field, i.e. the trend applied inside the tile.

| Clip | Raw: hit% / H (b) | Median: hit% / H (b) | Linear: hit% / H (b) | Affine: hit% / H (b) | Half-pel | Quarter-pel | Affine warp | Best of int / ¼-pel / warp |
|---|---|---|---|---|---|---|---|---|
| CS:GO | 9 / 7.54 | **39 / 6.34** | 28 / 7.77 | 28 / 7.38 | −3.9% | −4.6% | +3.6% | −4.8% |
| ducks | 29 / 2.61 | **50 / 2.29** | 34 / 3.38 | 39 / 2.87 | −3.7% | −6.0% | −1.4% | −6.1% |
| StarCraft | 25 / 5.68 | **64 / 3.14** | 51 / 4.46 | 46 / 4.58 | −7.4% | −9.3% | +5.6% | −9.6% |
| MissionControl | 94 / 0.58 | **95 / 0.50** | 91 / 0.88 | 91 / 0.78 | −8.1% | −12.3% | +2.5% | −13.1% |
| Hades | 99 / 0.20 | 98 / 0.22 | 97 / 0.36 | 97 / 0.44 | −2.6% | −4.8% | +43.7% | −5.4% |

**Findings.**
1. **Vectors are coherent across blocks, but piecewise-constant, not trending.** The median of neighbours is the best predictor everywhere: 39–64% exact on moving content, against 9–25% unpredicted. Linear and affine extrapolation are *worse* than median on every clip. The field is made of regions (objects, background) with sharp boundaries, not smooth zoom/rotation ramps at tile scale.
2. Median-predicted vector coding: CS:GO 7.5 → 6.3 bits, StarCraft 5.7 → 3.1 bits per vector, against 16 bits raw today. Vectors are ≤4% of bytes, so the gain is ≤0.5% overall. Cheap to do; include it.
3. **Smooth trend warp (affine/interpolated field) hurts.** It blurs across region boundaries. As a per-tile option it gains only 1–4%.
4. **The real motion lever is sub-pixel accuracy: quarter-pel cuts residual bits by 4.6–12.3%.** This is the x264 advantage on StarCraft/MissionControl. Costs:
   - encode: about 16 extra bilinear SADs per motion tile;
   - decode: one bilinear interpolation per motion tile;
   - signalling: 2 extra bits per vector.
5. The full ±12 search here is not v0.6's seeded diamond. Part of the residual gap may be search misses, so v0.6's real integer vectors should be compared in a follow-up.

**v0.7 scope (decided):**
- heat-context rANS payload (§24);
- median-predicted vector coding;
- quarter-pel motion (bilinear);
- exact-hash intra block copy for keyframes / screen content (§25).

## 27. Differentiation (Gemini thread, re-tested on pristine clips)

**What the thread proposed:**
- 1D finite differences D1–D3 with running-integrator decode.
- The **binomial noise law**: D_k multiplies white-noise variance by C(2k,k) = 2, 6, 20, so the difference order must be chosen adaptively.
- The 2D **mixed partial ∂²f/∂x∂y mod 256 (L+T−TL)**. Its inverse is a separable 2D prefix sum, which is SIMD-friendly (thread claims: 4.4× faster scalar decode than MED, 5.47 GB/s AVX2, only 1.2–2.8 pts below MED).
- Laplacian, CDF 5/3 and 2nd-order Taylor variants (all weaker on texture).
- ZigZag beats sign-magnitude and Gray for signed residuals. LOGOS already uses zigzag.

**Test.** All three channels, frames 2–5, per-16×16-tile proxy bits Σlog2(1+2|r|). Operators: MED, ∂x∂y, LEFT, temporal D1 (TSUB) and temporal D2 (2·p1 − p2), alone and as additions to the per-tile selection {MED, LEFT, D1t}.

| Clip | ∂x∂y alone vs MED | D2t / D1t cost ratio | + ∂x∂y in selection (tiles won) | + D2t in selection |
|---|---|---|---|---|
| CS:GO | +8.2% | 1.15 | −0.10% (3.4%) | −0.01% |
| ducks | +9.6% | 1.15 | 0.00% | 0.00% |
| StarCraft | +16.8% | 1.30 | 0.00% | 0.00% |
| MissionControl | +16.7% | 1.46 | −0.29% (0.3%) | −0.62% |
| BBB studio | −0.5% | 1.50 | **−8.74% (3.0%)** | −0.02% |
| Hades | +11.3% | 1.49 | −1.47% (0.5%) | −0.24% |

1. **The binomial noise law holds on real video.** Temporal D2 costs 15–50% more than D1 on every clip and wins ≤0.6% of tiles. Drop it. The same law explains §26: linear-trend MV prediction is a second difference of the MV field and loses to the median.
2. **∂x∂y as a MED replacement costs 8–17% on pristine content.** The thread's 1–3 pt gap does not hold here. So the "fast prefix-sum decode" profile is a real ratio tax, not free.
3. **∂x∂y as an extra per-tile operator** wins big on synthetic smooth gradients (BBB −8.7%, Hades −1.5%) and is free elsewhere. TXOR is chosen for only 0–3% of CODED tiles. **v0.7: replace the TXOR op slot with PLANAR (∂x∂y)**, then confirm in the real codec.
4. **Decode speed without the ratio tax:** keep MED, but SIMD across independent tiles (lanes = tiles) or wavefronts, instead of switching predictor.

## 28. Lightweight encoder checks (gates and bounds), measured

Encoder-only checks; the bitstream is unchanged and every run is bit-exact. Measured on 120 frames, 1 thread.

| Check | Ratio change | Encode speed |
|---|---|---|
| cc gate (`fast=1`): skip the cross-channel variant that <10% / >90% of last frame's payload tiles used; full search every 8th frame | 0 to −0.6% | noise (±8%) |
| + MV gate (`fast=2`): explicit MV search only if bestcost > 768 or a neighbour / previous-frame tile used an MV | up to −11% (mc3 35.5→31.4, bbb 32.1→29.4, scroll 101.5→97.7) | 0 to +4% |
| exact branch-and-bound over shapes (`eval_bounded`) | identical | unchanged (prunes ~5%) |

- **Lock-in.** The offline simulation predicted at most −1.4% for the MV gate. In the real encoder the gate conditions on decisions that are themselves gated: once MV use disappears locally, it never gets re-tested, and the loss compounds across frames. Any future gate needs a randomized or periodic per-tile refresh, not just a frame-level one.
- **Profile.** The real cost is per-payload-tile fixed work, not candidate search: write_tile (cost table and trellis) 28%, best_shape_exact / group_cost ~21%, shape_costs 8%. SAD plus global motion is about 7%. Gating candidates therefore cannot buy more than ~10–20%.
- **Next speed lever.** Compute the group bit-length histograms once per chosen residual and share them between shape selection and write_tile. Alternatively, let write_tile's trellis cost pick the shape directly. The v0.7 rANS path replaces both anyway, so the search metric should be rebuilt on the v0.7 coder's cost (Σ log2(1+2|r|) proxy) rather than optimized here.
- **Decision.** Keep `fast=1` as an option (harmless) and keep `fast=2` only for experiments. Do no further gate work until v0.7's cost model exists.

## 29. MSB/LSB deinterleave for less side data (notes §6 + tib-lane PEXT), measured

**Side data share of v0.6 output.** The W stream holds the k values plus the exception high parts.

| Content | W stream share of bytes |
|---|---|
| Screen / game: sc, mc3, hgame | 55–64% |
| csgo | 19% |

On screen and game content, side data is the biggest cost.

**Fixed MSB/LSB split rules vs v0.6.** Tested on residual dumps, best of the row / col / 4×4 group shapes per tile. A positive number means more bits than v0.6.

| Scheme | csgo | ducks | sc | mc3 | hgame | hui |
|---|---|---|---|---|---|---|
| A: k = MSB position, 4 b per group, no exceptions | +8.1 | +6.0 | +15.3 | +34.3 | +36.0 | +35.1 |
| B: A with a repeat flag | +6.5 | +4.4 | +11.5 | +26.4 | +22.7 | +23.6 |
| C: tile max K + unary drop per group | +5.5 | +3.4 | +10.4 | +25.8 | +21.1 | +22.5 |
| D: 2-bit tib lanes, top 00 lanes elided (6+2 rule) | +18.2 | +15.2 | +20.1 | +38.6 | +37.7 | +33.8 |
| E: MSB plane with an outlier bitmap per group | +2.9 | +3.0 | +5.6 | +16.9 | +18.3 | +15.1 |

- **Why they all lose.** v0.6's k plus exceptions already *is* an adaptive MSB/LSB split. Tib-lane elision quantises k to even widths and loses most. Bitmaps of the MSB plane lose to the combinatorial rank.
- **Where the gain is.** Stop sending the MSB information as a separate side stream:
  - entropy-code each value's MSB position (bit length) in the heat context;
  - send the LSBs below it raw.
- **Measured (heat coder, contexts heat + base channel).** This removes the W stream entirely, and the decoder is still unoptimised adaptive binary.

| Clip | Change vs v0.6 | Encode / decode |
|---|---|---|
| csgo | −9.7% | 38 / 29 MB/s |
| mc3 | −18.6% | 87 / 89 MB/s |
| hgame | −11.7% | 79 / 75 MB/s |

- **v0.7 payload layout (decided).** Two deinterleaved streams per tile:
  - **MSB stream:** per value, the bit-length symbol (alphabet 9), plus 1 modelled mantissa bit. Coded with 4-way interleaved static rANS over heat × base-channel contexts, tables carried across frames.
  - **LSB stream:** the remaining mantissa bits, raw. They are packed with the existing bitplane / PEXT-PDEP primitives (SWAR fallback), so the raw half stays at SIMD speed.
  - There is no k and no exception list.
  - The notes' 6+2 tail elision survives only as what the context model learns: the top lanes are free when their probability is ≈1.

## 30. v0.7 built: MSB/LSB payload with heat-context rANS (measured)

This section is the implementation of §29.

**Bitstream.** Full grammar in logos_pack.h and src/logos_pack.c.
- **Removed:** the v0.6 bitplane payload, the W stream (k values, exceptions) and the group-shape bits. The header arg's low 2 bits are reserved and must be 0.
- **M stream:** per 4×4 block and channel, a zero flag. Per value of a non-zero block, a 16-ary symbol (bit length + the bit below the top bit). Coded with 8-state interleaved rANS, 12-bit probabilities, 108 contexts:
  - values: heat(left, top, top-left) × G base;
  - flags: left/top flag × G flag.
- **L stream:** the remaining low bits, raw, decoded as a separate pass.
- **Tables:** backward-adaptive, nothing transmitted. Prior on keyframes, counts halved per frame, renormalised every tile row.
- **Order:** the payload tiles of a row are coded in groups of 4, interleaved. Contexts use only the magnitudes implied by the symbols, so decode has 4–8 independent chains per group and the LSB stream never blocks the MSB stream.
- **Encoder search:** the mode search uses the coder's own cost table, in 1/16-bit units (header 128 / 384). Shape selection is gone.

**Results.** 120 frames, 1 thread, all bit-exact. Tests pass with gcc and clang, in scalar and no-SSE2 builds, and under ASan+UBSan including the fuzz test.

| Clip | Ratio v0.6 → v0.7 | Encode fps | Decode fps |
|---|---|---|---|
| csgo | 2.2 → 2.4 (−9.8% bytes) | 7.7 → 5.9 | 34 → 15 |
| ducks | 1.7 → 1.8 | 18.1 → 15.0 | 68 → 31 |
| sc | 4.6 → 6.2 (+35%) | 19.5 → 18.3 | 78 → 37 |
| mc3 | 35.5 → 43.5 (+23%) | 30.8 → 38.9 | 147 → 87 |
| bbb | 32.1 → 37.9 (+18%) | 35.9 → 39.5 | 162 → 91 |
| hgame | 47.8 → 56.1 (+17%) | 28.4 → 36.7 | 153 → 94 |
| hui | 114.1 → 129.0 (+13%) | 78.4 → 75.4 | 457 → 234 |
| scroll | 101.5 → 115.6 (+14%) | 60.6 → 69.6 | 374 → 169 |
| pan | 146.1 → 169.2 (+16%) | 134.8 → 126.8 | 961 → 403 |
| clip | 108.0 → 123.4 (+14%) | 67.7 → 74.1 | 383 → 201 |

**Decode-speed findings**

| Change | Effect |
|---|---|
| Groups of 4 tiles; register-resident states | No gain on their own |
| Branch-free renormalisation and value reconstruction | +50% |
| Row-wise vectorisable encoder loops | +60% encode |
| Symbol-only contexts | 0 ± 0.5% size; turned the LSB read into a separate pass |
| 4×4 zero-block flags | −0 to −2.5% size; symbols cut to 28–50% on screen/game; mc3 decode 40 → 65 fps |

- Remaining cost is about 8 ns per MSB symbol in scalar rANS: a lookup chain of context → cumulative table → state update.

**Next speed levers**
- SIMD rANS: 8 lanes in AVX2, matching the 8 states.
- Row-level threading: rows are already independent apart from the table snapshot. One option is a separate rANS stream per slice of rows with its own table reset.
- Mantissa-free fast path for runs of symbol 0 / 1.

## 31. Decode-first restructuring (user direction: take the hit on encode, not decode)

**1. Tables fixed per frame.**
- No per-row adaptation in the decoder.
- Per context, the encoder chooses the carried table (backward counts, free) or an explicit table: 16 × 6-bit log-scale weights, 4 steps per octave, sent when it codes smaller.
- The encoder queues (ctx, sym, state) and resolves the tables at frame end.
- Size vs per-row adaptive: within 0.1%. Decode +5 to +23% (csgo −5%).

**2. Slices.**
- S bands of whole tile rows (auto: 1 per 8 rows, max 16), each with its own rANS states and L stream.
- MED intra prediction treats pixels above the slice as unavailable.
- The decoder runs one serial header pass (validation, motion vectors resolved), then each slice entropy-decodes and reconstructs its rows on its own thread (pthreads, `lp_config.threads`).
- Cost: 0.1–0.9% size (flushes + slice-top intra rows).

**Results.** 120 frames, all bit-exact. Tests pass under ThreadSanitizer and ASan/UBSan with forced slices + 4 decoder threads.

| Clip | Ratio | Encode fps | Decode 1T | Decode 4T | v0.6 decode (1T) |
|---|---|---|---|---|---|
| csgo | 2.4 | 5.9 | 14.9 | 41.7 | 34 |
| ducks | 1.8 | 14.5 | 32.4 | 84.9 | 68 |
| sc | 6.2 | 19.8 | 43.1 | 121 | 78 |
| mc3 | 43.5 | 42.1 | 101 | 275 | 147 |
| bbb | 37.8 | 43.8 | 103 | 288 | 162 |
| hgame | 56.0 | 39.9 | 98 | 257 | 153 |
| hui | 128.0 | 88.3 | 290 | 731 | 457 |
| scroll | 115.3 | 76.7 | 228 | 505 | 374 |
| pan | 167.6 | 146.6 | 538 | 1012 | 961 |
| clip | 123.0 | 83.4 | 255 | 574 | 383 |

- Scaling is 2.2–2.8× on 4 cores. pan scales least (1.9×), because the serial header pass and per-frame thread creation dominate small frames.
- v0.6 had no slice structure, so it could not use threads.

**Next, decode-first**
1. Persistent thread pool: no per-frame create/join.
2. SIMD rANS over the 8 states.
3. Encoder RDO with a decode-time term: a per-block raw-packed fast path when the rANS gain is small (cf. Oodle's space-speed trade).
4. Spend encoder time on better decisions:
   - two-pass keyframes (decide with the frame's own tables);
   - exhaustive MV refinement;
   - quarter-pel.

## 32. Multistream / multithread (user direction: "separate out input streams")

**What changed**

1. **Fully independent slices.** Each slice now has its own H (header), M (rANS) and L (raw) streams.
   - Nothing crosses a slice edge: intra prediction (MED) treats pixels above the slice as unavailable, and the top MV candidate is 0 on a slice's first row.
   - Encoder slice jobs run in parallel: decisions, symbol queue and counts. Then one serial step chooses the tables, and rANS runs in parallel per slice.
   - Decoder slice jobs run in parallel: parse, entropy decode and reconstruct.
   - Layout: `u16 tl, u8 S, tables, S × (u32 H, u32 M, u32 L), then per slice H M L`.
2. **Persistent thread pool per context** (`lp_config.threads`). The caller thread takes part, so there is no spawn per frame.
3. **Global-motion projections cached and banded.**
   - Lossless means ref == previous cur, so the ref projections are the previous frame's cur projections: compute once, swap.
   - The cur projection is split into row bands on the pool, with u32 accumulators instead of i64.
   - Global motion was 22% of encode time and fully serial; it is now about 1/4 of that cost and parallel. The bitstream is unchanged.
4. **Thread-safe static tables** (`pthread_once`). Before this, creating contexts concurrently from several app threads raced; TSan caught it via lp_multi.
5. **`tools/lp_multi`**: N independent streams, each on its own app thread with its own encoder and decoder context and `threads_per_stream` workers. Reports aggregate throughput.

**Measured** (4-core container, 120 frames, bit-exact everywhere, TSan/ASan clean)

| clip | ratio | 1T enc | 4T enc | 1T dec | 4T dec | v0.7 (§30) 1T enc / 4T dec |
|---|---|---|---|---|---|---|
| csgo 1080p | 2.4 | 6.5 | 19.0 | 16.2 | 48.7 | 5.9 / 41.7 |
| sc 720p | 6.2 | 21.4 | 61.3 | 42.7 | 118 | 19.8 / 121 |
| mc3 1080p | 41.7 (43.5) | 47.7 | 117 | 102 | 279 | 42.1 / 275 |
| bbb 1080p | 37.5 (37.8) | 41.7 | 140 | 100 | 331 | 43.8 / 288 |
| hui 1080p | 127.9 | 121 | 265 | 314 | 755 | 88.3 / 731 |
| pan 720p | 167.3 | 188 | 338 | 540 | 869–1150 | 146.6 / 1012 |
| clip 1080p | 123.0 | 118 | 186 | 256 | 529 | 83.4 / 574 |

**Stream parallelism vs slice parallelism** (lp_multi, 60 frames per stream, aggregate fps)

| clip | 1 stream × 4 thr: enc / dec | 2 × 2: enc / dec | 4 streams × 1 thr: enc / dec |
|---|---|---|---|
| csgo | 19.5 / 45.8 | 21.4 / 53.8 | 23.7 / 57.1 |
| mc3 | 112 / 228 | 94.8 / 246 (before §32.3) | 149–164 / 300–329 |
| pan | 283 / 565 | 256 / 887 (before §32.3) | 488–539 / 1039–1283 |

- **Stream parallelism wins**: encode 1.3–1.9×, decode 1.2–2.3× over slices on the same 4 cores. Each stream has no serial step, and no rANS/table or pool synchronization per frame.
- For multistream use `slices = 1`. This gives the best ratio (mc3 34.3 vs 32.4 here) at equal throughput.
- Slices remain the tool for one stream that must decode faster than one core allows.

**Slice cost (one stream)**
- mc3 ratio by slice count: 43.5 (S=1), 43.2 (2), 42.8 (4), 41.7 (9, auto), 41.2 (16). bbb: 37.9 → 37.5 at 9.
- **The cause is entirely the top MV candidate.** An encoder-only test with the candidate crossing slices gives 43.5 at S=9.
  - About 160 tiles per frame (0.5% of tiles) on slice first rows lose a cheap COPY(cand=top) and become CODED (~40 B each).
  - Using the previous frame's vector of the tile above instead: zero gain (only 4.7% of boundary vectors are non-zero, and 13% of them match). Reverted.
- **The slices are needed for load balance.** mc3 4T decode: 183 fps at S=4 vs 280 at S=9, because activity is unevenly spread. The auto default (1 slice per 8 tile rows) stays.

**Gaps / next**
- (a) Recover the 4% at slice edges without losing parallelism:
  - the decoder pre-parses all H streams serially (tiny: 1 B per tile) so it can resolve cross-slice top candidates, then decodes payload and reconstructs in parallel;
  - the encoder fixes up boundary rows in a second pass (re-decide first-row tiles once the slice above is final; accept only if the neighbours that depend on it don't change).
  - Worth it only for single-stream, many-thread use.
- (b) Per-frame serial part left in a single stream: load_padded, table choice, and the skip-map and count merges. This is the scaling limit on easy clips (pan 4T enc 1.8×).
- (c) Frame-level pipelining inside one stream: encode frame n+1's decisions while frame n is rANS-coding. This needs a double-buffered ref.
- (d) A container or mux for N streams: per-stream ids, interleaved frame packets. This is the natural next step for "separate input streams" as a transport feature, beyond a benchmark.

## 33. Frame-parallel streams: separate in time, not space (v0.8)

**The reasoning challenged.** "Separate streams" was read as spatial: slices, or N independent inputs. A lossless codec has a better axis.
- The encoder's reference is the previous input frame, which is known before anything is encoded (x264 frame threads must wait for the reconstructed reference; we don't).
- Every other link from frame n to n+1 in the encoder is either encoder-chosen or only a heuristic:
  - G1 is transmitted;
  - the cost table is only an estimate;
  - pkind and cc_prev_pct are fast-mode heuristics.
- So a single stream can be cut into frames that run concurrently, without keyframes.

**Tested before building** (bit-exact simulations, 120 frames):

| Test | Result |
|---|---|
| Encoder decides with a model k = 2..8 frames stale | ≤ 0.1% (mc3 ±1% noise). No format change |
| Carried counts join the model D frames late (D = 1, 2, 4, 8) | 0 / 0 / ≤ 0.3% / ≤ 0.5%. Chosen: **LP_DELAY = 4** (format v8), so 5 frames entropy-code at once |
| Decode work split (1T): entropy vs recon + copy | entropy 63–90% (csgo/sc 90%, hui/clip 63–65%) |
| S = 1 instead of auto slices | +0.5–4% ratio (mc3 43.5 vs 41.7) |

**Built (v0.8)**
1. **Format:** `model_frame_end` with a pend ring of LP_DELAY frames. A key frame clears it. Serial calls use it too.
2. **API:** `lp_encode_frames` / `lp_decode_frames`. Batches mix freely with serial calls: a batch leaves the context exactly as serial coding would (counts, pend, reference, G1, fast-mode state).
3. **Slots:** threads + 2 slot contexts. The model chain is the only ordered step: start(i) = halve(end(i-1)), and end(i-1) needs the counts of frame i-1-D.
4. **Encoder:** frame jobs on the pool.
   - Each slot loads cur and ref from the inputs and recomputes the G projections.
   - It decides with its own last model, which lags threads + 2 frames.
   - At its chain step it gets the exact model, then chooses tables, runs rANS and publishes its counts.
   - Batch output differs from lp_encode by the stale decisions only (sizes within ~1%).
5. **Decoder: dataflow scheduler.**
   - Tasks are E(i) (headers + entropy, then counts published at once) and R(i, rows a..b) (recon + output copy, chunks of 4 tile rows).
   - An idle worker takes the oldest R chunk whose reference rows are done (`rneed` per row, from the parsed vectors), otherwise the next E whose slot is free and whose chain is ready.
   - No task blocks inside. Output is identical to lp_decode.
6. **Robustness:**
   - a corrupt frame in a batch returns the count of good leading frames and never hangs: the failure path still advances the chain, publishes counts and finishes its rows;
   - unit tests cover a mixed serial/batch stream, a key frame mid-sequence and corruption;
   - TSan, ASan, the scalar build, clang and a no-threads build are all clean.

**Bugs found on the way** (kept as lessons)
- **Slot reuse:** "at most F jobs in flight" does **not** imply "frame i−F finished". A fast thread can claim frame i while a slow one still runs frame i−F. Found with an atomic in-use check; fixed with explicit done[] waits.
- **Batch decision costs:** the slots started from `parent->cost`, which batches never fill (zeros), so frame 0 and the start of every batch came out +30–300%. Now seeded with the start-of-frame model that serial coding would use.
- **Thread-per-frame wavefront** (an intermediate design): a thread sleeping on the previous frame's rows was idle 1/3 of the time. With per-row lock + broadcast it was worse. Replaced by the dataflow scheduler: hui 243 → 485 fps.
- **Benchmark artifact:** decoding into a fresh 746 MB buffer page-faulted on every frame (−20% on easy clips). The bench now pre-faults it.

**Measured** (4 cores, 120 frames, fps; frames mode = S = 1, one batch of 120; all bit-exact)

| clip | ratio slices → frames | enc slices / frames | dec slices / frames |
|---|---|---|---|
| csgo 1080p | 2.4 → 2.4 | 17.3 / **21.6** | 46.2 / **58.6** |
| ducks 720p | 1.8 → 1.8 | 41.8 / **53.8** | 86.2 / **115.0** |
| sc 720p | 6.2 → 6.2 | 59.1 / **71.2** | 124.5 / **155.9** |
| mc3 1080p | 41.7 → **44.2** | 115.8 / **132.1** | 266.6 / **315.4** |
| bbb 1080p | 37.5 → 37.9 | **106.6** / 89.5 | **263.5** / 194.8 |
| hgame 1080p | 55.9 → 55.9 | 102.5 / **121.9** | 266.5 / **323.3** |
| hui 1080p | 127.4 → 128.5 | 226.4 / **250.3** | **715.9** / 492.3 |
| scroll 1080p | 115.2 → 115.6 | 200.8 / **223.6** | **613.2** / 547.6 |
| pan 720p | 167.1 → 168.7 | 259.5 / **339.3** | 1057 / **1305** |
| clip 1080p | 122.9 → 123.5 | 173.8 / **206.1** | **654.7** / 535.3 |

- Frame mode: better or equal ratio everywhere; encode faster on 9/10; decode faster on 6/10 (+18–33%).
- It loses decode on recon-heavy clips (hui, clip, bbb, scroll: recon + copy is 26–37% of decode). There, one frame's reconstruction is a sequential row chain per thread.
- Batches of 16 drain the pipeline at every call: 10–20% lower than one long batch.
- Memory: +~210 MiB at 1080p for 12 slots (6 encoder + 6 decoder).

**Gaps / next (gap-to-completion)**
- (a) **Streaming API** (submit / receive) with a persistent pipeline. This removes the per-batch drain, and it is the natural transport shape (frames arrive continuously).
- (b) **Hybrid frames × slices** for recon-heavy content: chunks of different slices of one frame are independent (MED and candidates don't cross slices), so the scheduler can run them concurrently. Frame progress would be the min over the slices covering the needed rows. This targets hui/clip/bbb. Trade-off: the slice ratio cost (§32), so the default slice count should be small (2) in frame mode.
- (c) **Lighter decoder slots:** they allocate the encoder buffers (sym, mbuf, lbuf, es, hist) they never use.
- (d) Output copy (11–15% of decode): write directly into the caller's buffer when w and h are multiples of 16, or offer a padded-output option.
- (e) The encoder could use the same dataflow idea (decisions → chain → rANS as separate tasks), but encode already scales near-linearly in frame mode.

### 33.1 Exploiting run-ahead (is the overhead worth it?) — measured

Observation (from the slot-reuse bug): with F threads, a fast thread claims frame i while a slow one still runs frame i−F. The question: give fast threads room to run ahead (more slot contexts), or is the memory and staleness not worth it?

**Slot sweep** (threads + x slots, 4T, b120; decode fps; ratio change ±1% = noise)

| clip | +0 | +2 | +4 | +8 |
|---|---|---|---|---|
| csgo | 45 | 61 | **63** | 61 |
| mc3 | 187 | 309 | **325** | 290 |
| hui | 454 | 552 | 576 | **593** |
| pan | 1001 | 1241 | **1499** | 1235 |

- **Decoder:** worth it up to +4. Idle time drops by up to 20× (csgo 2.9 s → 0.14 s); +8 loses to memory and cache pressure. Cost: ~18 MiB per slot at 1080p. Default is now threads + 4.
- **Encoder:** slot waits were already ≤ 0.05 s, so slots are not its limit. Its real wait was the model chain (0.2–0.6 s, 5–15% of thread time). This was an **artificial dependency**:
  - frame i's model step waited for frame i−1's model step, which comes after i−1's decisions, so one slow frame stalled everything behind it;
  - mathematically, start(i) needs only the counts of frame i−1−LP_DELAY.
- **Fix: eager chain.** Whichever thread needs start(i) advances the chain itself (one advancer at a time) and stores per-frame snapshots (7 KB per frame). The decoder's E task is ready as soon as the counts prefix covers i−1−D. A slow frame now delays only frames ≥ its index + D + 1.

**Result** (frames mode, 4T, b120 vs §33 table; fps)

| clip | enc before → after | dec before → after | vs slices 4T dec |
|---|---|---|---|
| csgo | 21.6 → 24.0 | 58.6 → 59.0 | 46.2 |
| ducks | 53.8 → 56.8 | 115 → 132 | 86.2 |
| sc | 71.2 → 76.9 | 156 → 165 | 125 |
| mc3 | 132 → **159** | 315 → **348** | 267 |
| bbb | 89.5 → **155** | 195 → **277** | 264 |
| hgame | 122 → **147** | 323 → 337 | 267 |
| hui | 250 → **300** | 492 → 572 | **716** |
| scroll | 224 → **315** | 548 → **669** | 613 |
| pan | 339 → **602** | 1305 → 1240 (noise ±10%) | 1057 |
| clip | 206 → **297** | 535 → **701** | 655 |

- Frame mode now beats slice mode on encode for every clip (up to 2.3×, pan), and on decode for 9 of 10.
- The only decode loss left is hui (572 vs 716), the most recon-heavy clip. Next step there is gap (b) of §33: concurrent slices within a frame.
- Lesson: in a dataflow design, check every wait against the true dependency. The chain looked inherent but was an artifact of where the step was placed.

## 34. Pushing back on standard operating procedure: bottleneck sweep (v0.8)

Method: name the convention, measure what it costs us, and build only what the measurement supports.

| # | Convention (SOP) | Measured | Verdict |
|---|---|---|---|
| 1 | Every value goes through the entropy coder; noisy content wants a RAW tile mode | Per-tile cost histogram (csgo, ducks, sc, bbb): ≤ 0.2% of payload tiles ≥ 6 bits/value; none ≥ 7. Average ~3 bits/value even on csgo | **Rejected**: RAW mode would never be chosen |
| 2 | Reconstruct every frame in full (video codecs) vs damage tracking (RDP/VNC) | Skip tiles 80–94% on static clips; 84–95% of their copies avoidable with a 2-buffer ring, 63–90% with 8 slots | **Built** (no format change). Each buffer records the frame it holds; each tile records its last change (from the skip maps). A skipped tile is copied only if it changed since. Serial 1T decode +5–8% (smaller than the share suggested: skip copies are cheap rows) |
| 3 | The decoder rewrites the whole output frame | Fully static 1080p: decode floor 1.1 ms/frame, mostly the output copy | **Built**: `lp_decode_damage` (caller's buffer holds the previous output; only non-skipped tiles written; a failure or a plain decode in between forces a full write). Static: 883 → 2257 fps (1T); clip +22%, hui +11%. Unit-tested incl. failure and scribble |
| 4 | Full-resolution global-motion projections | Half sampling with full shift precision: identical vectors, **no speedup** (memory-bound: every cache line still touched) | **Rejected**. Lesson: count passes over memory, not operations |
| 5 | Each batch slot loads and projects its own reference | Ref = previous frame's padded input, which the previous slot already holds with its projections | **Built**: share them (wait on loaded[i-1]; slot reuse also waits for frame i-F+1). Same bytes; batch encode clip +24%, scroll +23%, pan +20% |

**Where decode time actually goes now:** per-value entropy decode. It is ~4–9 ns per coded value: context from 3 neighbours, rANS, LSB extraction. This holds even on 94%-skip content (hui: ~2 ms per frame for its 6% coded tiles). This is the remaining big lever. The SOP to push back on is "one context-modelled symbol per value, always".
- Known trade from our own history: v0.6's simpler coding decoded 1.5–2.3× faster (csgo 34 vs 15 fps, pan 961 vs 538) at 10–20% lower ratio.
- **Next: decode-cost RDO.** Per tile or per frame, the encoder (which we agreed takes the hit) chooses between the rANS heat-context coder and a fast block-width packer, minimising bits + λ·decode_ns. λ is a user knob (archive: λ = 0; live transport: high).
- **Test first:** measure a per-tile decode-ns model for both coders, then the ratio/speed Pareto curve on all clips before committing to a format change.

**Other open items:**
- Batch output damage: needs the caller's output ring identity, i.e. an API where output buffers are tagged with the frame they hold.
- Fuse the encoder's padded load and the projection into one pass.
- Lighter decoder slots.

## 35. Data retrieval across frames: upstream references and waveform baselines (evaluation)

Constraint: lossless is strict. Every idea here is a *predictor or reference*; the residual is still coded exactly.

**Method.**
1. A proxy pass (co-located 16×16 tiles, cost ≈ bit length of the zigzag residual), which over-states gains because it ignores our motion and intra modes.
2. In-codec instrumentation: for the tiles the real encoder still pays for (CODED/MCRES), how many exist *exactly* in history, and how many real bits they cost.

Exact equality is verified byte-wise in any build, so a hash collision can never break losslessness.

**Waveform baselines** (proxy, vs temporal delta; 8 clips)

| predictor | result |
|---|---|
| linear 2f₁−f₂ | **worse everywhere** (+1 … +16%): extrapolation doubles the noise, as predicted |
| median(f₁, f₂, 2f₁−f₂) | identical to f₁ (degenerate) |
| mean of 2 / 4 past frames (noise averaging) | −0.5 … +17%: content is rarely static long enough |
| best per tile of {delta, lin, mean2, mean4} | −0.3 … −3.6% (proxy only). Most of it is already covered by our MED/LEFT/TSUB/TXOR/MC choice |

→ **Waveform baselines: not worth a format change.** Geometric (affine/zoom) baselines are untested. The pan clip's gains are pure translation revisits, not warps. Test before building: fit affine per frame on tiles where translational MC fails.

**Upstream retrieval** (in-codec, 120 frames; share of *total* bits held by payload tiles that exist exactly in history, grid-aligned)

| history depth K | mc3 | pan | clip | scroll | bbb / hui / hgame / sc / csgo |
|---|---|---|---|---|---|
| 2 | 6.0% | 0.0 | 3.4 | 3.4 | ≤ 0.3% |
| 4 | 9.8 | 0.0 | 7.0 | 6.4 | |
| 8 | 11.0 | 5.1 | 7.0 | 6.5 | |
| 16 | 12.2 | 5.2 | 7.1 | 6.5 | |
| 64 | 15.8 | 9.2 | 7.1 | 8.0 | |

- **Value is front-loaded and thins out upstream:** dense near the current frame, sparse far back.
  - clip and scroll: alternating or animated states, all within t−4;
  - mc3: logarithmic in K;
  - pan: periodic revisits at ~8 and ~32–64 frames.
- **Camera content gets nothing.**
- **User idea, refined: tiered history.** Keep the near tier as full frames (t−1…t−4). Keep the far tier as a content-addressed store holding only tiles that changed (memory ∝ new content, not frames). A hit refreshes the tile.

| store (+ 4 frames) | mc3 | pan | clip | scroll |
|---|---|---|---|---|
| 8k tiles (6 MiB) | 10.1% | 0.0 | 7.0 | 6.5 |
| 32k tiles (24 MiB) | 12.0 | 5.1 | 7.1 | 6.5 |
| 128k tiles (96 MiB) | **15.9** | **9.2** | 7.1 | **8.0** |
| (64 full frames, ~400 MiB at 1080p) | 15.8 | 9.2 | 7.1 | 8.0 |

The tiered design gives the same hits as 64 frames at about a quarter of the memory.

**Net after signalling** (≈ 3 bytes per hit: kind nibble + tier/index), from the 128k-store column:

| clip | est. ratio gain |
|---|---|
| mc3 | ~15% |
| clip | ~5.5% |
| pan | ~5.5% |
| scroll | ~5% |

**Both objectives:**
- Hit tiles skip entropy decode entirely (one memcpy): decode gets faster on exactly these clips.
- The encoder can test the hash before its mode search: encode gets faster too.

**Design sketch (v0.9 candidate).**
- **New tile kind HIST**, two tiers.
  - *Near:* frame offset k ∈ {2,3,4} + the tile index in that frame (decoder keeps 4 recon frames; batch slots already hold them).
  - *Far:* store slot index (17 bits).
- **The far-tier store is deterministic on both sides:**
  - non-skipped tiles are appended in raster order at frame end;
  - a hit re-appends the tile (refresh);
  - it is a fixed-capacity ring, so the decoder never hashes;
  - the encoder keeps hash → slot and verifies bytes.
- **For frame parallelism, the far tier lags like the model chain:** frame i sees store content inserted by frames ≤ i−1−LP_DELAY. The far tier only matters ≥ 8 frames back, so the lag costs ~nothing. The near tier is served by slots (batch) or a 4-frame ring (serial).
- **Decoder scheduler:** an R chunk containing near-tier hits also depends on rows of frame i−k.

**Test plan before committing the format:**
- (1) A serial prototype with real signalling: measure the ratio and decode/encode fps on all 10 clips.
- (2) Shifted (non-grid) hits through a rolling hash on G rows. Scroll content moves by arbitrary pixels; MC covers t−1, but nothing covers t−k shifted.
- (3) Near matches (MCRES from t−k) in-codec. The proxy suggested csgo −6% and bbb −10% vs a plain delta, but our MC already captures part of that.
- (4) Pick the store capacity per resolution: about 32k tiles is the knee for 1080p, 128k for long revisits.

## 36. Rotation and Kronecker operations (notes p.1–3 + Gemini thread), verified and measured

**What the notes say, checked by script:**

| Note | Reading | Status |
|---|---|---|
| p.1 `MRot[M2]` → rows `2 3 1 2` | 90° clockwise rotation of a kernel | **[verified]** |
| p.2 `Rot(M)[01]`: `[0 0 1;1 2 0;0 1 1]` → `[1 1 0;0 3 1;1 0 0]` | element-wise XOR with the tib `01` (a value translation, not a spatial turn) | **[verified]** |
| p.2 `Build(n)[bit]`, `linear(n)[bits]`, "for [bits] in M(n,k) — Kronecker adjacent" | Kronecker product M ⊗ P: each entry is expanded by a bit pattern. `0 ⊗ anything = 0`, hence "0 will always persist". | **[verified]** |
| p.2 "quaternion depth rotation via GF(4) operations" | The tib XOR table is the product table of quaternions {1,i,j,k} with the sign dropped (Q8/±1 = Klein V4 = the three 180° rotations about the x/y/z axes). Tib XOR composes half-turns. | **[verified]** |
| p.3 "invert both = 180°" | True for any square tile. On a 2ᵐ×2ᵐ tile, 180° = XOR the Morton address with all-ones, which is the raster read in reverse. | **[verified]** |
| p.3 "invert either = 90°" | True only for the XOR table, because it is symmetric. In general one inversion is a mirror; 90° = transpose + one inversion. | **[corrected]** |
| (derived) | All 8 rotations/flips (D4) of a 2ᵐ×2ᵐ tile are GF(2)-affine maps of the Morton address (swap odd/even bits, XOR a mask). They are free to apply in a SWAR / `pshufb` decoder. | **[verified]** |

**Measured in-codec** (v0.8 encoder; tiles/blocks the codec still pays for; 10 clips):

1. **Rotated, flipped and value-translated tile matches.** History t−1…t−32 plus causal intra, 16×16 grid, exact.

   | Match class | Share of total bits, any clip |
   |---|---|
   | rotation / flip (D4) only | ≤ 0.04% |
   | XOR-constant per channel (p.2 `Rot`) | ≤ 0.06% |
   | add-constant per channel | ≤ 0.10% |
   | plain exact, for comparison | up to 16% (mc3) |

   **Dead.** Content does not recur rotated or shifted in value. This matches §25 (offset-invariant 0.0–0.1%).

2. **Kronecker structure of the coded residual.** A nonzero 4×4 residual block counts as a hit if it is exactly A(2×2) ⊗ B(2×2) under XOR or ADD.
   - The XOR and ADD forms find the same blocks, and the factor order does not matter.
   - Kronecker products beat outer products on the same blocks (KRON 15–18% vs OUTER_XOR 4–9% of residual bits).

   | Clip group | Kronecker hits |
   |---|---|
   | pan, clip, scroll, hgame | 15–18% of nonzero blocks, 18–21% of residual bits |
   | hui | 13% of blocks, 15% of bits |
   | csgo, ducks, sc, bbb, mc3 | ≤ 0.12% |

   - **Breakdown:**
     - 90–96% of hits are A ⊗ J₂: residual constant over 2×2 cells;
     - 4–9% are flat (DC-only) blocks;
     - period-2 tilings (B-only) are 0.1–0.3%.
   - **Cause: 4:2:0 chroma.** On those clips 91–99% of 2×2 cells have constant chroma, against 11% on csgo. Every clip with hits is an H.264 4:2:0 recording converted to RGB by ffmpeg (nearest-neighbour chroma). A residual where luma is unchanged but chroma changed is constant over the chroma cell. Pristine sources (mc3 4:4:4, bbb/csgo RGB) show ≤ 0.12%.
   - **Conclusion:** the Kronecker "win" is a 4:2:0-origin detector, not a property of screen or game content.
   - **Action:** if real inputs are natively 4:2:0 (NV12 from hardware capture, decoded video), add an NV12/YUV420 input path coded natively (1.5 B/px raw). Do not add an RGB Kronecker mode.
   - **Test-set flag:** ratios on clip/scroll/pan/hui/hgame carry this 4:2:0 structure. We need pristine RGB screen/game captures for decisions.

3. **Where rotation and Kronecker are established tools (not adopted; recorded for later):**
   - Walsh–Hadamard = H₁^{⊗n} and the GF(2) Reed–Muller transform [[1,0],[1,1]]^{⊗n} (an XOR-only involution) are Kronecker transforms.
   - Integer rotation by 3 lifting shears is exactly reversible **[verified, all 256² inputs]**. It is the basis of JPEG 2000 5/3 lossless, IntMDCT and reversible colour transforms.
   - For lossless coding, prediction + context modelling (JPEG-LS/CALIC, JPEG XL's predictor tree) generally beats reversible transforms. §23 already showed prediction consumes the algebraic structure.
   - Use: the image/visual track (progressive or scalable decode), not the transport codec's ratio.

## 37. Target = streaming with a user-side decoder (YouTube / Netflix / OBS): gap analysis

**Bitrate reality check.** Same clips, normalised to 60 fps:
- LOGOS v0.8 lossless, compared with x264 veryfast CRF 23 4:2:0 (typical streaming quality).
- For scale: YouTube 1080p60 uploads run ~8–12 Mbps, Twitch ingest ~6–8, Netflix 1080p ~5, Netflix 4K ~15.

| Clip | LOGOS lossless | x264 CRF 23 | Gap |
|---|---|---|---|
| csgo 1080p | 1244 Mbps | 19.0 | 65× |
| ducks 720p | 737 | 8.1 | 91× |
| sc 720p | 214 | 1.15 | 186× |
| mc3 1080p | 67 | 3.6 | 19× |
| bbb 1080p | 78 | 1.8 | 43× |
| hgame 1080p | 53 | 1.2 | 44× |
| hui / scroll / clip 1080p | 23–26 | 0.4–0.75 | 31–61× |
| pan 720p | 7.9 | 0.40 | 19× |

**Pushback: strict lossless cannot serve consumer distribution of camera or game video.**
- The gap is 19–186×. That is the information-theoretic price of keeping sensor noise, not an engineering shortfall.
- Lossless *does* fit three slots:
  1. **Screen-content streams** (desktop, coding, UI, slides): 8–26 Mbps at 1080p60 is deliverable on ordinary broadband. 4K Netflix is 15 Mbps.
  2. **Contribution / ingest**: OBS → server or LAN, in the NDI class (100–250 Mbps), feeding a cloud transcoder.
  3. **Recording / archive / editing.**

**Architecture options for a user-side decoder:**

| Option | What | Borrow from | Verdict |
|---|---|---|---|
| A. Lossless only | Product = screen-content streaming + contribution | RDP/RemoteFX, Parsec, NDI, HEVC-SCC | viable now |
| B. Two layers | Hardware lossy base (AV1/HEVC, decoded on the user's GPU at ~zero CPU) + LOGOS enhancement layer: exact text/UI regions, or a full residual up to lossless. Users take layers by bandwidth → adaptive bitrate. | MPEG-5 LCEVC (deployed, software-decoded enhancement), SHVC, JPEG XT | research track. The residual over a lossy base is noise-like, so the full lossless layer ≈ lossless cost; the region layer (text/UI) is where it pays. |
| C. Near-lossless (±δ, JPEG-LS NEAR) | Quantised residual in our predictive loop | JPEG-LS | small change; buys ~2–4×, not 50× |

**Streaming requirements vs v0.8 (the gaps):**

| Requirement | v0.8 state | Needed |
|---|---|---|
| Native 4:2:0 input | RGB24 only | NV12/I420 path (OBS's default encoder input; 1.5 B/px), plus I444/RGB as a profile. Lossless relative to the encoder's input format. Also removes the §36 test-set artefact. |
| Random access / segments (DASH, HLS, CMAF, 2–6 s) | carried model + history chain without end | Segment-start reset of model + history; measure ratio cost at GOP 120/240/360 |
| Adaptive bitrate ladder | one rate (content-determined) | Option B layers, or lossy rungs from another codec |
| Client decode | x86 AVX2/SSSE3, pthreads | ARM NEON + WASM-SIMD128 builds. Browser threads need SharedArrayBuffer (COOP/COEP headers). WebCodecs cannot host a custom codec → WASM decode + WebGL/WebGPU present. |
| Decoder memory on TVs/phones | far tier sized freely (96 MiB) | Levels: store size signalled in the header (e.g. 8k/32k/128k tiles); the decoder declares its level |
| Live loss resilience (SRT/WebRTC) | any lost frame breaks the chain until the next key frame | periodic refresh / key on loss; references only to acknowledged frames |
| Live latency | batch mode buffers threads+4 frames (~133 ms at 60 fps) | slices mode for low latency, batch mode for VOD |
| Container | raw frames | fMP4/CMAF sample entry; OBS output plugin |

**Revised priority:**
1. NV12/I420 native path + re-baseline every clip in its source format.
2. Segment resets: measure the ratio cost.
3. v0.9 tiered history with level-capped store, reset at segment boundaries. pan's 32–64-frame revisits still fit inside a 2 s segment.
4. NEON + WASM decoder; measure decode fps on phone/TV-class hardware.
5. Research: an LCEVC-style enhancement layer for screen regions over an AV1 base.

## 38. Scope decision: lossless archive (decoder side); near-lossless VOD only if competitive — measured

**Near-lossless (L∞ ≤ δ) prototype** (scratchpad nl/nl.c):
- closed-loop, LOGOS predictors (MED intra, temporal with global + local MV, temporal + MED of the difference, R/B from G residual);
- adaptive heat-context entropy, 30 frames;
- calibration at δ = 0: 6–11% *below* the real v0.8 ratio, so it is conservative.

**Gain over lossless:**

| δ | PSNR | Ratio vs lossless |
|---|---|---|
| 1 | ~50 dB | ×1.2–1.6 |
| 2 | ~45 dB | ×1.5–2.0 |
| 4 | ~40 dB | ×2.1–2.8 |

**Against x264rgb / x265 (4:4:4 RGB, preset medium), interpolated to the same RGB PSNR:**

| Clip | δ=1 (~50 dB) ours / best | δ=2 (~45 dB) | δ=4 (~40 dB) |
|---|---|---|---|
| csgo | ≥ 1.0 (x264 crf 2: 3.12 at 49.8 dB vs ours 3.31 at 49.9) | 0.85 | 0.56 |
| ducks | 0.99 | 0.86 | 0.52 |
| mc3 | 0.39 | 0.32 | 0.35 |
| bbb | 0.40 | 0.28 | — |
| hgame | 0.55 | 0.35 | — |
| clip | 0.39 | 0.23 | — |

- The transform codecs never bound the error: max |error| is 8–200 even at crf 2, against our hard ±δ.
- **Verdict: near-lossless does not compete for VOD.**
  - At VOD quality (≤ 45 dB) it is 1.2–4.3× larger.
  - It ties or wins only around 50 dB on noisy content.
  - Its real category is guaranteed-error mastering, medical or scientific archive.
- Kept as a cheap optional mode for later: decoder change = one multiply in the dequantiser. Not a focus.
- Per the user's rule ("otherwise focus on compression"): **focus = lossless ratio**, archive use, decoder on the user side.

**Lossless standing, refreshed** (120 frames, pristine clips, 1 thread):

| Clip | LOGOS v0.8 | x264 veryslow qp0 RGB | x265 slow lossless | FFV1 L3 | Decode fps, LOGOS vs x264 |
|---|---|---|---|---|---|
| csgo | **2.40** | 2.30 | 2.20 | 2.32 | **14.4** vs 4.3 (FFV1 7.2) |
| ducks | 1.80 | **1.82** | 1.81 | 1.72 | |
| sc | 6.2 | **6.72** | 6.69 | 2.62 | **30.4** vs 23.7 |
| bbb | 38.1 | **38.6** | 31.6 | 6.3 | |
| mc3 | 41.7–44.3 | **56.0** | 49.0 | 4.4 | **89** vs 68 |

- **We lead** on noisy content (csgo), in ratio and with 2–3× faster decode.
- **We tie** on ducks and bbb (within 1%).
- **Gaps:** mc3 (screen) −21…−26%, sc (game) −8%.

**What x264 veryslow has that we lack:**
- 16 reference frames;
- sub-pel motion;
- 4×4–16×16 partitions with their own vectors;
- adaptive CABAC.

**Compression roadmap (archive: heavy encoder OK, decoder must stay fast):**
1. **v0.9 tiered history** (§35). Measured +15% on mc3 → closes most of the mc3 gap. Archive allows a large store with no segment resets.
2. **Partition split:** 8×8 sub-tiles with their own mode/MV. First measure the potential in-codec on mc3/sc.
3. **Sub-pel motion** (deterministic integer filter, exact) for sc-type scrolling games.
4. **Encoder-heavy search:** exhaustive mode/MV, two-pass per-clip model priors.
5. **Native 4:2:0 / I444 input** for archiving 4:2:0 sources as-is.

## 39. v0.9 built: tile history (kind 7 HIST) — measured

**Format** (logos_pack.h):
- **Frame header byte 3** = `key | hist << 1 | noinsert << 6`. The store holds 2^hist tiles (17 = 96 MiB). Its size changes only on keyframes.
- **Kind 7 HIST:** a 3-byte entry with a 20-bit slot index. Decode = memcpy of the stored tile.
- **Store update, after each frame, both sides:**
  - every non-skipped tile is inserted in raster order;
  - content already stored moves to the head and its old slot is freed;
  - new content takes the head slot, evicting its occupant;
  - keyframes empty the store.
- **Hashing:** a fixed 64-bit hash decides dedupe only. The encoder verifies every match byte for byte, so a collision cannot break losslessness.
- **Encoder:** a HIST hit seeds the mode search at 384/16 bits; any cheaper mode still wins.
- **Batch calls:** code frame by frame when history is on (the store is serial).
- **Insert switch (bit 6):** the encoder skips the store update when under 1% of recently inserted tiles came back as hits (decayed over ~32 frames), except every 16th frame.
- **Update speed:**
  - two-pass update: hash all changed tiles, then table work with prefetch 8 tiles ahead;
  - streaming stores for the tile copy;
  - ≈ 350 ns per inserted tile: 80 hash, 80–110 copy (bandwidth-bound), rest table misses.

**Results** (120 frames, 1 thread, best of 2, all bit-exact; tests pass under ASan+UBSan, TSan, scalar and clang):

| Clip | Ratio off → on | Bytes | Decode Δ | HIST tiles | Frames without store update |
|---|---|---|---|---|---|
| mc3 | 41.7 → **49.6** | **−16.0%** | +8% | 4.5% | 0/120 |
| scroll | 115.2 → 122.3 | −5.8% | −3% | 2.9% | 0 |
| pan | 167.4 → 176.8 | −5.3% | −21% | 5.4% | 0 |
| clip | 123.0 → 129.2 | −4.8% | −9% | 3.0% | 0 |
| hui | 127.4 → 132.3 | −3.8% | −6% | 0.4% | 22 |
| bbb | 37.5 → 37.6 | −0.3% | −10% | 0.4% | 0 |
| hgame | 55.9 → 55.9 | −0.1% | −5% | 0.1% | 74 |
| csgo / ducks / sc | unchanged | 0 | −9 / +1 / +8% (noise) | 0 | 82–83 |

- mc3 now trails x264 veryslow lossless (56.0) by 11%, down from 26%.
- **Decode cost** is the insert work (≈ 0.35 µs per changed tile). It is visible where decode is already very cheap: pan's tiles are mostly global-motion copies, giving 562 → 442 fps, still 7× real time.
- **Open tuning:**
  - SIMD/CRC32 hash (~3× faster);
  - refresh HIST-hit tiles without re-hashing (the decoder knows their slot);
  - a yield threshold measured in saved bits rather than hits (bbb pays 10% decode for 0.3%).

### 39.1 Extensions tested (instrumented v0.9 encoder, real cost function, 120 frames)

On top of v0.9 with a 96 MiB store, for every tile still coded with a residual:
- **shifted exact:** exact match at *any* pixel position in t−1…t−8 (rolling 2D hash over all windows; self-check 0/2000 errors; matches byte-verified), priced at 5 bytes;
- **near, older frames:** MC residual from t−2…t−4 at {0, the 4 motion candidates}, 2-byte header;
- **near, store:** residual against a store tile found by a coarse key (v>>2 or v>>4), 3-byte header.

Saving = the codec's own cost minus the alternative's, as % of total bits.

| Clip | shifted exact | (of which: t−1 with \|v\| 9–64 / > 64; t−2..4) | near, older frames | near, store | **combined** |
|---|---|---|---|---|---|
| mc3 | **9.65%** | 5.26 / 4.20; 0.13 | 1.38 | 0.53 | **11.2%** |
| scroll | 1.87 | 0.07 / 1.71; 0.08 | 1.11 | 0.06 | **3.0** |
| pan | 2.53 | 0.01 / 0.02; **2.49** | 0.00 | 0.07 | **2.6** |
| sc | 0.00 | | **1.77** | 0.01 | **1.8** |
| clip | 0.01 | | 1.14 | 0.05 | **1.2** |
| hui | 0.02 | | 0.08 | 0.42 | 0.5 |
| bbb / hgame | ≤ 0.05 | | ≤ 0.23 | ≤ 0.07 | 0.3 |
| csgo / ducks | 0 | | ≤ 0.11 | 0 | ≤ 0.1 |

**Readings:**
1. **mc3's biggest remaining loss is a motion-search gap, not history.**
   - 9.5% of bits are tiles that exist exactly in t−1 at vectors the diamond search (±8 around candidates, global ±64) never reaches: window drags and jumps.
   - Fix: an **encoder-side hash motion search**. A rolling hash of all windows of the reference gives exact matches at any vector. The decoder only needs a long vector (int16): a plain copy.
2. **pan's shifted revisits sit in t−2…t−4** (not grid-aligned, so the HIST store misses them). This needs the **near tier as full frames** (3 extra frames, 19 MB at 1080p) plus a vector.
3. **Near-matches from older frames:** 1.1–1.8% on sc, mc3, scroll and clip. Same near-tier frames, MC residual.
4. **Near-matches through coarse store keys:** ≤ 0.5%. Not worth a mode.
5. **Camera content:** nothing, as before.

**Proposed v0.10 (one new tile kind):**
- Kind 5 is unused in the H stream (skips live in the skip map). It becomes **REF**:
  - arg = age (t−1…t−4) | residual flag;
  - +int16 dx, int16 dy (5 bytes);
  - cc bit = cross-channel for the residual form.
- Encoder:
  - rolling-hash exact search over t−1…t−4 (one table per frame, built once per frame);
  - MC-residual candidates in t−2…t−4.
- Decoder: keeps 4 reference frames; REF = copy or MC residual from frame t−age.
- Expected: mc3 +11% (→ ~55, level with x264 veryslow 56.0), scroll +3%, pan +2.6%, sc +1.8%, clip +1.2%. Decode stays a copy or the existing MC-residual path.

## 40. "Phase sum / phasor translation" (NotebookLM domains), checked for codec use

**What is defined:** the notes' terms are SPCW (prime-gap wave) positions folded mod 10 ("Matroska manifold"). The equations (ℙₙ = ∏Gₙ(W_𝔻), φZₙ = CφP_Z + k − 1, ωφ) have no numeric definitions for G, W, C or P, so they cannot be tested as written.

**The one operational counterpart in video:** the Fourier shift theorem. A translation is a linear phase ramp, and **phase correlation** (normalised cross-power spectrum → inverse FFT → peaks) recovers the translations present between two frames in O(N log N), independent of search range.

**Test 1: do the long-vector exact hits of §39.1 sit on phase-correlation peaks?**
- Hits are the exact matches the codec's search missed; peaks come from G channel, full resolution.
- The vector is −peak, exactly as the shift theorem predicts.

| Clip | top-1 peak | top-4 | top-8 |
|---|---|---|---|
| mc3 (t−1 window drags) | **80%** of saved bits | 81% | 81% |
| scroll (t−1 jumps) | 0% (top peak is not the jump) | 77% | **100%** |
| pan (t−2…t−4 revisits) | **99%** | 99% | 99% |

**Test 2: real bytes, encoder-only.**
- The top non-zero peak is fed as the frame's second global vector G1. It is already in the header and already a 1-byte candidate, so there is no format change and the decoder is unchanged.

| Clip | v0.9 | + phase-correlation G1 |
|---|---|---|
| mc3 | 49.6 | **55.2 (−10.1% bytes)**, bit-exact. Level with x264 veryslow lossless (56.0). |
| scroll | 122.4 | 122.4. Needs 4–8 peaks, and the header carries 2 global vectors. |

**Other items on the slide, mapped:**
- **Transport scheduling / idle gating:** already built (slices, frame-parallel batches, skip tiles, damage-tracked decode).
- **Heat code verification:** heat-context model (§24/§30).
- **Unitary phase rotation, reversible computation:** reversible integer transforms via lifting (§36). Exact, but no ratio gain over prediction for lossless.
- **Concentric log mapping:** log-polar resampling, i.e. Fourier–Mellin = phase correlation on a log-polar spectrum. It recovers rotation and zoom. Rotation matches measured dead (§36); zoom is untested, low priority.
- **φZₙ = CφP_Z + k − 1:** an affine recurrence. Taken mod 2ⁿ it is an LCG-style permutation. Golden-ratio multiplicative hashing (0x9E3779B97F4A7C15 = 2⁶⁴/φ) already addresses the v0.9 store.
- **Prime-gap products ∏Gₙ:** no coding use found. The product grows super-exponentially and carries no statistics of the pixel data.

**Roadmap change (v0.10):**
1. Encoder: phase-correlation candidate generator, on a 4× decimated frame with an exact refinement search at full resolution.
2. Format: up to 4 global vectors per frame (candidate list), for scroll-type multi-motion.
3. Then the REF kind (t−2…t−4 with long vectors) for pan-type revisits and older-frame residuals.

## 41. Deterministic-structure triage of the notebook screenshots (verified)

**Kept (deterministic, verified or built):**
- **Cayley–Dickson ordered pair → tower field.** GF(16) = pairs (a,b) of GF(4) tibs with β² = β + λ, λ ∈ {2,3} (λ=1 is not a field). Checked exhaustively: tibs `00ab` are exactly the GF(4) subfield (settles the §9 correction); conjugate = Frobenius x⁴; norm x·x̄ is a tib; x⁻¹ = x̄ / N(x). Use: polyform/kernel library arithmetic (nibble = pair of tibs, inverse via one tib inverse plus 2 GF(4) muls). No codec-ratio effect.
- "Memory Grab & Pass" = v0.9 HIST store / reference addressing (§39). Built.
- "Streaming heat-diff (Output2 = 1 + heat_diff2)" = skip map + heat contexts. Built.
- Phase translation = phase correlation (§40), measured −10.1% bytes on mc3. v0.10 candidate.
- GF4 invariant kernel library (65,536 4×4 kernels): tested §23, no gain on residuals.

**Dropped (no deterministic codec use):**
- Prime-gap indexing ℙn = ∏Gn(W𝔻): gaps after G1 are all even, irregular, with no O(1) random access (needs a prime table or sieve); ∏ of the first 30 gaps ≈ 2^55 (super-exponential, useless as an address); only 14 distinct values in the first 300 gaps. "Wave domain" has no defined operator.
- Hopf fibration, Lie log/exp (only for rotation/zoom motion; rotation measured dead in §36), trilinear Hilbert, spectral Laplacian, Recurrence Pattern Correlation (≈ heat contexts plus HIST).

**Prime-related structures that ARE deterministic and usable:** affine permutations x → (a·x+b) mod p (scan orders, hash mixing), CRT/residue number systems (parallel modular arithmetic), golden-ratio multiplicative hashing (already in tile_hash).

## 42. Prime sieves, polar spokes, and the "primes as nodes, complex integers as attachments" scaffold (verified, scratchpad/scaf/scaf.py)

- **Polar spokes are a plotting effect.** Plotting the point (p, p) (radius p, angle p radians) shows spokes because 2π ≈ 44/7 (error 2.5e-3) and ≈ 710/113 (error 5e-7). The spokes are residue classes mod 44 and mod 710. All φ(44) = 20 and φ(710) = 280 coprime classes are filled. Mod 3, 7, 9 and 11 classes are equal within 1.7% (Dirichlet), so a sieve only tells you which classes are empty. It carries no further exploitable structure. Mod 9 adds nothing structural beyond mod 3.
- **The deterministic form of the scaffold idea is Eisenstein/Gaussian integers as edge vectors.**
  - An icosahedral geodesic sphere / Goldberg polyhedron of class (m,n) is the Eisenstein integer α = m + nω, with T = N(α) = m² + mn + n².
  - Counts: F = 20T, V = 10T + 2, 12 pentagons and 10(T−1) hexagons in the dual.
  - Composition multiplies: GC(α) applied after GC(β) = GC(αβ) (Deza–Dutour 2004). Checked: (2,1)·(1,1) = (1,4), T 21 = 7·3.
  - The Eisenstein primes are therefore the irreducible subdivision steps: (1,1) T=3 (√3 step); (2,0) T=4 (2 is inert); (2,1) T=7; (3,1) T=13; (3,2) T=19; (5,0) T=25 (5 is inert).
  - Which rational primes give a step is decided by p mod 3: 3 ramifies, p ≡ 1 splits (chiral pair), p ≡ 2 is inert (step p², achiral). This is where the mod-3 sieve actually matters.
  - The same T gives distinct spheres when the factorizations differ: (5,3) = (2,1)², while (7,0) = 7 = (2,1)·conj(2,1). Both have T = 49.
  - Octahedral/cube analogue: Gaussian integers, T = m² + n², with p mod 4 deciding.
- **Exact icosahedral symmetry:** the 120 unit icosians (quaternions over Z[φ]) are closed under multiplication; verified with exact Q(√5) arithmetic. This is the binary icosahedral group and the vertex set of the 600-cell. It gives rotations with no floating-point drift.
- **Network-theory match:** the LPS Ramanujan graphs use primes plus integer-quaternion generators to build optimal expander scaffolds.
- **Compression consequence:** a geodesic sphere with 10T+2 vertices = base solid id + α (2 small integers). The prime factor chain of α gives an exact progressive refinement (LOD) sequence.

## 43. Pre-sanitation masks before coding (measured, 30 frames, v0.10-dev, hist 17)

| Clip | Original | Fixed XOR mask, low 2 bits (dither) | Gray code x^(x>>1) | Histogram compaction |
|---|---|---|---|---|
| mc3 | 40.5 | 15.2 | 30.8 | 40.5 |
| bbb | 53.2 | 28.2 | 32.1 | 53.2 |
| sc | 5.1 | 3.3 | 3.5 | 5.1 |
| ducks | 1.9 | 1.8 | 1.6 | 1.9 |
| csgo | 78.48 MiB | worse | worse | 72.66 MiB (−7.4%) |

- **Dither / position-locked masks** halve the ratio. A known mask adds no information but breaks everything the coder exploits: flat areas, MED smoothness, skip/COPY/HIST equality, and shifted matches, because the mask does not move with the content. H(X⊕M|M) = H(X) is the best case, and the coder cannot reach it.
- **Gray code** costs 20–45%: predictors and residuals rely on arithmetic closeness, which Gray coding scrambles.
- **Only a content-locked value map helps:** histogram compaction (per channel, the used values → dense ranks). It is monotone and injective, so hashes, equality and matches survive. It wins where the RGB histogram has interior gaps: csgo uses 220 of 256 values across 0..255, the limited→full range expansion signature of YUV-sourced RGB (OBS/H.264 captures). Cost: a 3×256-bit map per keyframe. No gain where histograms are dense or contiguous.

## 44. GF4→GF3 "crash" operator: merge two tib states, rebuild with a transient tib (measured, scratchpad/mask/crash.py)

Setup: MED residuals as zigzag bytes, 4 frames 1080p. Each tib position is coded given (the higher tibs of the same value, and the same tib of the left and top residuals). For each tib position, the merged pair is the one that shrinks the reduced stream most.

| | mc3, bits/value | csgo, bits/value |
|---|---|---|
| byte given heat (codec-like) | 1.359 | 4.907 |
| tibs, direct | 1.436 | 4.985 |
| tibs, crash (reduced + rebuild tib) | 1.436 (identical) | 4.985 (identical) |
| contexts where the merged pair never mixes (rebuild free) | 0% | 0% |
| rebuild tib guessed by the majority in its context | 92–99% | 57–98% |

- The reduced stream does shrink (mc3 tib0 0.145 → 0.069), but the rebuild tib carries exactly the difference. This is the chain rule, H(X) = H(f(X)) + H(X | f(X)), and it holds in every context. The operator is a binarization (a relabelling of how the symbol is coded), not a source of gain.
- The rebuild tib could only be dropped in contexts where the two merged states never both occur. On real residuals that is 0%. A majority guess is often right, but the misses must still be sent, and their cost is the rebuild entropy.
- GF(3) is not a subfield or quotient of GF(4) (characteristic 3 vs 2), so the crash is a set map with no algebraic structure.
- The case where merging is genuinely free is states that never occur at all. That is per-channel value compaction (§43): csgo −7.4%.
- Tib-wise coding with tib contexts is slightly worse than the codec's byte-heat contexts (+5.6% mc3, +1.6% csgo).

## 45. Section absent-state collapse, exact in-codec accounting (all 10 clips, 120 frames, v0.10-dev, hist 17)

Instrumented encoder (scratchpad sect/sx.c): every queued rANS symbol is costed with the frame's real table, log2(4096/freq). Per section and symbol group (16-ary value symbols, binary zero flags), the absent set A is chosen. The symbols of the section are then re-costed with their context's table renormalised over the present symbols, log2((4096 − ΣA freq)/freq). Side info is coded adaptively across the clip: cap = the max symbol (17-ary); single = one absent symbol (17-ary); mask = the full absent bitmask (binary, conditioned on bit position and previous bit). Ideal arithmetic: no re-quantisation loss and no decoder table-switch cost, so this is an upper bound. Net = saving − side, as % of the whole file:

| Clip | mask 16×16 | mask 32×32 | mask 64×64 | cap 32×32 | single 32×32 |
|---|---|---|---|---|---|
| bbb | +0.63 | +0.42 | +0.24 | +0.36 | +0.20 |
| clip | +0.30 | +0.19 | +0.12 | +0.17 | +0.07 |
| csgo | +0.26 | +0.18 | +0.09 | +0.17 | +0.08 |
| ducks | +0.02 | +0.03 | +0.03 | +0.03 | +0.01 |
| hgame | **+0.98** | +0.40 | +0.17 | +0.22 | +0.15 |
| hui | +0.22 | +0.22 | +0.15 | +0.21 | +0.07 |
| mc3 | +0.40 | +0.33 | +0.23 | +0.30 | +0.09 |
| pan | +0.30 | +0.29 | +0.24 | +0.24 | +0.10 |
| sc | +0.36 | +0.35 | +0.22 | +0.35 | +0.10 |
| scroll | +0.40 | +0.27 | +0.18 | +0.19 | +0.10 |

- **Real number: +0.02 … +0.98%, typically 0.3–0.4% at 16×16 and 0.2–0.4% at 32×32.** That is a third to a quarter of the standalone tib-model estimate (+1.27% at 32×32 on mc3), because the codec's heat contexts and per-4×4 zero flags already capture most low-magnitude structure.
- Smaller sections always win once the side info is coded adaptively. The single-state collapse (the literal 11→10 idea) is the weakest variant. Per-frame sections give ~0, because the per-frame tables already adapt.
- The decoder would need per-section renormalised tables (a division or table rebuild in the inner loop) for ≤ 1%. **Not adopted.** Revisit only together with a context-model rework (e.g. adaptive per-section model mixing), where it could come almost for free.

## 46. Adversarial review of v0.10-dev, and fixes (measured; scratchpad review/, review2/)

A review agent tried to break the codec (correctness, robustness, compression cliffs, speed cliffs). Everything below was reproduced. The fixed source is the benchmarked v0.10-dev; the pre-fix source is kept as `tests/bench/versions/logos_pack_v10hc.c`.

**Correctness: no losslessness bug found.**
- Bit-exact under ASan + UBSan and in optimised builds through `lp_decode`, `lp_decode_damage` and `lp_decode_frames`.
- Sizes 1×1 … 65535×1, 3840×2160 (the decimation-8 path), odd tiles.
- Out-of-range configs (negative ranges, slices 99, threads −2).
- `lp_reset` mid-stream with the decoder not told, and batch calls mixed with serial calls.
- The existing suite also passes under TSan, in the scalar build and with clang.

**Fixed:**

| # | Finding | Fix | Result |
|---|---|---|---|
| C1 | Phase-correlation refinement random-walks on flat SAD (grain, noise, text): the hill climb accepts any lower SAD. Noise pan ±(64..79, 0..7): 80/128 vectors missed; decimation 8: 111/128; text scroll: 68/256. A miss costs the whole frame (P ratio 1.0, 6.2 MB instead of ~60 KB). | Score every offset within ±d of each peak on 96 sampled tiles, stop once all sampled tiles match exactly, then a 1-px climb on the full sample. | 0/128, 0/128, 0/256 missed. Real clips: −0.04% (csgo) … +0.09% (mc3) bytes, i.e. neutral; encode cost about the same. |
| R1 | `lp_decode_frames` accepted a frame that left trailing bytes in the threaded path (serial path required all bytes): 17 trailing bytes → returns 3 with 1 thread, 10 with 4 threads. | The batch path requires consumed == len, like `lp_decode`. | Both return 3. |

**Open (measured, not fixed):**
- **A1 integrity (archive scope).**
  - No checksum anywhere: a flipped payload byte decodes as wrong pixels with no error for the rest of the GOP. Flipping byte 20 of frame 4 gave silently wrong frames 4–8, then frame 9 failed; the keyframe recovered.
  - Truncation is detected: frames 4–9 fail, and the next keyframe decodes exactly.
  - FFV1 has per-slice CRCs. Proposal: a per-frame CRC-32C, 4 B/frame (+0.3% even at the static-desktop floor).
  - **Fixed (bitstream 10):** header bytes 16..19 hold the CRC-32C of the whole frame without those 4 bytes (SSE4.2
    instruction, 8-way table fallback, both give E3069283 for "123456789"). lp_decode, lp_decode_damage and the batch
    header scan reject a mismatch before any state changes, so the same decoder takes the next intact frame. Unit test:
    64 single-bit flips per frame on 10 streams are all rejected, resync is exact, batch decode stops at the bad frame;
    with the check disabled the test catches 42 to 92 accepted corrupt frames per stream.
- **R2 recovery:** after a failed frame the model and reference have advanced past it; retry or skip is unsupported. Documented in the header: resume at the next keyframe.
- **C2 fast layers at the frame edge:** layers at +150 / −170 px/frame in the top bands reach only ratio 4.5–6.6 (G vectors wrong on 4 of 5 P frames); the same layers in the centre reach 13.3. Suspected cause: the Hann window down-weights edges, and only 2 global vectors exist while per-tile vectors stop at ±127.
- **C3 no sub-pel, zoom, rotation or weighted prediction** (640×368 P frames):

  | Motion | P ratio | P encode |
  |---|---|---|
  | Integer pan | 157 | 10 ms |
  | 0.5-px pan | 3.4 | 91 ms |
  | Zoom 1% | 4.05 | 107 ms |
  | Rotation 0.5° | 3.86 | 97 ms |
  | Fade 3% | 4.36 | — |

  Intra alone gives about 2.3. These clips are also the encode-time worst case, about 1 fps at 1080p.
- **C4 per-frame byte floor:**
  - A static 1080p frame costs 1449 B: a 1020 B raw skip map plus 44 B per slice (12 B of lengths and 32 B of rANS state, written even with no symbols). That caps the ratio at about 4300.
  - Fix candidates: a run-length or rANS-coded skip map, and omitting empty slices' state.
- **C5 limited palette:** 4 random levels cost 4.8 bits/value against an entropy of 2. There is no palette or value-map mode (a value map gave −7.4% on csgo, §43).
- **C6 worst-case expansion:**
  - Noise expands +0.29% at 640×368, up to +14–22% at 16×16.
  - `lp_max_frame_bytes` (3.13× raw) is about 3× any measured frame, which over-allocates batch buffers.
- **S1 phase correlation runs at ≥ 8 changed tiles:** 1080p frames with 7 vs 8 changed tiles encode in 5.1 vs 17.6 ms, with equal bytes. Gate it on the changed fraction.
- **S2 fixed per-frame encoder cost of about 130 µs:**
  - 16×16 encodes at 5.5 MB/s against 133 MB/s at 1080p.
  - About 48% of that is clearing and scanning the 256×256 dominant-vector histogram; about 25% is model table rebuilds.
- **S3 worst-content speed:**
  - Noise P frames encode at about 1.4 fps at 1080p (the per-tile mode search, not the MV search) and decode at about 6.5 fps.
- **Suspected:**
  - A stream header with hist = 20 makes the decoder allocate about 830 MB, and `hist_alloc` frees the old store before range-checking.
  - threads > 16 creates threads + 4 slot contexts while the pool caps at 16.
  - `pc_ok` was not cleared after `lp_encode_frames`, so the next serial frame correlated against a stale spectrum (encoder-only). **Fixed.**
  - The hist = 20 allocation is within the normative range (8–20, a 768 MiB store), so it is by design. A decoder-side memory cap is a future option.

The stress suite (§47, `tests/bench/scripts/gen_stress.py`) turns C1–C5 and the competitors' known weak spots into 24 clips, run against every codec.

## 48. v0.10 final round (measured; tests/bench/RESULTS.md "v0.10 against the field")

**Built (bitstream 10, unreleased, so the version number is unchanged):**
- Phase-correlation gate: 6 quiet frames (3 lost 2.75% on mc3, where PC use comes in bursts).
- Decoder: direct slot→symbol table per context (442 KB) and 16-bit rANS renormalisation (state in [2^16, 2^32), one
  conditional 2-byte read per symbol). Decode 1.15–1.51× faster, size unchanged (−0.001…−0.008%).
- Value map: a new value that still fits extends the channel's map in an ordinary frame (mask byte | extended << 3, then
  the new bitmaps); only an overflow drops it. A one-pixel overlay cost +4.29% before, +0.05% now.
- Quarter-pel motion on explicit-vector tiles: fraction in the 4 spare header bits; header kind 5 (never a stream entry,
  skips are in the skip map) selects a bicubic filter (Keys a = −0.5, taps /64) instead of bilinear. Both filters are
  searched and costed per tile. bbb −6.8%, csgo −4.5%, sc −3.2%, mc3 −1.9%, ducks −1.4%. The §26 estimate (−4.6…−12.3%)
  was a G-only proxy; the real gain is smaller where intra wins anyway.

**Measured and rejected:** frame/tile entropy contexts (< 1%, would cost decode speed), 8×8 motion partitions (0.2–2% at honest
header cost, +20–40% encode), fast2 (+5–9%), history off (+4–10%).

**Result:** 8 wins of 10 against the best of 16 codecs (losses: sc −5.3% to x264-veryslow, ducks −1.5% to VP9), encoding 3.3–31×
and decoding 1.5–6.6× faster than the rival where it was timed. Encode on motion content dropped to 0.59–0.84× of v0.10-dev
(sub-pel search); a fast preset needs a single-filter search.

**Open:** the value map never shrinks (12 transient values: +2.6%); composite streams (webcam inset) need a tile-scoped map;
remaining sc gap is texture prediction (6-tap, multi-reference).

## 49. Multi-reference panel (v10mr … v10mr5; bitstream 10, still unreleased)

**What it is.** Explicit-vector tiles may predict from any of frames t‑2 … t‑(P+1) since the last keyframe, not only t‑1.
The encoder declares P per keyframe (`lp_config.panel`: 0 = default 16, −1 = off, max 32; the encoder caps P so the panel
stays under 512 MiB). The decoder keeps that many extra frames and follows the stream.

**Signalling** (row-sticky reference, in the tile-header stream): `0x50` back to t‑1; `0xE0|v` frame t‑(v+2) (v < 16);
`0xD0 d` frame t‑d for d ≥ 18. The reference stays set for the rest of the row until changed.

**Search (encoder).** Per tile: quick integer score at 4 positions per panel frame (current vector, distance-scaled
vector, zero, scaled global G0); phase 2 only for frames whose integer SAD beats t‑1's × MREF_BAR/16; the best
MREF_TOP frames ± MREF_NBW neighbours get integer refinement, the best MREF_EVAL get quarter-pel and exact costing.

**Coupled-cost gate (v10mr4).** A live panel slows the decoder: tiles predicted from cold frames miss cache, and skip
tiles need extra copies because `cur` rotates through t‑(P+1). The encoder keeps decayed sums (MREF_DECAY 0.875,
~8 frames): decode base cost mr_b and extra cost mr_e every frame, bytes saved mr_s and total mr_c on measured frames,
and keeps the panel live while mr_s·mr_b ≥ MREF_LAMBDA·mr_c·mr_e. The decode cost model (ns per byte / tile / copy,
MREF_NS_XCOPY 65 per extra skip copy, MREF_NS_COLD 15 per tile into a cold buffer) was refit with a callgrind cache
simulation (est. cycles = Ir + 10·D1 misses + 100·LL misses). The panel starts asleep; a sleeping panel is still
searched every 8th frame (dry run) and wakes when it would save ≥ 1/MREF_WAKE.

**Depth fix (v10mr5).** A live panel fills one slot per frame, but the gate judged it after MREF_RAMP (4) frames, so a
dry-run win at t‑20 woke the panel, it slept before t‑20 existed, and the loop repeated. The dry run now records the
deepest winning distance and the live panel is judged only once it holds that many frames. Found by `test_far_ref`
(content repeating every 20 frames). scroll −1.12%, mc3 −0.38%; decode cost flat (0.998× / 1.005× by cache-sim).

**Result (120 frames, h17, 1 slice, size vs v0.10):** sc −3.10%, pan −1.80%, clip −1.21%, csgo −0.83%, mc3 −0.11%
(−0.49% after the depth fix), scroll −0.10% (−1.22%). All decode exactly. Encode on sc ~1.9× slower (search); decode
throughput within machine noise.

## 50. Code accounting audit (v10mr5)

gcov over test_pack, the 10 clips under every mode (fast, fast2, slices × threads, batch with panel on/off, damage,
vmap, no_pcorr, lp_multi) and all 24 stress clips: 99.32% of lines run. Every never-run path was archived
(`tests/bench/versions/logos_pack_v10mr4_preaudit.c`) or given a test:
- removed, never ran / superseded: LP_R16=0, LP_SYMLUT=0, PC_EXH=0 paths, LP_CURPF, LP_PPROBE, LP_MRPROBE (265 lines);
- removed, ran without a reason: panel prefetch (decode A/B: off ≥ on on every clip);
- kept, reachable only with panel −1: the frame-parallel batch path (now tested by test_integrity and test_batch with
  panel −1; with the default panel test_batch had been testing serial coding only).

Source 3362 → 2989 lines (−11%), bytes identical on every clip. Analysis switches kept: LP_PTPROBE, LP_DUMP,
LP_HDUMP, MREF_FORCE.

## 51. sc gap decomposition (v10mr4 vs x264 veryslow qp0)

ours 50.54 MB vs x264 49.38 MB (+2.36%). We win the intra frame; the whole gap is in P frames. x264 factorial: inter
8×8 partitions each with its own reference are worth 2.4% (single-reference 8×8: 0.85%); intra 4×4/8×8 0.13%. Our
partition probe (LP_PTPROBE, per-quarter panel reference): 0.88% at 2 B per extra vector, 1.21% at 1 B. Plan to close:
tile-header entropy coding (~0.5–0.7%, also makes 1 B vectors reachable) + 8×8 partitions with per-quarter panel
reference (~0.9–1.2%) + entropy contexts (~0.8%, decode cost). `tests/bench/results/sc_gap.txt`.

## 52. Skip-map coding (v10sk)

The skip map (1 bit per tile per frame) was raw. Study on dumps (LP_HDUMP): context left | above | previous-frame bit,
with a static probability per context per frame, matches adaptive coding (pan 11.0% of raw vs 10.5%).

**Format.** Mode byte: 0 raw; 1 coded, contexts L/U/prev; 2 coded, prev taken as 0 (frames coded in a batch); 3 nothing
skipped. Coded = 8 × 6-bit addresses into a fixed 64-entry log-odds table of 12-bit probabilities (6 bytes) + u32
length + binary rANS (L = 2^23, byte renormalisation). Off-frame neighbours count as skipped. The encoder picks raw
when smaller. Batch decode decodes all maps in order before the workers start.

This is the first use of "an address expands to a table": the stream sends 6 bits per context, the table is fixed.

**Result (120 frames, vs v10mr5):** pan −2.55%, hui −1.92%, clip −1.83%, scroll −1.71%, mc3 −0.79%, bbb −0.64%,
hgame −0.51%, sc −0.10%, csgo −0.05%, ducks −0.03%. Stress: text_scroll −15.6%, desktop_idle −15.6%, static −2.0%,
none larger. Decode +0.6% by cache-sim, −0.9% by wall clock (noise).

## 53. Tile-header entropy coding study (built in §61)

Header bytes are 1.5% of sc and up to ~3% on small-stream clips. Tested on header dumps:
- per-frame tables: −26…−65% of header bytes; "carry the last table or resend" (the residual coder's rule) does as well;
- presets by frame-complexity class (trained on the other 9 clips): erratic (csgo +23% without vector prediction) —
  complexity class does not predict the symbol mix;
- per-panel window tables (16 frames): best on small clips but need encoder lookahead;
- **address tables** (generator families: two-sided geometric + zero mass for vectors, top-k + rank decay + floor for
  kinds; ~9–40 bits per table) chosen per frame among carry / exact / address: within 0–4 points of lookahead.
- lookahead sweep W = 1, 2, 4, 8, 16: total −50% / −51% / −51% / −51% / −51%; flattens at 4, peaks at 8; 16 is worse
  on sc.

Decision: build no-lookahead carry | exact | address with vector prediction. Expected ~0.4–1.5% of file on small-header
clips, ~0.7% on sc. `tests/bench/results/header_entropy.txt`.

## 54. Decisions recorded (Dec 2026)

- **Decoder memory cap is inferred per system, decoder side.** The decoder will read the machine's available memory
  and derive the largest safe panel and tile store from it, refusing streams that need more, rather than a fixed cap.
  (Today: no decoder cap; the encoder caps the panel at 512 MiB; a hostile stream may ask for a 32-frame panel and a
  768 MiB store. `hist_alloc` frees the old store before checking the new size — fix with the cap.)
- **4K is a v2 shipping requirement**, tabled for now.
- Tuning is checked on held-out data: `tests/bench/scripts/tune_matrix.py` (§55).

## 55. Tuning matrix (benchmark panel)

`tune_matrix.py` runs every encoder tuning variant (`tune_variants.txt`: each knob one step down and up, panel size,
gate, search, phase correlation, quarter-pel filter) against the shipped settings on any clip directories, verifies
every round trip, and splits results into "tuned" (the 10 clips every constant was chosen on) and "held-out" (any new
clip, and the synthetic stress set). A variant that wins on tuned clips but loses on held-out ones is flagged OVERFIT.
New clips need only a `manifest.csv` (name,W,H,frames) or a name like `name_1920x1080.rgb`.

## 56. Call-overhead check and memcheck clean-up (v10sk2)

No recursion in the codec, and call overhead is < 0.3% (every frequently called function does 176–5500 instructions per
call), so tail-call work has nothing to gain. The profile found decoder-side zeroing instead: the 16 panel frames were
calloc'd (8% of instructions when a process re-creates decoders). Panel slots are now malloc'd with only the 32-byte
read-past tail zeroed (a slot is read only after a full frame is written into it). The value-map remap now converts
only buffers that can still be read (ref once a frame exists, panel slots below pan_n): test_pack under memcheck went
from 1.3M errors to 0. Bytes identical. `tests/bench/results/call_profile.txt`.

**First run (Dec 2026, 912 cells, all lossless):** no OVERFIT flags; the shipped settings hold. The held-out set exposed
one large gap: the panel gate. With the panel forced live, subpel_pan is 73% smaller, shake 21%, fence_pan 7% (30–60
frame clips): the panel starts asleep and probes every 8th frame, so on short motion clips it wakes late. Next
compression item ahead of header coding. Results in RESULTS.md "Tuning matrix, first run".

## 57. Panel gate start after a keyframe (v10sk3)

Trace (subpel_pan): the panel saves 96–99% of every frame once live (t-2 is an exact 1-px shift), but it started asleep
with the first dry-run probe at frame 8, so frames 1–9 cost ~100× a live frame.

**Built:** after a keyframe the panel starts live (MREF_START 2) and sleeps after MREF_PATIENCE judged frames that do
not pay; sleeping after that start is not counted as a failed wake (no probe backoff, MREF_NOINITFAIL); a sleeping
panel is probed every 4th frame instead of every 8th (MREF_PROBE 3).

**Measured** (66 clips incl. 5 real held-out clips and 9 form factors; 330 + 636 verified cells): subpel_pan −73.1%,
shake −9.9%, fence_pan −7.4%, rotate −3.4%, parallax3 −3.1%, zoom −2.5%; tuning clips −0.13% (worst bbb +0.065%); real
held-out and form factors within 0.25%, never larger. The startup loss was the whole effect on short motion clips; on
real footage the old gate was already near the forced-live bound. Cost: encode +3%; decode +0.5% on game content,
+3.8% on a 30-frame UI clip (cache-sim). Rejected: probing densely after a keyframe (recovers 75% of the startup loss at
encode cost only, but start-live recovers all of it). Remaining gap to forced-live: shake (bursty motion), mc3 −1.8%:
the gate trades those for decode time by design. `tests/bench/results/gate_start.txt`.

## 58. Intra block copy and 8×8 split, measured on today's codec (LP_IBCPROBE)

Exact copies from the already coded part of the same frame, per coded tile, against the encoder's cost of the tile's
chosen coding (`tests/bench/results/ibc_probe.txt`, 28 clips). Share of whole-clip bytes (120 frames ≈ a keyframe every
2 s at 60 fps): text_scroll IBC16 32% + exact 8×8 quarters 21%; desktop_idle 10.6% + 24.7%; mc3 1.6% + 1.4%; UI form
factors and hui 0.3–0.7% + 1.4–2.4%; games ≤ 0.4%; camera 0. The §25 figure (−20.5%) was one mc3 keyframe; today's
mc3 keyframe: 13.1% whole tiles, 21.9% with quarters.

**Decision: one mechanism for both items.** A split tile = four 8×8 quarters, each with its own prediction source
(vector into t-1, a panel frame, or the current frame = IBC), and one 16×16 residual through the existing payload
coder. Whole-tile IBC = the copy-only case. Free header values: 0x9_, 0xB_, 0xF_ (kinds 1/3/7 with the cc bit).
In-frame vectors need ±8191 px (4K/v2): 28 bits. Build order: whole-tile IBC (text/desktop gains, decode = memcpy),
then the split (UI quarters + sc/mc3 motion partitions, spec §51). Positioning (archive and datasets first, real-time
capture second; target content = pristine synthetic RGB) makes both worth more than on camera footage, where they are 0.

## 59. Intra block copy, built (v10ibc)

Whole-tile IBC from §58, built. Header value 0xB_ (COPYMV with the cross-channel bit, never used by COPYMV): 4 bytes, the
low nibble + 3 bytes = dx (signed 14 bit) << 14 | dy (signed 14 bit), ±8191 px (4K-ready). The decoder copies the 16×16
block at (x+dx, y+dy) of the frame being reconstructed; valid sources lie fully above the tile row (any slice) or fully
left of the tile. Allowed on keyframes; no payload; a reference prefix before it is invalid. Header-stream REPEAT works
on it (entries are compared over their full length), so a run of tiles with one vector costs ~1/16 B each.

**Slices.** Restricting sources to the tile's slice lost a third of the gain at the default slicing (text_scroll
−10.8% vs −14.3%, mc3 −1.4% vs −2.8%). Sources may lie in any slice above: the threaded slice decoder keeps per-row done
flags (mutex + condvar) and a row with such a copy waits for its source rows. Slices are taken in index order, so every
slice waited on is running or done: no deadlock; a failing slice marks all its rows done. The batch (frame-parallel)
decoder reconstructs a frame's rows in order and needs nothing.

**Encoder.** Per frame, a 32-bit 2D rolling polynomial hash of every 16×16 position (row hash along x, column roll along
y; the column pass vectorises), bucket heads sized for ~16 positions per bucket (cache-resident), chains inserted in
reverse raster order so a lookup walks sources top-down and stops at the first one below the tile. Candidates are
verified by memcmp. The slice's previous IBC vector is tried first. An exact copy (cost 3 B over a coded tile's header)
ends the tile's motion search; coded operators still run and win when cheaper.

**Gate.** The table costs ~28M instructions per 1080p frame. Copies per coded tile separate content: games ~1/1000,
real scrolling ~1/300, screen text 1/300…1/25, keyframes 9–77%. Built on keyframes; on P frames while the previous
frame had ≥ 2 copies and ≥ 1/512 of its coded tiles (fast preset 1/64), with 2 frames of tail; otherwise a probe every
8th frame. Encoder cost vs off (16 frames incl. keyframe): hgame +2.9%, clip +4.5%, scroll +12.8% (stays on, −0.3%
bytes), park_joy +0.5%.

**Measured** (`tests/bench/results/ibc_build.txt`, `ibc_cells.csv`, auto slices, 52 clips, all exact): geomean −0.63%,
held-out −0.79%, tuned −0.21%. text_scroll −13.95%, checker_dither −7.71%, desktop_idle −6.51%, mc3 −1.22%, scroll /
hui / two_fast_layers −0.17…−0.18%, portrait_ui −0.12%; camera clips, csgo, sc 0; worst parallax3 +0.077%, clip +0.008%.
Decode gets cheaper: instructions text_scroll −42%, mc3 −7.3% (a copy is a memcpy instead of entropy decoding and
prediction). The probe's upper bound (§58: text_scroll 32%) assumed one slice and charged no side effects; one slice
gives −15.6%.

Next (§58 decision): the 8×8 split (quarters with their own source, IBC included, and one 16×16 residual).

## 60. Split tile, built (v10split)

The §58 decision, built. Header value 0x9_ (kind 1 with the cross-channel bit, never used by COPY), 2–18 bytes:
e0 = 0x90 | res (a 16×16 payload follows, coded like kind 4) | cc << 1; e1 = a 2-bit type per 8×8 quarter (raster
order), then per quarter: MV 3 B (fraction | ref << 4, int8 dx, dy; ref 0 = t-1, r = panel slot r-1; bilinear only),
IBC 4 B (as the 0xB_ entry, 8×8 source in the frame being decoded, same causal rule), SAME 0 B (the previous quarter's
source), COLOC 0 B (co-located t-1; zero prediction on keyframes). Keyframes allow IBC / SAME / COLOC. A split tile's
MV candidate for its neighbours is its first t-1 MV quarter (0 if none), the same on both sides; ignoring this (0
always) cost csgo +2.4%. The threaded decoder waits for IBC quarter source rows as for whole-tile IBC.

**Encoder.** Tried on tiles whose best coding costs > 12 B (P frames; keyframes only while the IBC table is built).
Per quarter: an exact 8×8 IBC match (second hash table, 8×8), a t-1 search (seeds: zero, the tile vector, the four
candidates, the previous quarter; integer diamond from step 4, then half- and quarter-pel rings) and, when the panel
is live, the tile's two best panel frames by integer SAD if they beat t-1's tile SAD. Choice per quarter by SAD +
24 per side byte; consecutive equal sources become SAME; one source for all four is left to the tile modes. Two
composites are costed exactly (t-1 only, and panel allowed when a panel quarter was chosen) and the cheaper is kept:
choosing by SAD alone let a panel quarter displace the t-1 source and lost on two_fast_layers (+0.42%). Keyframe
splits need four exact quarters (a zero-predicted quarter costs more than its estimate: hui +0.3% otherwise). A tile
whose header entry would repeat the previous one is charged only the repeat (~0 B), so a split must beat that.

**Speed.** Quarter SAD in SSE2 with early exit (bytes identical): encoder instructions vs no split ducks +18.4%,
csgo +14.1%, mc3 +14.0%, with panel quarters mc3 +17.6% (shake +8.4% for −3.6%). Rejected: a SAD pre-gate before
residual costing (no saving: the composite always beats the tile vector on SAD) and a win-rate gate (win rates do
not separate content: ducks wins 15% of tries by tiny margins). Fast preset: split only on full-search frames and
where the previous frame's tile or the left / upper tile was split: +1…+5% encode, about half the gain (mc3 −1.4%
of −2.7%). Decoder: instructions text_scroll −32%, mc3 −2%, shake −1.6%; a quarter is a copy or one bilinear fetch.

**Measured** (`tests/bench/results/split_build.txt`, `split_cells.csv`, `split_pan_cells.csv`; auto slices, 52 clips,
all exact). t-1 quarters: geomean −1.96% (held-out −2.30%, tuned −1.01%): text_scroll −26.1%, fence_pan −9.5%,
desktop_idle −8.8%, shake −8.8%, parallax3 −7.6%, sprites −6.6%, two_fast_layers −4.0%, checker_dither −3.5%, scroll
−3.1%, mc3 −2.3%, hgame −2.0%, csgo −0.9%, bbb −0.8%, UI form factors −0.5%, sc −0.26%, camera −0.15…−0.25%; worst
+0.004%. Panel quarters on top: −0.29% (held-out −0.36%): shake −4.4%, fence_pan −2.4%, parallax3 −1.9%, rotate
−1.4%, checker_dither −1.1%, zoom −1.0%, sprites −0.9%, csgo −0.2%, sc −0.07%; worst noise +0.001%. In total about
−2.2%. sc gains 0.33% where §51's probe put 0.9–1.2%: the probe assumed 1–2 B per extra vector; ours are 3 B
uncoded, so header entropy coding (task 11, vector prediction) is the next lever for sc.

## 61. Tile-header coding, built (indexed vectors + entropy-coded headers)

The §53 study, built. Why: after the payload and the split tile, headers were 1–4% of camera/game streams and most
of a screen stream, and 60–74% of header bytes were split entries with raw 3-byte vectors.

**Indexed form (LP_VIDX).** Each slice keeps a 16-entry move-to-front list of recent references (vector + reference +
fraction), plus seeds. A tile's vector is a nibble: 1..13 = list index, 14 = near entry 0, 15 = escape (raw). Split
quarters use 0..13 / 14 near (base, ex, ey) / 15 escape. "Near" = same reference, quarter-pel offset ±7 per axis.
The split e1 byte folds into e0 bits 2–3 when it is one of three common patterns (00, 08, 80: 43–85% of split
tiles). The encoder prices index vs raw exactly (`hdr_vcost`). Indexing alone: mc3 −1.40%, parallax3 −1.00%, csgo
−0.57%, sc −0.50%, text_scroll −1.30%.

**Entropy coding (LP_HAC).** Header bytes are coded as nibbles with 66 contexts (kind given previous kind, argument
given kind, repeat, ref, e1, quarter codes, near fields, fraction, dx/dy, IBC, HIST, generic, seed). Counts join the
payload's carried model (LP_DELAY, explicit per-frame tables, key reset), so batch coding and seeking work
unchanged. Per slice: LEB128 length, 4-byte rANS state, 16-bit words; decoding must end exactly on RANS_L at the
stream end. The H length word: bits 0–29 length, bit 30 = HAC, bit 31 = indexed. The encoder falls back to the
plain indexed bytes when the coded form does not fit or is larger.

**Measured** (`tests/bench/results/hdr_build.txt`, 30 frames, vs v10split): mc3 −2.54%, parallax3 −1.80%, csgo −1.11%,
hgame −1.00%, ducks −0.89%, shake −0.87%, sc −0.86%, bbb −0.66%, text_scroll −12.74%. Decoder instructions +0.5…+0.7%,
encoder flat. Rejected: kind context from the tile above (text_scroll +0.44%), pricing near codes in the motion
search (bbb +0.07%), an IBC near code (< 0.01%). Held-out confirmation: §63.

## 62. Decoder memory cap, built

Why: a stream declares its history store (2^8..2^20 tiles × 788 B) and panel (≤ 32 frames). Unchecked, one keyframe
could make a decoder allocate 4.1 GiB at 8K; and every context carried ~70% encoder scratch, multiplied by 13 in batch
decoding. This had to exist before keyframe intervals or seeking, where decoders open streams they did not make.

**Mechanism.** One allocator with a counted total against `lp_config.mem_limit` (default `LP_MEM_DEFAULT` = 1 GiB;
SIZE_MAX = none). Encoder-only buffers are allocated on first encode and not counted; decoder buffers on first decode
and counted. The history store, panel and batch slots are checked before allocation; a keyframe that would pass the
limit is refused (`lp_error` = `LP_E_MEMLIMIT`, decoder state unchanged). Batch calls create only the slots that fit
(fewer than 2 → serial path) and run in chunks of `LP_BATCH_MAX` = 64 frames. The encoder shapes panel and history
(the larger first) so a serial decoder of its stream fits the encoder's own limit. API: `lp_decode_mem(w, h, hist,
panel)` (exact serial count), `lp_frame_info` (key, size, hist, panel, need, from the header alone), `lp_mem_used`,
`lp_error` (LP_OK / LP_E_DATA / LP_E_MEMLIMIT / LP_E_NOMEM).

**Measured** (`tests/bench/results/mem_build.txt`, mc3 1080p): serial decoder 68.7 → 19.6 MiB, batch at 8 threads
892 → 254 MiB, hist 17 + panel 16 263 → 214 MiB, hist 20 + panel 32 1048 → 999 MiB; bytes unchanged. Counted need
(MiB) by resolution:

| | h0 P0 | h0 P16 | h17 P0 | h17 P16 (default) | h20 P32 |
|---|---|---|---|---|---|
| 720p | 9.2 | 51.3 | 107.7 | 149.9 | 881.6 |
| 1080p | 19.6 | 115.2 | 118.2 | 213.8 | 998.9 |
| 4K | 74.8 | 454.5 | 173.8 | 553.5 | 1622.7 |
| 8K | 296.4 | 1815.1 | 396.9 | 1915.6 | 4123.9 |

The count is allocation, not touched pages: the history store is mostly untouched on short clips (720p hist 20 +
panel 32: 881.6 MiB counted, 37 MiB RSS growth), so the cap is conservative by design (a hostile stream can touch
all of it). Whether 1 GiB is the right default at 4K/8K: §63.

## 63. V1 held-out set and the 1080p preset (Dec 2026)

Why: every constant had been chosen on 10 clips at ≤ 1080p; §62 left open whether the 1 GiB default suits large
frames. New data, none of it seen by any tuning: 15 AOM CTC "ECF" 4:4:4 sources (`tests/bench/scripts/make_v1set.sh`:
first 30–60 frames by byte range, 10-bit truncated to the top 8 bits, U,Y,V order as §22), 360p to 4K, tall phone /
tablet screens (2048×2732, 1920×2560), 10-bit camera, HDR (PQ), a game (StarCraft) and CG, plus an 8K 2×2 mosaic.

**Scope decision (V1 ships at ≤ 1080p).** 4K/8K tuning moves to a later version. Measured so far at large sizes: 4K
encodes at ~2.8 s/frame and 8K at ~20 s/frame on one thread; at the defaults the 8K decoder needs 872 MiB, because the
encoder's panel budget (`PAN_BUDGET_MB`, 512 MiB of panel frames, now a compile knob) cuts the panel to 5 frames
before `mem_limit` is reached. So the 1 GiB default does not bind with default settings at any size up to 8K.

**Memory matrix, ≤ 1080p + tall screens** (11 clips, 60 frames, auto slices, 99 cells, all lossless; size vs the
defaults hist 17 / panel 16 / 1 GiB, geomean): panel off +0.885% (starcraft +3.42%, smithy +2.87%, nocturne +1.00%,
carmixed +0.88%, cosmos +0.87%), panel 4 +0.088%, panel 8 +0.021%, panel 32 −0.009%; history off +0.033% (nocturne
+0.17%, appbrowsing +0.12%), history 2^14 +0.008%, 2^20 −0.000%; hist 20 + panel 32 (no limit, ~5× memory) −0.009%.

**Decision.** The default stays a flat 1 GiB with hist 17 / panel 16: nothing larger pays at ≤ 1080p (≤ 0.01%), the
defaults need 150–410 MiB, and a flat limit is simpler for players. At high resolution the lever is panel depth
(4–8 frames hold nearly all the gain), not a larger limit; to be re-measured when 4K/8K are tuned.

**Header coding, held out** (v10split → current, same 11 clips): −1.27% geomean, every clip smaller (nocturne −2.82% …
neon −0.16%). **Presets**: fast1 +0.82% size for ~−33% encode time; fast2 +2.56% (photobrowsing +12.8%), not
recommended; value-map trial never loses (always-on up to +0.014%). **Speed** (one job at a time, 20 frames): 1080p
encode 2.1–3.1 fps at 1 thread and 6.2–7.9 at 4, decode 14–20 and 38–55. **V1 preset**: hist 17, panel 16, vmap 0,
mem_limit 1 GiB, auto slices; fast variant = fast 1.

## 64. High-resolution panel budget (4K / 8K)

Why: §63 showed panel 4–8 holds nearly all the panel's gain at ≤ 1080p; at 4K the default 16 frames cost 398 MiB of
decoder memory. Data (`tests/bench/results/v1/hires_*`, all lossless): 4K camera (4 clips, 30 frames): panel off
+0.010%, P4 / P8 / P16 (budget lifted) 0.000%, history off 0.000%, 2^20 −0.000%. 4K screen (2×2 mosaic of the tall
screen recordings, 60 frames): panel off +0.038%, P4 −0.001%, history off +0.017%. 8K mosaic (10 frames): panel off
+0.053%, P4 +0.001%, P16 (1.9 GiB, budget lifted) −0.000% vs P5.

**Change (encoder only, bitstream unchanged):** `PAN_BUDGET_MB` 512 → 128 with a floor `PAN_MIN` = 4 frames. Panel
depth by size: ≤ 1080p 16 (unchanged), 2048×2732 7, 1920×2560 9, 4K 5, 8K 4. Verified on all 17 V1 clips: bytes
identical except 8K +0.001%; decoder memory 4K 553 → 293 MiB, tall 406 → 262 MiB, 8K 872 → 777 MiB, ≤ 1080p
unchanged. The flat 1 GiB `mem_limit` stays: with this budget no default stream up to 8K approaches it.

**Next high-res lever, encode speed** (`results/v1/hires_profile.txt`): 4K ~2.8 s/frame at 1 thread; 41% of encoder
instructions are exact residual costing of candidates (`chan_cost`), 18% sub-pel interpolation. A calibrated
pre-screen before exact costing is the next experiment.

## 65. Rectangular partitions, probed (LP_RTPROBE; not built)

Prompted by the logos_codec v6.3 branch (rectangular GF partitions beat square ones by 1.4–13.4% on single intra
frames). The inter equivalent here: each inter tile that tries a split is re-searched per shape, each part with its
own t-1 vector, and costed against the encoder's real choice (`results/rect_probe.txt`, 17 clips, 30 frames).

| shape set | real clips (11), geomean | all 17 |
|---|---|---|
| halves 16×8 / 8×16, joint search (already valid bitstream 10: quarters + "same") | −0.14% | −0.37% |
| + off-centre halves (cut at 4 / 12), 2 vectors, new syntax | −0.34% | −2.38% |
| + 4 strips 16×4 / 4×16 | −0.39% | −2.61% |

The gain sits on motion edges off the 8-px grid: fence_pan −16%, parallax3 −10.5%, text_scroll −3.2%, sprites −2.9%,
mc3 −1.4%, csgo −0.65%; camera ≤ 0.16%. Two parts with a movable cut carry nearly all of it; four strips do not earn
their syntax. Estimates are per tile (no neighbour effects), t-1 parts only, header estimated at 3 B per new vector.
If built: one split mode "cut at 4 / 8 / 12, H or V, two sources", searched only where a split is already tried.
Probe code is local only: code enters the repository once a feature is built and passes the hard tests.

## 66. Shape families per content and resolution, probed (LP_SHPROBE; not built)

Hypothesis: a better shape set exists per resolution and content type than square or rectangular splits. Probe: two
t-1 sources per tile, five mask families (cuts, corners, wedges at 8 angles, free 4×4-grid mask, per-pixel oracle),
21 clips in 5 classes from 360p to 4K; dictionaries cross-tested (leave-one-clip-out, tuning ↔ held-out)
(`results/shape_probe.txt`).

| class | oracle ceiling | best signalled shapes (union) | grid4 alone | cuts alone |
|---|---|---|---|---|
| screen (5) | −4.60% | −0.66% | −0.50% | −0.35% |
| game (3) | −2.58% | −0.43% | −0.32% | −0.26% |
| cg (3) | −5.18% | −0.45% | −0.32% | −0.20% |
| camera (6) | −1.61% | −0.11% | −0.07% | −0.05% |
| stress (4) | −9.67% | −7.12% | −5.43% | −4.97% |

- The winning shapes are the same in every class and at every resolution (free 4×4-grid mask first, then cuts);
  only the size of the gain changes with content. Wedges add ≤ 0.1% over cuts.
- Class dictionaries do not generalise better than a global one (K = 8: 57.6% vs 56.5% of the gain kept, leave one
  clip out); a per-stream dictionary keeps 85.7% in-sample. Shape choice should adapt inside the stream.
- Most of the ceiling is mask cost. Candidates: a 4×4-grid mask coded with carried contexts; decoder-derived masks.
- Probe code is local only (same rule as §65). The 4×4-grid family was built as the mask split (§67).

## 67. Mask split (built, v10mask)

A split tile (§60) whose quarter types read SAME | A | B | SAME is a mask split: two sources and a 16-bit mask. The
quarter types A and B are Q_MV (t-1 or panel vector, 3 B) or Q_COLOC (0 B); IBC is not allowed. Two mask bytes follow
the source data (little-endian); bit i is 4×4 block i in raster order and selects A. Quarter 0 can never be SAME in
an ordinary split, so the escape costs no code space. Canonical form: bit 0 = 1, mask ≠ 0xFFFF, A ≠ B, and a zero
t-1 vector is written as Q_COLOC; anything else is rejected, as is a mask split on a keyframe. The mask bytes are
coded with the general header contexts (§61). Decoding fetches both sources (two tile fetches, as a split) and
copies 12-byte block rows; no new buffers.

Encoder: candidates are the quarter sources the split search already found (t-1 and panel), the tile vector, zero,
and the global / left / above tile vectors. Per pair, the mask is the per-block SAD minimum; the two best pairs by
SAD + λ × side bytes are costed exactly (header + residual).

| measure | result |
|---|---|
| 49 clips, 30 frames (245 encodes, all lossless) | real −0.55% (tuning −0.68%, held-out −0.37%), stress −2.33% |
| per class | game −0.69%, screen −0.63%, cg −0.53%, camera −0.34% |
| 60-frame windows, 95% CI | held-out −0.39% [−0.51, −0.27]; tuning −0.71% [−1.08, −0.39]; all 31 windows smaller |
| 1 / 2 / 4 pairs costed | real −0.47 / −0.53 / −0.59% (without neighbour candidates) |
| neighbour candidates | fence_pan −10.7%, parallax3 −4.4%, text_scroll −0.58% more; decode time and memory unchanged |
| encoder instructions | +5.6% mc3, +10.7% sc |

Every real clip is smaller (neon −0.02% … mc3 −1.68%); the worst stress clip is fade at +0.007%. Real gains exceed
the shape probe's per-tile estimates (§66). Hard tests: sanitizers, TSan, thread determinism, mutation fuzz
(`results/mask_split.txt`).

Open: REPEAT runs are not priced in the mask cost; per-row mask contexts (0.4–1 bit per mask); the spare codes with
bit 0 = 0 could carry decoder-derived modes (average of A and B; causal per-pixel switch); IBC sources need
16×16 wait and bounds logic first.


## 68. Native colour layouts (measured; built in P5, see §71)

Uploads are almost always YUV 4:2:0 (all 14 test files; phones, streaming, H.264 / HEVC / AV1). Until now the CLI
asked ffmpeg for rgb24, so LOGOS coded a converted picture: 3 samples per pixel instead of 1.5, plus conversion
rounding. That RGB copy is not lossless relative to the decoded video: 24–73% of the samples change in a
yuv420p → rgb24 → yuv420p round trip. ffmpeg is not the limit (it returns the native planes when asked); the codec's
input (three 8-bit channels per pixel) is.

Measured on the 10 stream test files, 30 frames, current codec, no codec change (`results/native_layout.txt`):

| layout | vs RGB path | vs FFV1 on native 4:2:0 |
|---|---|---|
| U,Y,V 4:4:4, chroma repeated 2×2 (§22 packing) | −26 … −40% | ducks 1.21×, csgo 0.95× |
| exact 4:2:0 packed in a W/2 × 2H frame (Y00,Y01,U / Y10,Y11,V) | −20 … −46% | better than 4:4:4 on ducks, mc3, sc only |
| plane mode, estimated (luma stream + chroma stream at its own size) | **−39 … −59%** | smaller on all 10 (ducks 0.95×, csgo 0.79×) |

The camera gap (PREFLIGHT C3: ducks 1.41× FFV1 on RGB) is mostly the RGB conversion: coded in its own planes,
ducks is smaller than FFV1 on the same frames.

The estimate codes luma and chroma as two streams (vectors searched and sent twice; two constant channels carried in
the luma stream). A plane mode in the codec would share vectors between planes and handle 1.5 samples per pixel,
so it should also be faster than the RGB path; the two-stream stand-in is 30–40% slower to encode.

Plan (APP_ROADMAP P5): `.lgf` records the layout and the source's colour tags; the CLI picks the layout from the
probed pixel format (presort); the player converts YUV to RGB for display only (WebGL shader). 10-bit sources need
more than 8 bits per sample: today they are cut to 8 bits on the way to rgb24. Built: §71 (the built plane mode is
within −1.3 … +2.5% of the estimate above on all 10 files).

## 69. 10-bit sources: the extra bits as a contextual 2-bit state (measured; not built)

Design principle: code bits as states in 2^n-sized alphabets, by context, wherever bits are redundant (the width
symbols are already 16-symbol states with contexts; the bits beyond 8 get the same treatment). A 10-bit sample splits into the top 8 bits, coded as today, and a low pair coded as a 4-symbol (2^2)
state by context, instead of raw or truncated. Today the CLI cuts 10-bit sources to 8 bits (not lossless), and
the V1 set's 10-bit clips were benchmarked on their top 8 bits.

Measured on 8 AOM CTC 10-bit 4:4:4 clips, all 10 bits kept (`results/tenbit_lsb.txt`):

| content | low-pair cost, bits per sample | LOGOS 10-bit (projected) / FFV1 10-bit |
|---|---|---|
| 8-bit content in a 10-bit file (carmixed: every low pair 00) | raw 2.00 → context 0.00 | 1.81× raw → **0.94×** |
| dark, smooth gradients (nocturne, neon) | raw 1.92–1.95 → context 1.36–1.37 (−29…−30%) | 0.90×, 1.11× |
| camera and film grain (5 clips) | 1.79–2.00 whatever the context | 0.63–1.09× |

- Best single context: the relative state, the offset of a 10-bit prediction inside the cell the top 8 bits already
  fix (8 bins). Adding left / above or the previous frame takes nocturne from 1.52 to 1.37–1.40.
- Grouping the three channels' pairs into one 64-symbol state is weaker than spatial context on every clip.
- Splitting at 8 bits costs nothing against a single 10-bit residual (±0.1 bit per sample).
- Where the low bits are sensor noise, no context recovers them; the context coder must still never pay more than raw.

Design for P5c: a low-pair plane per channel coded after the top 8 bits of each tile, rANS over 4 symbols with
contexts = relative-state bin × previous-frame pair (64 contexts); the decoder has the top 8 bits and the 10-bit
reference when it reads the pair. 12-bit (ProRes, cinema) is the same with two pairs. Revised by §70: the pair
stays one 4-symbol state (not 2 bits, not complement-collapsed), the statistics adapt per 64×64 block, and a raw
escape per block is needed (on grain the adaptive cost exceeds 2 bits). The base layer is exactly the top 8 bits,
as `--depth8` now stores (§71).

## 70. Complement-collapsed states: 8 neighbour patterns → 6 (measured; rejected)

Question: when a low bit is coded with its 3 neighbours (left, above, above-left) as context, are a pattern and its
complement the same state? Collapsing 000 = 111 and 010 = 101 (the bit coded as "same as / different from the
pattern") turns the 8 patterns into 6; collapsing every complement pair gives 4. Fewer contexts learn faster, and
the collapse is free if bit statistics are symmetric under inversion. (The 6 states are a quotient of the 8 patterns
under complement, not a field: there is no GF(6), 6 not being a prime power.)

Measured on the 8 AOM 10-bit clips of §69 (`results/gf8_collapse.jsonl`), bits per low pair (2 bits raw), each low
bit coded by context (b1 first, b0 also sees b1), adaptive cost including learning:

| context | nocturne | neon | cosmos | meridianshore | grain clips (sparks, smithy, crowdrun) |
|---|---|---|---|---|---|
| 8 patterns | 1.579 | 1.605 | 1.947 | 1.991 | 2.000 |
| 6 states (000=111, 010=101) | 1.638 (+3.7%) | 1.641 (+2.2%) | 1.949 | 1.991 | 2.000 |
| 4 states (every complement) | 1.641 | 1.642 | 1.950 | 1.991 | 2.000 |
| 8 patterns + relative state (§69) | 1.385 | 1.328 | 1.823 | 1.838 | 1.958–1.998 |
| 6 states + relative state | 1.408 (+1.7%) | 1.383 (+4.1%) | 1.843 | 1.881 (+2.4%) | 1.976–1.999 |
| **pair as one 4-symbol state, relative state, per-64×64 statistics** | **1.365** | **1.288** | 1.813 | 1.846 | 1.964–2.014 |

- The collapse loses 1–4% on every structured clip and gains at most 0.2% on noise: low-bit statistics are not
  symmetric under inversion (the relative state already says which way the sample leans inside its 8-bit cell, and
  that direction is what complement folding throws away).
- The 2^2 pair as a single state beats two binary decisions with any neighbour context. Local (64×64) statistics help
  on gradients (neon 1.395 → 1.288) and hurt on grain (+0.01–0.08 bits of learning cost).
- On grain every adaptive form costs more than raw 2.00: P5c needs a raw escape (one flag per block).

Kept for P5c: 4-symbol pair, relative-state context, per-block adaptation, raw escape. Collapsed contexts: not used.

## 71. P5: native layouts built (`.lgf` v2, presort, player colour)

**Format** (`include/lgf.h`). Header version 2 adds, in bytes 48–56 of the 64-byte header: layout (0 RGB, 1 YUV 4:4:4,
2 planar, 3 gray), chroma shifts csx / csy, the source's H.273 colour codes (matrix, primaries, transfer; 2 =
unknown), range (0 limited, 1 full, 2 unknown), chroma siting (H.273 + 1; 0 unknown) and depth. Flags: bit 1 =
samples truncated to 8 bits, bit 2 = converted from another pixel format (both: not lossless relative to the
source). Version 1 files read as RGB with unknown colour; newer versions are refused. Planar frame record:
`u32 luma_len | luma frame | chroma frame`. The codec itself is unchanged (three 8-bit channels per pixel):

- planar: luma coded as (128, Y, 128) at W × H, chroma as (U, V, 128) at the subsampled size (4:2:0, 4:2:2, 4:4:0,
  4:1:1); YUV 4:4:4 as (U, Y, V); gray as (128, Y, 128). A constant channel costs almost nothing (c_const: 8.7 KB for
  30 frames at 1080p).
- Rejected: packing luma as three horizontal or vertical bands across the channels (1/3 the pixels per frame). It is
  faster (encode −41%) but larger on all 10 files: +0.3 … +115% (scroll: the bands break vertical motion). Totals,
  10 files × 30 frames: RGB 95.8 MB, planar 50.9 MB (0.53×), luma bands 61.8 MB (`results/luma_bands.jsonl`).
- Cost of the constant channels: planar encode is +32% against the RGB path (21.8 s vs 16.4 s in total), decode +6%
  (2.48 s vs 2.33 s). Follow-up (PREFLIGHT C12): skip the search and residuals of constant channels in the encoder;
  no bitstream change.

**Presort** (`tools/lgf.c`). The CLI probes the source's pixel format and asks ffmpeg for that format, not rgb24:
yuv420p / nv12 / nv21 → planar 4:2:0; yuv422p / nv16 / yuyv422 / uyvy422 → 4:2:2; yuv440p, yuv411p → planar; yuv444p /
nv24 → 4:4:4; gray → gray; 8-bit RGB → RGB; yuvj* → the same with full range. Alpha formats are stored without alpha
(flagged); formats with no layout (yuv410p, pal8, rgb565…) go to RGB (flagged). More than 8 bits: refused (exit 3)
unless `--depth8`. `--layout rgb` forces the old path. `lgf probe` prints the plan for every option (the test window
uses it, so the rules have one copy).

- `--depth8` stores exactly the top 8 bits. ffmpeg's own 10 → 8 conversion dithers: 37% of samples differ from
  `x >> 2` on cosmos, crowdrun and meridianshore. The CLI therefore reads 16-bit samples (9…16 → 16 bits is bit
  replication, so the high byte is exactly the top 8 bits: checked on 4:4:4, 4:2:0, 4:2:2 and gray at 10 and 12
  bits) and keeps the high byte. Deterministic, and the base layer of P5c.
- Export (`lgf decode … out.mkv`) carries the colour tags; full range goes to ffmpeg as the plain format plus a
  range tag (the yuvj names make FFV1 convert to limited range).

**Results** (`results/planar_bench.jsonl`): `lgf encode`, 30 frames, the 10 stream files, every file verified
identical to ffmpeg's native decode:

| file | stored | vs RGB path | vs FFV1, native 4:2:0 | vs §68 estimate |
|---|---|---|---|---|
| bbb | yuv420p | 0.518× | 0.113× | 1.006 |
| clip | yuv420p | 0.602× | 0.057× | 1.025 |
| csgo | yuv420p | 0.614× | 0.787× | 1.001 |
| ducks | yuv420p | 0.473× | **0.954×** | 0.999 |
| hgame | yuv420p | 0.574× | 0.089× | 1.009 |
| hui | yuv420p | 0.624× | 0.036× | 1.018 |
| mc3 | yuv420p | 0.408× | 0.165× | 0.987 |
| pan | yuv420p | 0.593× | 0.162× | 1.013 |
| sc | yuv420p | 0.425× | 0.448× | 1.001 |
| scroll | yuv420p | 0.594× | 0.067× | 1.021 |

The camera gap closes: ducks was 1.41× FFV1 on RGB (PREFLIGHT C3) and is 0.95× in its own format. In the test window
(x264 at -qp 0 on the same samples): ducks 12.3 MB vs FFV1 13.1 MB and x264 12.6 MB. RGB sources keep the old gap
(an RGB crop of ducks: 1.46× FFV1; FFV1's RCT on chroma upsampled from 4:2:0).

**Player colour** (`web/static/player.html`). The decoder returns the picture in its stored format; WebGL uploads Y,
U, V as textures and converts in the shader (highp): the file's matrix and range, chroma interpolated bilinearly at
the file's siting (four nearest fetches, clamped at the edges). Defaults when untagged: BT.709 from 720 lines, else
BT.601; limited range (gray: full, as ffmpeg and real gray sources); left siting (H.264 / HEVC). No HDR tone mapping
or gamut conversion: the player says so. The 2D-canvas fallback converts in WebAssembly with nearest chroma.

Colour check (`results/player_colour.txt`): canvas pixels read back from headless Chromium (SwiftShader), 9 files, all
layouts, 4:2:0 left and centre siting, BT.601 / 709 / 2020, limited and full range:

- WebGL against zimg (zscale, bilinear, explicit matrix, range and siting; an independent implementation): max
  difference 1 level, 100% of pixels within 1, on every file; 4:2:2, 4:4:0, 4:1:1, 4:4:4: identical.
- 2D fallback against the same math with nearest chroma: max 1 level (≥ 99.95% identical).
- ffmpeg's swscale is not a usable reference here: it ignores the siting options on this path (results unchanged
  when they are set) and differs from both zimg and the player by up to 170 levels at chroma edges.

**Threads.** Planar files use two codec contexts (luma, chroma), each with its own slice-thread pool. In WebAssembly
only a preallocated set of threads starts at once; a thread created beyond it starts only after the creating worker
yields to its event loop. The pool waited for every created thread at each frame, so the second pool deadlocked on
its first frame (seen in the browser at 4 threads, depending on timing). Fix in `src/logos_pack.c`: a pool run waits
only for threads that have started; a run with none started works alone. No output change; checked under TSan.

**App.** The test window shows the source's pixel format, bit depth and colour tags, and what LOGOS will store (from
`lgf probe`) with its lossless status, and has a layout option (native / RGB) and, for > 8-bit sources, the 8-bit
option. FFV1 and x264 comparisons encode exactly the samples LOGOS stored (decoded from the `.lgf`, native pixel
format; libx264 for YUV, libx264rgb for RGB; x264 cannot store 4:1:1 or 4:4:0 and the page says so). Ratios are shown
against raw in the stored format and against raw RGB.

## 72. Low pair by section: correlation first, activity second (measured; P5c design)

Question (P5c caveat): code the low pair by section only if it correlates across sections; if it does not, test the
variance and see whether weight can still be lost. Sections are 64×64 blocks per channel; the activity of a section is
the mean |top-8 MED residual| in it, which the decoder has before it reads the low bits (8 classes). Adaptive cost
with learning, bits per sample (raw 2.00), 8 AOM 10-bit clips, 10 frames (4K: 3) (`results/lowpair_sections.jsonl`,
`scripts/lowpair_sections.py`):

| clip | per section, fresh | seeded from the same section, previous frame | seeded from the left section (32 samples) | activity class × relative state, shared | + previous-frame pair | two modes (best of cols 3, 6) | r(activity, section cost) |
|---|---|---|---|---|---|---|---|
| carmixed | 0.014 | 0.003 | 0.006 | 0.000 | 0.000 | **0.000** | 0.61 |
| nocturne | 1.365 | 1.351 | 1.361 | 1.406 | 1.370 | **1.351** | 0.79 |
| neon | 1.288 | 1.286 | 1.280 | 1.349 | 1.320 | **1.286** | 0.70 |
| cosmos | 1.813 | 1.799 | 1.802 | 1.822 | 1.820 | **1.799** | 0.66 |
| meridianshore | 1.846 | 1.835 | 1.834 | 1.833 | 1.833 | **1.833** | 0.86 |
| sparkselevator | 1.964 | 1.948 | 1.952 | 1.947 | 1.949 | **1.948** | 0.65 |
| smithy | 1.984 | 1.970 | 1.973 | 1.970 | 1.909 | **1.909** | 0.53 |
| crowdrun | 2.014 | 2.005 | 2.003 | 1.998 | 1.998 | **1.998** | 0.24 |

- **Sections correlate, weakly.** Seeding a section from its neighbour beats a fresh start on all 8 clips, by 0.5–1.0%
  (carmixed: 0.014 → 0.003). The temporal neighbour (the same section in the previous frame) is the better seed on 5 clips. A full-trust seed
  from the left section is worse than fresh on gradients (nocturne 1.400): neighbouring sections are similar, not
  equal, so the seed has to be damped.
- **Activity explains the rest.** Section cost tracks activity (r = 0.53–0.86; crowdrun 0.24, all noise). Flat
  sections are cheap even inside grain clips, and active sections are at raw:

| clip | class 0 | 1 | 2 | 3 | 4 | 5 |
|---|---|---|---|---|---|---|
| nocturne | 0.84 | 1.81 | 1.90 | 1.90 | 1.99 | — |
| neon | 0.94 | 1.82 | 1.93 | 1.97 | 1.99 | 2.00 |
| cosmos | 1.23 | 1.80 | 1.92 | 1.97 | 1.98 | 1.99 |
| meridianshore | 1.61 | 1.94 | 2.00 | 2.01 | 2.01 | 2.02 |
| sparkselevator | 1.79 | 1.95 | 2.00 | 2.01 | 2.02 | 2.02 |
| smithy | 1.73 | 1.93 | 1.99 | 2.01 | 2.01 | 2.02 |
| crowdrun | — | — | 2.01 | 2.01 | 2.02 | 2.02 |

- **Weight is lost without correlation.** Activity as context takes sparkselevator to 1.947 and smithy to 1.909
  (−2.7%, −4.6% vs raw), where section-local forms stay at 1.95–1.98. Crowdrun (pure grain) stays at 1.998: the
  shared activity model never pays more than raw, while the per-section forms pay 2.003–2.014 (learning cost). The
  activity classes decide the raw escape without a flag.
- The section question is second order. The large lever stays the relative state (§69: −30% on gradients), which
  works per sample whatever the sections do.

P5c design (replaces §69/§70): two modes per frame and channel, chosen by the encoder (1 bit): (a) relative state ×
4-symbol pair, adapted per section and seeded from the same section of the previous frame; (b) activity class ×
relative state × previous-frame pair, shared over the frame. Activity classes whose model is at raw are sent raw.
Within 0.6% of the best single form on every clip; never above raw.

**Activity as a hash instead of a prediction** (`results/lowpair_hash.jsonl`, `scripts/lowpair_hash.py`):

- Identity (hash a tile's top 8 bits; on a match, copy the stored low pair): matches exist only where the top 8 bits
  repeat exactly. That means dark flat areas (nocturne, neon: 15–26% of 8×8 / 16×16 tiles; low pair then equal in
  40–90%) and 8-bit content (carmixed, already 0 bits). On cosmos and every grain clip there are 0–6% matches and the
  low pair never matches. As a skip-linked copy (top-8 tile unchanged from the previous frame, which the decoder
  knows from the skip map, plus one flag "low pair unchanged"): neon −2.9%, nocturne −0.9%, cosmos 0 (static
  estimate against the same per-frame model).
- Key (activity quantized into 8 / 32 / 128 buckets as context): finer buckets help on gradients (neon 1.352 →
  1.296, nocturne 1.409 → 1.372) but stay behind the per-section mode (a) (1.286, 1.351) and change nothing on grain
  (±0.003). Mode (b) can take 32 buckets; more is noise.

Kept for P5c: the skip-linked copy flag on top of the two modes (cheap: one flag per unchanged tile, decoder-known
trigger). A content-addressed store for low pairs: not worth it (identity only finds what the skip map already finds).

**Coarse buckets + position within the bucket** (`results/lowpair_bucket_pos.jsonl`, `results/lowpair_cold.jsonl`,
`scripts/lowpair_bucket_pos.py`, `scripts/lowpair_cold.py`). Key = activity bucket (3 bits) + position inside it
(3 bits), activity per 16×16 tile. Warm: models carried across frames (learned from previous frames). Cold: reset every
frame, as at a keyframe, learned band by band. Fine model's prior = its coarse bucket (64 pseudo-samples).

| clip | warm: 8 buckets | 128 buckets | 8 × 8 positions | 8 interpolated | cold: 8 buckets | 64 buckets | 8 × 8, coarse prior |
|---|---|---|---|---|---|---|---|
| carmixed | 0.000 | 0.000 | 0.000 | 0.000 | 0.033 | 0.053 | **0.033** |
| nocturne | 1.400 | 1.341 | 1.342 | 1.388 | 1.428 | 1.387 | **1.379** |
| neon | 1.370 | 1.274 | 1.277 | 1.351 | 1.356 | 1.272 | **1.271** |
| cosmos | 1.810 | 1.798 | 1.798 | 1.807 | 1.819 | 1.810 | **1.808** |
| meridianshore | 1.833 | 1.828 | 1.828 | 1.832 | 1.834 | 1.829 | **1.829** |
| sparkselevator | 1.946 | 1.942 | 1.942 | 1.946 | 1.948 | 1.946 | **1.945** |
| smithy | 1.967 | 1.964 | 1.964 | 1.967 | 1.968 | 1.966 | **1.965** |
| crowdrun | 1.998 | 1.998 | 1.998 | 1.998 | 1.998 | 1.998 | **1.998** |

- The position key carries the gain: 8 × 8 matches 128 plain buckets within 0.003 warm, and beats 8 buckets by up to
  6% (neon 1.356 → 1.271 cold). 16×16 tiles beat 64×64 sections on gradients (neon 1.277 vs 1.315 warm).
- The coarse prior is what the split adds over a flat 64-level key: at a cold start it is never worse and recovers
  sparse buckets (nocturne −0.6%, carmixed 0.053 → 0.033). With warm models it changes nothing.
- Interpolating between neighbouring bucket models instead of keying the position recovers little (neon 1.351 vs
  1.277): the relation between activity and the low pair is not linear between bucket centres.

P5c mode (b) uses this key: 8 activity buckets × 8 positions (16×16 tiles) × relative state, fine models backed by
their bucket (deterministic switch, below), carried across frames and reset at keyframes.

**Rule: no weighting.** Tables are selected by enumeration; their entries are integers derived deterministically
(copied, renormalised by integer halving). No probability mixing, interpolation or weighted blends anywhere in the
low-pair coder. The coarse prior above is a blend, so it is replaced (cold start, same setup;
`results/lowpair_deterministic.jsonl`, `scripts/lowpair_deterministic.py`):

| clip | 64 plain | copy coarse entry on first use | copy, halved to ≤ 64 | coarse until 16 samples | coarse until 64 samples | blended (reference) |
|---|---|---|---|---|---|---|
| carmixed | 0.053 | 0.034 | 0.034 | 0.034 | **0.034** | 0.033 |
| nocturne | 1.387 | 1.384 | 1.383 | 1.384 | **1.382** | 1.379 |
| neon | 1.272 | 1.283 | 1.272 | 1.272 | **1.272** | 1.271 |
| cosmos | 1.810 | 1.810 | 1.809 | 1.809 | **1.809** | 1.808 |
| meridianshore | 1.829 | 1.829 | 1.829 | 1.829 | **1.829** | 1.829 |
| sparkselevator | 1.946 | 1.945 | 1.945 | 1.945 | **1.945** | 1.945 |
| smithy | 1.966 | 1.967 | 1.966 | 1.966 | **1.965** | 1.965 |
| crowdrun | 1.998 | 1.998 | 1.998 | 1.998 | **1.998** | 1.998 |

- Switching from the coarse entry to the fine entry once the fine one holds 64 samples is within 0.003 of the blend
  on every clip and never worse than 64 plain tables (carmixed 0.053 → 0.034). Copy plus halving is equal; a plain
  copy is too sticky (neon 1.283).
- Chosen: **switch at 64 samples** (one compare per lookup; coarse and fine counts both updated).
- Mode (a) seeds a section with a full copy of the previous frame's section table (already deterministic); the
  32-sample scaled seed measured earlier is dropped.

**Nested pair: two binary entry points instead of one 4-symbol state** (`results/lowpair_binary.jsonl`,
`scripts/lowpair_binary.py`). Key = 64 activity bins × relative state; the high bit b1 is coded by (key), the low bit
b0 by (key, b1). Bits per pair:

| clip | cold: 4-symbol | binary | b0 by relative state only | b0 raw | warm: 4-symbol | binary | b0 cost (cold) |
|---|---|---|---|---|---|---|---|
| carmixed | 0.053 | 0.053 | 0.041 | 1.027 | 0.005 | 0.005 | 0.03 |
| nocturne | 1.387 | 1.387 | 1.431 | 1.636 | 1.348 | 1.348 | 0.75 |
| neon | 1.272 | 1.272 | 1.336 | 1.581 | 1.264 | 1.264 | 0.69 |
| cosmos | 1.810 | 1.810 | 1.829 | 1.880 | 1.800 | 1.800 | 0.93 |
| meridianshore | 1.830 | 1.830 | 1.833 | 1.874 | 1.828 | 1.828 | 0.96 |
| sparkselevator | 1.946 | 1.946 | 1.948 | 1.957 | 1.943 | 1.943 | 0.99 |
| smithy | 1.966 | 1.966 | 1.969 | 1.973 | 1.964 | 1.964 | 0.99 |
| crowdrun | 1.998 | 1.998 | 1.998 | 1.998 | 1.998 | 1.998 | 1.00 |

- The binary split is the same model written as a chain (p(b1) · p(b0 | b1)): equal to 4 decimals on every clip, warm
  and cold. No compression gain and no loss.
- The low bit carries real structure on gradients (b0 at 0.69–0.75 bits on neon and nocturne): a coarser key for b0
  costs up to 5%, raw b0 up to 24%, and a per-frame raw gate for b0 never fires. Both bits keep the full key
  (carmixed, 8-bit content, is the one clip where the coarser b0 key wins: 0.053 → 0.041 cold, 0.005 → 0.004 warm).
- The choice is decode speed only: one 4-symbol rANS step against two binary steps. To be timed in the P5c build.

**Nested keys: a prefix tree over the key bits** (`results/lowpair_tree.jsonl`, `results/lowpair_flat_prev.jsonl`,
`scripts/lowpair_tree.py`, `scripts/lowpair_flat_prev.py`). Level d holds the key's top d bits; a sample is coded
with the deepest node on its path holding ≥ N samples (a count compare per level: enumeration, no weighting); every
node on the path is updated. Two trees: activity only (8 levels), and activity interleaved with the previous-frame
pair (a1 p1 a2 p2 a3 a4 a5 a6; Morton order). N = 64 / 256 / 1024; 256 is best. The fair reference is a flat key
with the same information: 64 activity bins × previous pair, coarse (8 bins × previous pair) until the entry holds
64 samples. Bits per pair, relative state in every table:

| clip | cold: 8 × 8 (no previous pair) | activity tree | 8 bins × previous pair | flat 64 × previous pair | Morton tree | warm: flat 64 × previous pair | Morton tree |
|---|---|---|---|---|---|---|---|
| carmixed | 0.034 | 0.031 | 0.033 | 0.034 | **0.030** | 0.003 | 0.003 |
| nocturne | 1.382 | 1.382 | 1.391 | 1.367 | **1.365** | 1.334 | **1.332** |
| neon | 1.272 | 1.269 | 1.324 | **1.265** | **1.265** | 1.258 | **1.257** |
| cosmos | 1.809 | 1.810 | 1.818 | 1.810 | 1.809 | 1.799 | 1.799 |
| meridianshore | 1.829 | 1.829 | 1.834 | 1.830 | 1.830 | 1.829 | 1.829 |
| sparkselevator | 1.945 | 1.946 | 1.949 | 1.948 | 1.946 | 1.943 | 1.943 |
| smithy | 1.965 | 1.966 | 1.906 | 1.905 | **1.904** | 1.911 | 1.911 |
| crowdrun | 1.998 | 1.998 | 1.998 | 1.998 | 1.998 | 1.998 | 1.998 |

- A deeper activity key alone gains nothing: the activity tree equals 8 × 8 within 0.003 (carmixed aside).
- The gain is the previous-frame pair, not the nesting: smithy −3.1%, nocturne −1.1%, neon −0.5% over 8 × 8, the
  same with a flat key or the Morton tree (within 0.2%; carmixed 0.034 → 0.030, a 0.004-bit difference). Smithy
  needs only the previous pair (8 bins are enough); neon needs the fine activity bins (8 bins × previous pair: 1.324).
- Decode cost decides: the tree updates 9 nodes per sample, the flat key 2 tables. Chosen: **flat 64 activity bins ×
  previous pair × relative state, coarse 8 bins × previous pair until the fine entry holds 64** (8,192 + 1,024
  counts per channel).

**One mode is enough** (`results/lowpair_modes.jsonl`, `scripts/lowpair_modes.py`). Same harness; mode (a) = per
64×64 section, relative state × pair, table carried from the same section of the previous frame (warm) or fresh
(cold); mode (b) = the flat key above; "best" = better of the two per frame and channel, +1 bit:

| clip | warm: (a) | (b) | best | cold: (a) | (b) | best |
|---|---|---|---|---|---|---|
| carmixed | 0.051 | 0.003 | 0.003 | 0.508 | 0.034 | 0.034 |
| nocturne | 1.367 | 1.334 | 1.333 | 1.534 | 1.367 | 1.367 |
| neon | 1.320 | 1.258 | 1.258 | 1.475 | 1.265 | 1.265 |
| cosmos | 1.806 | 1.799 | 1.798 | 1.867 | 1.810 | 1.810 |
| meridianshore | 1.847 | 1.829 | 1.828 | 1.880 | 1.830 | 1.830 |
| sparkselevator | 1.947 | 1.943 | 1.943 | 1.967 | 1.948 | 1.948 |
| smithy | 1.969 | 1.911 | 1.911 | 1.984 | 1.905 | 1.905 |
| crowdrun | 2.002 | 1.998 | 1.998 | 2.006 | 1.998 | 1.998 |

- With the previous pair and 64 bins in its key, mode (b) beats or ties mode (a) on every clip, warm and cold. Choosing per
  frame saves at most 0.001 bits. Mode (a) won earlier only against the 8-class key. Mode (a) and the mode bit are
  dropped.

**P5c design (final, replaces the two-mode design above).** Per channel, one shared table set: 64 activity bins (16×16
tiles, activity = log2(1 + mean |top-8 MED residual|), decoder-visible) × previous-frame co-located pair (4) ×
relative state (8) → 4-symbol pair. Coarse table 8 bins × previous pair × relative state, used until the fine entry
holds 64 samples. Both are updated, carried across frames and reset at keyframes. Count entries are integers,
renormalised by halving, with no weighting. On top: the skip-linked "low pair unchanged" flag for tiles whose top 8 bits are
unchanged. Entry point (one 4-symbol step or two binary steps) is chosen by decode timing in the build. Projected
bits per pair (warm): nocturne 1.33, neon 1.26, cosmos 1.80, smithy 1.91, grain clips 1.94–2.00, never above raw.

## 73. P5c: 10-bit sources stored losslessly (built)

10-bit YUV and gray sources (yuv420p10, p010, yuv422p10, v210, yuv440p10, yuv444p10, gray10, ...) are now stored at 10
bits, losslessly, without `--depth8`. Other depths above 8 bits (12-bit, 10-bit RGB) and 10-bit 4:1:1 are still refused
unless `--depth8`. Code: `src/lowpair.c`, `include/lowpair.h`, `src/lgf.c`, `tools/lgf.c`.

**Format.**
- `.lgf` version 3 is written only for 10-bit files, with header byte 56 = 10. 8-bit files stay version 2, so existing
  readers keep working.
- Pictures are exchanged as ffmpeg's 10-bit planar formats (16-bit little-endian samples).
- Frame record: `u32 base length | base | u8 flags (bit 0 key) | one low-pair record per plane`. The base is exactly
  the 8-bit record of the top 8 bits (the `--depth8` file).
- Plane record: `u8 mode (0 coded, 1 raw, +4 tile flags) | u32 bytes | payload`.

**Low-pair coder (the §72 final design, integers only).**
- One 4-symbol state per sample, with an adaptive range coder: 32-bit range, carry propagation.
- Table chosen by enumeration:
  - fine table: 64 activity bins (16×16 tiles, from the top-8 MED residual) × previous-frame pair × relative state;
  - coarse table: 8 bins × previous pair × relative state, used until the fine entry holds 64 samples.
- Entries start at 1 and gain +2 per symbol in both tables. When a total passes 4096, every entry is halved:
  (e + 1) >> 1.
- Tables carry across frames and reset on keyframes.
- `range / total` is computed as `(range × ⌊2^32 / total⌋) >> 32`. The reciprocal table is per coder instance.
- Skip-linked copy: tiles whose top 8 bits equal the previous frame's carry a "low pair unchanged" flag. The encoder
  codes such a plane both with and without flags and keeps the smaller.
- A plane that would code above 2 bits per pair is sent raw and leaves the tables unchanged.
- Planes are coded in parallel. Plane jobs are claimed, never waited on unstarted, so WASM threads that start late
  cannot deadlock.
- The output is identical with any thread count, gcc or clang.

**Halving limit**, bits per pair (`results/lowpair_limit.jsonl`, `scripts/lowpair_limit.sh`):

| clip | 1024 | **4096** | 8192 | 32768 | 65000 |
|---|---|---|---|---|---|
| nocturne | 1.3251 | **1.3255** | 1.3260 | 1.3268 | 1.3271 |
| neon | 1.2471 | **1.2478** | 1.2486 | 1.2498 | 1.2502 |
| cosmos | 1.7969 | **1.7975** | 1.7977 | 1.7980 | 1.7981 |
| sparkselevator | 1.9455 | **1.9435** | 1.9433 | 1.9432 | 1.9433 |
| smithy | 1.9028 | **1.9041** | 1.9060 | 1.9097 | 1.9109 |
| meridianshore | 1.8304 | **1.8284** | 1.8281 | 1.8282 | 1.8284 |
| crowdrun | 2.0000 | **1.9985** | 1.9982 | 1.9981 | 1.9982 |

Gradients and smithy prefer faster adaptation; grain prefers slower. 4096 is within 0.1% of the best on every clip.

**Measured** (`results/p5c_bench.jsonl`, `scripts/p5c_bench.py`):
- 8 AOM CTC 10-bit clips, as delivered (4:4:4) and converted to 4:2:0. 10 frames (4K: 3).
- Every file was verified identical to its source.
- FFV1 level 3 and x264 `-qp 0 -preset medium` were run on the same samples.
- Decode speed is from `lgf verify` (4 threads); the top-8 column is the `--depth8` file.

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

- **Compression, total bytes:** 4:4:4 is **0.943× FFV1** and **0.903× x264**; 4:2:0 is **0.926× FFV1** and
  **0.928× x264**. Per clip: 0.63–1.08× FFV1 and 0.61–1.05× x264. The §69 projection was 0.63–1.11× FFV1.
- **Low pair against the §72 projection** (4:4:4, warm): equal or better on every clip.

  | clip | built | projected |
  |---|---|---|
  | nocturne | 1.325 | 1.334 |
  | neon | 1.248 | 1.258 |
  | smithy | 1.904 | 1.911 |
  | cosmos | 1.798 | 1.799 |
  | meridianshore | 1.828 | 1.829 |
  | sparkselevator | 1.944 | 1.943 |
  | crowdrun | 1.998 | 1.998 |
  | carmixed | 0.001 | 0.003 |

  The build adapts per sample; the probe learned band by band. Grain stays at or below 2.00 bits per pair.
- **4:2:0 chroma:** ffmpeg's downsampling averages samples, which creates real low bits even in carmixed (0.46 bits
  per pair). The low pair costs more on 4:2:0 chroma than on 4:4:4 (neon 1.48 vs 1.25).
- **Encode:** 8–36% more time than the top 8 bits alone (neon 0.25 vs 0.19 s per frame; 4K 1.6 vs 1.5 s).
- **Decode is the open cost:** 0.35–0.45× the speed of the top 8 bits (neon 1080p 4:4:4: 13.0 vs 33.2 fps; 4:2:0:
  14.1 vs 36.3).
  - The low pair costs about 17–19 ns per sample on one thread here, against about 12 ns per sample for the whole
    8-bit layer.
  - Ablation per sample: fixed per-frame work (activity, tile compare, copies) 2 ns, loop 1 ns, contexts and table
    updates 6 ns, range decoding 10 ns.
  - Tried and rejected, with no speed gain, output unchanged or within 0.01%:
    - four interleaved row coders on a diagonal;
    - table updates delayed by 8 samples;
    - one 64-bit word per table (kept: it is simpler);
    - conditional-move symbol selection (slower).
  - The reciprocal instead of a division gave about 10%.
  - The adaptive coder is serial per plane: one division-free multiply chain per sample, with table reads that depend
    on the last update.

**Checks.**
- Unit tests cover every 10-bit layout at odd sizes: keyframes and seeking, static and low-pair-only regions,
  identical bytes at 1 and 4 threads, samples above 1023 refused, damaged and cut records, and version rules.
- ASan+UBSan damage fuzz includes mutations of the low-pair section alone. TSan covers threaded encode and decode.
  Results in PREFLIGHT C6.
- The browser decoder (WASM, one thread) matches the CLI on 4:2:0, 4:2:2, 4:4:0, 4:4:4, gray and p010 files: the
  player shows 10-bit samples rounded to 8, min(255, (v + 2) >> 2).
- Test-window end to end: 10-bit 4:4:4, 4:2:0 and 4:4:0 sources are lossless, verified and played (threaded decoder);
  10-bit RGB is refused without the 8-bit option; 0 page errors.

**Next (decode speed, PREFLIGHT C13):**
- (a) Pipeline the low pair of frame t with the base layer of frame t+1, which are independent: throughput up to the
  slower of the two.
- (b) Per-frame static tables from the carried counts with interleaved rANS, like the 8-bit layer. This loses
  within-frame adaptation; measure first (§72: cold vs warm 1–3% on gradients).
- (c) Slices within a plane, each starting from the frame's tables. This changes the model; measure first.

## 74. 10-bit decode speed: overlap, chunks and scene tables (measured, not built)

PREFLIGHT C13: 10-bit files decode at 0.35–0.45× the speed of their top 8 bits (§73). The low pair of one 1080p plane is
about 40 ms of serial work per frame. Three ideas were measured: overlap frames, chunk frames, and freeze the tables
per scene ("a scene holds its low-bit statistics; update on a scene change"). Data: `results/lowpair_overlap.jsonl`,
`results/lowpair_chunk.jsonl`, `results/lowpair_static_dec.jsonl`, `results/lowpair_fast_dec.jsonl`. Scripts:
`scripts/lowpair_overlap.{sh,c}`, `scripts/lowpair_chunk.c`, `scripts/lowpair_static_dec.c`,
`scripts/lowpair_fast_dec.c`.

**Reasoning check.** The low bits themselves rarely repeat across frames: grain is about 2.0 bits per pair, close to
noise. Where they do repeat (static areas), the skip-linked "low pair unchanged" flag already takes them (carmixed:
0.001 bits per pair). What holds within a scene is their statistics. So chunking can buy speed, not size, except at
scene cuts (below).

**1. Overlap (no format change).** The base layer of frame t+1 and the low pair of frame t share no data. A 2-stage
pipeline (base on its own thread, low pair in frame order) was measured against serial decode. Output was identical in
every run.

| file | serial fps (4 threads) | base / low ms per frame | pipelined fps | speedup (4 threads) | speedup (1 thread per stage) |
|---|---|---|---|---|---|
| neon 1080p 4:4:4 | 12.0 | 27.9 / 41.6 | 15.6 | 1.30 | 1.43 |
| neon 1080p 4:2:0 | 13.8 | 26.9 / 38.6 | 20.3 | 1.47 | 1.80 |
| nocturne 360p 4:4:4 | 86.5 | 4.5 / 5.5 | 111.0 | 1.28 | 1.35 |
| nocturne 360p 4:2:0 | 113.1 | 3.9 / 4.2 | 185.4 | 1.64 | 1.65 |
| crowdrun 4K 4:4:4 | 3.0 | 111.7 / 165.8 | 3.6 | 1.20 | 1.37 |
| crowdrun 4K 4:2:0 | 3.2 | 117.5 / 164.9 | 4.5 | 1.40 | 1.58 |

- The low stage is now the limit.
- On 4:4:4, the 3 low-pair planes and the base threads also contend for the 4 cores.

**2. Chunks: restart the low pair every N frames, base unchanged.** A restart ("low key") resets the low-pair tables and
drops the previous-frame pair and the copy flags for one frame. The base layer stays inter-coded. Frames in different
chunks then decode their low pairs independently, on different cores. Measured with the real coder (bits per pair; A0 =
as built, restart only at frame 0):

| clip | A0 | every 8 | every 4 | every 2 | every frame |
|---|---|---|---|---|---|
| neon | 1.2478 | +0.1% | +0.2% | +0.5% | +0.8% |
| smithy | 1.9041 | +0.5% | +1.0% | +2.1% | +3.2% |
| nocturne | 1.3256 | +0.3% | +0.7% | +1.3% | +1.8% |
| cosmos | 1.7975 | +0.0% | +0.0% | +0.1% | +0.0% |
| sparkselevator | 1.9435 | +0.0% | +0.1% | +0.1% | +0.0% |
| carmixed | 0.0013 | +0.0001 | +0.0001 | +0.0003 | +0.0007 |

- Chunks of 8 cost at most 0.5% of the low-pair bits, which is at most 0.25% of the file (the low pair is about half
  of a 10-bit file).
- **Scene cuts:** a cut clip was built from neon → smithy → carmixed → neon, 4 frames each.
  - Adaptive, no restart (as built): 1.1434.
  - **Restart at each cut: 1.1034 (−3.5%).**
  - Tables and the previous pair from another scene cost more than starting cold. Restarting at cuts is a gain in any
    design.
- **Core budget** (1 thread per stage, per 1080p frame; base + low): neon 4:4:4 66 + 115 ms, neon 4:2:0 62 + 59 ms.
  - With overlap and chunks spread over 4 cores: about 22 fps (4:4:4) and 33 fps (4:2:0). Today: 12.0 and 13.8.
    Top 8 bits alone: 36 and 37 fps.
  - More cores scale further, because chunks are independent.

**3. Static tables per scene (two-pass, table sent).** Per chunk, tables are built from the chunk's own counts:
- quantised to 12 bits;
- fine table where it holds ≥ 64 samples, else the coarse table built from those samples;
- sent with an upper-bound cost of 1 bit per context plus 36 bits per used context.

| clip | one table per scene (10 frames) | one table per frame | lagged (earlier frames' counts, nothing sent) |
|---|---|---|---|
| neon | +0.4% | +1.5% | +3.3% |
| smithy | +0.5% | +1.0% | +0.8% |
| nocturne | +1.1% | +8.0% | +3.9% |
| cosmos | +0.1% | +1.2% | +0.9% |
| sparkselevator | +0.1% | +1.5% | +0.2% |

- Cut clip:
  - one table per scene, restarted at cuts: 1.1107 (+0.7% vs the adaptive coder restarted at cuts);
  - one table across all scenes: 1.2610 (+10%).
- The scene idea holds for compression: per-scene tables are close to adaptive, and a cut must update them.
- The lagged variant loses because frame 0 has no previous pair, so frame 1's contexts start empty. Fixable, but not
  needed (below).

**4. Where the decode time goes (1080p plane, ns per sample, one thread).**
- Adaptive (as built): 18.5–20.2.
- Static tables, same contexts, total 4096, so `range >> 12` and no updates: 18.1–20.4. **No gain.**
- Static tables with K row coders on a diagonal (independent chains): K=2 16.7, K=4 16.7, K=8 18.0 on neon; within 4%
  on smithy and cosmos. **No useful gain.**
- Adaptive with a leaner loop (same format, output identical): 14.2–17.9, a 7–12% gain.
  - The loop precomputes the 10-bit up row, the top 8 bits × 4 and the tile's table base, peels off the borders, and
    handles copied tiles as runs.
- carmixed (almost no entropy) still takes 14–15 ns.
- So the time is neither in the range coder's arithmetic nor in the table updates. It is the per-sample dependency
  chain: neighbours → MED → context → table → symbol → next neighbour, plus the table entry written by the previous
  sample in the same context. Freezing the tables removes only the second part, and the measurement shows it was not
  the limit.

**Decision (proposed build, P5d).**
- **Format:** flags byte bit 1 = "low-pair restart". The low pair resets as on a keyframe; the base continues.
- **Encoder:** restart every 8 frames (≤ 0.5% of low-pair bits) and at scene cuts (−3.5% on the cut clip).
  - Cut choice by enumeration: code the low pair both ways and keep the smaller.
  - To keep encode time, try it only when the base record grows past a fixed ratio over the previous frame.
  - Measure the gate first.
- **Decoder:** the base stage on its own thread, then low-pair chunks on a worker pool, in frame order at the output.
  - This needs a push/pull API with a few frames of lookahead (CLI, server, WASM worker).
  - Plus the leaner loop (7–12%, no format change).
- **Not built:** static per-scene tables (no speed gain, +0.1–1.1%) and interleaved row coders (no gain).

**§74 addendum: where the low-pair time goes (correction).** Point 4 above ("static tables: no gain") was an unfair test.
That probe kept a generic context function with border branches inside the sample loop, and its cost hid the saving.
The question was reopened because the numbers did not add up: about 19.5 ns per 2-bit symbol, against 10.6 ns per sample
for the whole 8-bit layer.

- **Machine check** (`results/lowpair_iso.jsonl`, `results/cpu_clock.txt`):
  - effective clock 3.81 GHz on all 4 cores at once (dependent multiply chain);
  - memcpy 92 GB/s in L2, 10–19 GB/s beyond.
  - The adaptive decoder spends about 74 cycles per sample, and a 360p frame that stays in cache costs the same per
    sample as 1080p. So it is compute, not memory.
- **Isolated parts** (ns per sample, one 1080p plane):
  - contexts alone 3.5;
  - range decoding with one fixed table 5.9–6.8;
  - with one adaptive table 7.2–8.3;
  - full decoder 14.1–20.1 (carmixed lowest).
- **Tried, rejected:**
  - branch-free symbol bounds and renormalisation: 8.2 ns vs 5.9–6.8 (branch prediction was hiding latency);
  - a context without the left neighbour's low pair, which would let a whole row's contexts be precomputed: +19% bits
    on neon, +7% nocturne, +6% cosmos, +0.3% smithy.
- **Speculative next context (same format, identical output)** (`results/lowpair_spec_dec.jsonl`):
  - The left neighbour of sample x+1 is the top 8 bits × 4 plus one of 4 values. So the relative state of x+1 is
    computed for all 4 while x decodes, packed 4 bits each, and selected by a shift once x is known.
  - Result: 13.1–17.1 ns vs 14.9–20.0 (−13…−25%).
- **Static tables + speculative contexts (fair test)** (`results/lowpair_static_spec.jsonl`):
  - Same contexts (fine ≥ 64 samples, else coarse, resolved per fine context); per-frame two-pass tables with total
    4096, so `range >> 12` exactly; no updates.
  - Result: **8.9–10.9 ns vs 14.7–20.3 adaptive (1.65–1.95×)**.
  - Bits before table cost: −1.0…+0.7% vs adaptive (neon 1.1448 vs 1.1367, smithy 1.8224 vs 1.8318, cosmos 1.8746 vs
    1.8773, nocturne 1.3522 vs 1.3654).
  - With one table per scene sent (point 3): +0.1–1.1%.
  - The time saved is the table updates (two per sample), the fine/coarse total, the reciprocal lookup and the
    generic context code.
- **Projection, 4 cores** (overlap + chunks + static scene tables; base 66 / 62 ms of core time per 1080p frame):
  - 4:4:4: about 30 fps (today 12.0; top 8 bits alone 36);
  - 4:2:0: limited by the base layer at about 37 fps, the top-8 speed (today 13.8).
- **The scene idea, revised:** one table per scene costs +0.1–1.1% and almost halves low-pair decode time. A cut must
  update the table (one table across scenes: +10%).

**Revised decision (proposed P5d):**
- Restart bit (low pair only), every 8 frames and at cuts.
- Decoder pipeline with chunk workers.
- Speculative contexts.
- Static tables per scene or chunk as the low-pair mode (two-pass encoder, table sent per chunk). The adaptive mode is
  kept only if compact table coding cannot bring the scene-table cost under about 0.5%. Measure table coding first.

## 75. Flashed low-pair kernels and SIMD placement (measured, not built)

Question: can blocks whose low pair needs no per-sample decode be "flashed in", i.e. written as prediction XOR a zero
residual, with one vector store instead of one symbol at a time? And where does SIMD fit? Data:
`results/lowpair_kernels.jsonl`, `results/lowpair_kernel_dec.jsonl`. Scripts: `scripts/lowpair_kernels.c`,
`scripts/lowpair_kernel_dec.c`.

**Which predictions can be flashed.** Only predictions that need no decoded neighbour, so a whole block can be computed
at once:
- zero;
- the previous frame's low pair;
- a function of the top 8 bits. `hi >> 6` is an 8-bit source scaled to 10 bits by bit replication.

A context's most likely symbol cannot be flashed: each sample's context needs the sample before it.

**Census** (all 3 planes, 6 frames; 4K clips 3): fraction of samples in blocks whose whole low pair matches a kernel.

| clip | 4×4 (zero / hi>>6 / previous / any) | 8×8 any | 16×16 any |
|---|---|---|---|
| carmixed | 1.000 / 0.202 / 1.000 / **1.000** | 1.000 | 1.000 |
| neon | 0.129 / 0.066 / 0.201 / 0.216 | 0.185 | 0.142 |
| nocturne | 0.001 / 0.000 / 0.158 / 0.133 | 0.082 | 0.054 |
| cosmos | 0.002 / 0.002 / 0.003 / 0.006 | 0.001 | 0 |
| smithy, sparkselevator, meridianshore, crowdrun | 0 | 0 | 0 |

- "previous" counts frames ≥ 1 only; "any" counts all frames, which is why nocturne's "any" is below its "previous".
- carmixed's low pair is all zero: an 8-bit source zero-padded to 10 bits.
  - The coder as built spends 14 ns per sample decoding it.
  - The existing copy flag needs the top 8 bits unchanged, and the camera moves.
- Grain clips have no kernels at all.

**Decode with kernel tiles.**
- Setup:
  - 8×8 tiles; kind 0 coded, 1 zero, 2 previous frame, 3 hi >> 6; static tables + speculative contexts (§74 addendum).
  - Kernel tiles are filled before the sample loop. The loop skips them as runs: it rebuilds the up row and computes
    the next sample's context directly.
  - A plane with every tile a kernel skips activity and the loop.
- Flag cost:
  - kind conditioned on the left tile's kind;
  - two-pass;
  - plus 4 × 4 × 12 bits of table per frame.

| clip | kernel tiles | ns per sample, without → with kernels | bits per pair, without → with |
|---|---|---|---|
| carmixed | 100% | 9.78 → **0.36** | 0.0011 → 0.0001 |
| neon | 21% | 11.69 → 10.72 | 1.1448 → **1.1301** (adaptive as built: 1.1367) |
| nocturne | 4% | 11.01 → 11.12 | 1.3522 → 1.3534 |
| smithy | 0% | 11.4–11.5 → 11.3–12.1 (3 runs, noise) | 1.8224 → 1.8225 |
| cosmos | 0.05% | 11.27 → 10.94 | 1.8746 → 1.8747 |

- Kernels are free where absent, cut bits where present (neon −1.3%), and make degenerate 10-bit sources almost free
  to decode (27×).
- The previous-frame kernel replaces the copy flag: it does not need the top 8 bits unchanged.

**SIMD placement.**
- The per-sample decode chain stays scalar: one adaptive or static range step per coded sample.
- Everything around it is data-parallel:
  - the kernel fills (memset / memcpy / `hi >> 6`);
  - the up-row rebuild over flashed runs;
  - row preparation (`hi << 2`, table base per sample);
  - activity (1.6 ns per sample today, scalar);
  - the 4 speculative candidate contexts (4 lanes);
  - the final 16-bit join.
- Tables: static fine/coarse resolve into one 2048-entry LUT (16 KB, L1-resident) per scene or chunk, so a coded
  sample makes one table load.
- The low-pair coder has no hash tables. The base layer's SIMD (bit-plane transpose, SAD, streaming copies) is
  unaffected.

**P5d build list (revised).**
- Low-pair restart bit (every 8 frames, at cuts).
- Static tables per scene or chunk, one resolved LUT.
- Speculative contexts.
- Kernel tiles (8×8: zero / previous frame / hi >> 6), plus a plane mode when every tile is a kernel.
- SIMD for the data-parallel parts.
- Decoder pipeline with chunk workers.
- Measure compact table coding first.

## 76. Static low-pair tables: compact coding (P5d step 0, measured)

The static tables of §74–75 must be sent: one resolved table per fine context (2048 per plane), per table period. §74
assumed raw 12-bit tables (1 bit per context + 36 bits per sent table), a bound of +0.1–1.1%. Real, decodable table
codes were measured. All choices are encoder enumeration (smallest data + table bits); there is no weighting. Data:
`results/lowpair_tables.jsonl`. Script: `scripts/lowpair_tables.c`.

**Schemes** (per plane and table period):
- **S0, raw:** the §74 bound.
- **S1, chosen precision:**
  - Each fine context picks one of: unused (no samples), coarse fallback, or its own table at precision 2^b
    (b = 3–12, raw 3b bits).
  - Coarse tables pick b the same way, rebuilt from the contexts that fall back (3 rounds).
  - Mode symbols cost their two-pass entropy + ½ log2 n per used mode.
- **S2:** S1 with each table sent as Elias-gamma differences from a prior at the same precision:
  - fine: its coarse table;
  - coarse: one of 8 relative-state tables (8 × 36 bits).
- **S3:** S2, plus:
  - a fine context may use the previous table of the same restart chunk as prior (+1 bit), or reuse it as is;
  - tables never reach across a restart (chunks stay independent).
- **S4:** S3 with the differences costed as an adaptive entropy coder (two-pass entropy + ½ log2 n per used value).

**Bits per pair, restart every 8 frames** (10 frames; 4K: 4), table period 8 / 2 / 1 frames; adaptive = the coder as
built with the same restarts:

| clip | adaptive | ideal (no table), period 8 | S0 | S2 | S3 | S4 | S3, best period |
|---|---|---|---|---|---|---|---|
| carmixed | 0.0014 | 0.0000 | 0.0017 | 0.0010 | 0.0010 | 0.0010 | 0.0010 (8) |
| nocturne | 1.3300 | 1.3233 | 1.3549 | 1.3366 | 1.3366 | 1.3365 | +0.49% (8) |
| neon | 1.2491 | 1.2514 | 1.2559 | 1.2537 | 1.2537 | 1.2536 | +0.36% (8 or 2) |
| cosmos | 1.7979 | 1.7969 | 1.8022 | 1.7993 | 1.7993 | 1.7992 | +0.07% (8) |
| smithy | 1.9129 | 1.9180 | 1.9235 | 1.9203 | 1.9203 | 1.9203 | **+0.04% (1)** |
| sparkselevator | 1.9440 | 1.9414 | 1.9493 | 1.9443 | 1.9443 | 1.9442 | +0.01% (8) |
| meridianshore | 1.8281 | 1.8275 | 1.8284 | 1.8279 | 1.8279 | 1.8279 | −0.01% (8) |
| crowdrun | 1.9985 | 1.9974 | 1.9986 | 1.9978 | 1.9978 | 1.9978 | −0.04% (8) |

- **Table cost:** bounded by the raw tables at +0.1–1.1%; with compact coding, the static coder is −0.04…+0.49% against
  the adaptive coder (low-pair bits; about half that on the file).
- **Table period:** depends on content, so the encoder picks it per chunk by enumeration.
  - Per-frame tables help smithy (+0.39% → +0.04%).
  - They hurt small frames (nocturne +1.49%).
- **Scheme:** S4 gains ≤ 0.0002 bits over S3, so S3 is the format: Elias-gamma differences, coarse or previous-table
  prior, a "reuse" mode.
- **What is left is model loss, not table cost.** On neon and smithy, even the ideal static coder with period 8 is
  above adaptive (1.2514 vs 1.2491; 1.9180 vs 1.9129). Within-chunk adaptation is worth 0.2–0.4% there.
  - Kernel tiles (§75) recover more than that on neon (−1.3%).
- **P5d against P5c as built** (restart every 8 + static tables, before kernels and cut restarts):
  - neon +0.46%, smithy +0.50%, nocturne +0.82%, cosmos +0.10%, the others within ±0.04%;
  - in exchange, low-pair decode about 1.8× faster per sample, plus chunk parallelism.
  - Cuts: −3.5% (§74). Kernels: carmixed and neon (§75).

**Table format chosen for P5d** (per plane, at each table change):
- 8 relative-state tables, 12-bit.
- Per coarse context: precision class (unused, or b = 3–12), then 3 Elias-gamma differences against its
  relative-state table.
- Per fine context: mode (unused / coarse / reuse previous / own at b with prior coarse or previous), then 3
  Elias-gamma differences.
- Modes and precision classes are adaptively coded.
- A table holds until the next table change (encoder: period 1, 2 or 8 frames by enumeration) or the next restart.

## 77. P5d: static low-pair tables, kernel tiles, bands and pipelined decode (built)

10-bit files are now written as `.lgf` version 4. The base layer (the top 8 bits) is unchanged. The low pair is coded
by a new module with static tables (§74, §76), speculative next contexts (§74) and kernel tiles (§75). Planes split
into bands that decode in parallel, and the low pair of a frame decodes while the next frame's base decodes.
Version 3 files still decode (read only, `src/lowpair.c`). 8-bit files stay version 2. Code: `src/lowpair4.c`,
`include/lowpair4.h`, `src/lgf.c`, `include/lgf.h`, `tools/lgf.c`, `web/wasm/lgf_wasm.c`,
`web/static/decoder_worker.js`.

**Format** (full description in `include/lowpair4.h` and `include/lgf.h`):
- Frame record: `u32 base length | base | u8 flags | one low-pair record per plane`.
  - Flags bit 0 = restart: the low-pair tables and the previous frame are forgotten. The encoder restarts at
    keyframes only.
- Contexts as §72: fine context i = k·32 + p·8 + r (2048); coarse ((k >> 3)·4 + p)·8 + r (256).
- **Static tables.** Every fine context has one table of 4 entries ≥ 1 summing to 4096. Range coder with
  r = range >> 12; no table changes while a plane decodes.
  - The decoder computes the 4 possible next contexts while the current symbol decodes, packed 4 bits each, and
    picks one with `(R >> 4·sym) & 7` (§74 speculative contexts).
- **Table record** (S3 of §76, as built), sent when the encoder changes tables:
  - 8 relative-state tables, 3 raw 12-bit entries each.
  - Per coarse context: class (adaptive, 11 symbols): the relative-state table, or precision b = 3–12 with 3
    Elias-gamma differences from the relative-state table rescaled to 2^b.
  - Per fine context: mode (adaptive, conditioned on the previous context's mode): coarse / keep / own.
    - Own: precision class (10 symbols); a prior bit (coarse or the current table) when a current table exists;
      3 Elias-gamma differences.
  - A table at precision 2^b is used as its entries << (12 − b).
  - Rescaling is integer: q = max(1, (c·T + n/2) / n); the first largest entry takes the remainder (all T/4 if
    that leaves it < 1).
- **Kernel tiles** (8×8, §75): kind 0 coded, 1 all zero, 2 previous frame (not after a restart), 3 = top 8 bits >> 6.
  - Kinds are coded in raster order, adaptively, by the left tile's kind.
  - Kernel tiles code no samples. A plane of kernel tiles only codes no samples at all.
- **Bands:** a plane's rows in bands of B rows (a multiple of 16), each with its own range coder stream.
  - A band's first row takes the row above as `top8·4 + 2` for its contexts, so bands are independent.
  - The encoder's default is about 256K samples per band: B = round16(262144 / width). That is 144 rows at 1920
    wide and 64 at 3840.
- Plane record: `u8 mode | u32 bytes | payload`.
  - Mode: raw (4 pairs per byte) or coded, plus flags for table and kernel map.
  - Coded payload: B/16, the head (table record, then kernel map, in one stream), then each band's stream with its
    length.

**Encoder** (all choices by enumeration, integers only; §76 rule: no weighting):
- Per plane and frame, two table candidates:
  - keep the current tables;
  - new tables fitted to this frame (a table record may still keep any context's table).
- Each candidate costs its real coded table bytes plus this frame's data bits (Q16 log2 by repeated squaring,
  `lg16`).
- This replaces the 1 / 2 / 8-frame table periods of §76, which needed lookahead.
- A third candidate, tables fitted to all counts since the restart, was built and measured:
  - it won only on a few chroma planes, gaining ≤ 0.0009% (sparkselevator) and 0.0001% (meridianshore) of low-pair
    bits;
  - it cost up to 29% of the low-pair encode time (nocturne 33 → 22 ns per sample, smithy 21 → 15);
  - it was removed.
  - The hard tests also found that `lowpair4_copy` lost those counts (a leak; encoder only, unused by `lgf`). The
    counts are gone with the candidate.
- Kernel map: kept when its estimated bits are below the cost of the kernel tiles' samples under the 12-bit tables.
  - Costing those samples at ideal entropy would make a deterministic context free, so the map was never chosen.
- A plane whose coded record would not be smaller than raw is sent raw.
- Output bytes are identical for any thread count and for gcc and clang (Checks).

**Decoder:**
- Base, then `lowpair4_begin` per plane.
- Then (plane, band) jobs on worker threads. Each job decodes its band, joins its rows into the 16-bit picture and
  copies them as the next frame's previous pairs.
- Then `lowpair4_end`.
- **Pipeline:** `lgf_codec_push` keeps two picture slots. Frame t's band jobs run while record t+1's base decodes, so
  pictures come out one record late.
  - A damaged record still returns the picture before it; the error comes with the next push. Decoding stops until
    `lgf_codec_reset`.
  - Used by the `lgf` CLI (decode, verify) and the browser worker (WASM, threaded and single-thread builds).

**Changes from the plan of §74–76, from measurements during the build:**
- **Bands instead of restart chunks** (`results/lowpair4_bands.jsonl`, `results/lowpair4_rt.jsonl`,
  `scripts/lowpair4_rt.c`). The planned parallelism was temporal: a restart every 8 frames, chunks decoded
  on separate cores.
  - A restart every 8 frames costs 0.3–0.5% low-pair bits. Within a scene, a restart frame costs 1–6% more than the
    same frame without it.
  - Bands cost much less. Neon, low-pair bits vs P5c:

    | bands | vs P5c |
    |---|---|
    | 1 band | −0.03% |
    | 144 rows (default) | +0.01% |
    | 64 rows | +0.06% |
    | 16 rows | +0.37% |

  - Nocturne (small frames) with 8 bands of 48 rows: +0.25% against one band. Hence a band size in samples, not
    rows: nocturne gets 1 band.
  - Restarts are kept only at keyframes, where seeking needs them.
- **Cut restarts are not built** (`results/lowpair4_cut.jsonl`, `scripts/lowpair4_cut.c`). On a cut clip (neon →
  smithy → carmixed → neon → smithy, 4 frames each):
  - Restarting the static tables at each cut gains 0.06% per cut, 0.01% over the clip.
  - The −3.5% of §74 was for adaptive tables. A static coder already refits its tables at a cut through the
    per-frame candidates.
  - A cut gate would have to use the low-pair bits per sample (ratio 1.54 at cuts, ≤ 1.10 elsewhere). The base
    record size does not separate cuts.
- **Integer encoder:** the first build used doubles for costs. The Q16 `lg16` keeps decisions identical across
  compilers.

**Measured** (`results/p5d_bench.jsonl`, `scripts/p5d_bench.py`):
- The same 8 AOM CTC 10-bit clips as §73, 4:4:4 and 4:2:0, 10 frames (4K: 3).
- P5c and P5d builds encode the same frames. Every file is verified identical to its source at 1 and 4 threads.
- Decode fps from `lgf verify`, same machine, run back to back.

| clip | format | file vs P5c | low pair, bits (P5c → P5d) | decode fps 1 thread | decode fps 4 threads |
|---|---|---|---|---|---|
| carmixed | 4:4:4 | −0.049% | 0.0013 → 0.0002 | 7.4 → 18.5 | 16.1 → **35.7** |
| carmixed | 4:2:0 | +0.031% | 0.4575 → 0.4583 | 11.3 → 18.2 | 19.3 → **41.4** |
| nocturne | 4:4:4 | +0.316% | 1.3255 → 1.3338 | 54.1 → 68.2 | 109.6 → **181.5** |
| nocturne | 4:2:0 | +0.466% | 1.2410 → 1.2521 | 85.0 → 107.3 | 126.8 → **190.5** |
| neon | 4:4:4 | +0.006% | 1.2478 → 1.2480 | 5.9 → 7.3 | 14.5 → **28.5** |
| neon | 4:2:0 | +0.090% | 1.4813 → 1.4844 | 9.2 → 11.0 | 15.7 → **33.4** |
| cosmos | 4:4:4 | +0.064% | 1.7975 → 1.8002 | 6.7 → 8.2 | 16.9 → **30.4** |
| cosmos | 4:2:0 | +0.058% | 1.8868 → 1.8897 | 10.1 → 12.0 | 19.1 → **37.2** |
| sparkselevator | 4:4:4 | +0.023% | 1.9435 → 1.9446 | 12.7 → 15.3 | 31.6 → **48.8** |
| sparkselevator | 4:2:0 | +0.043% | 1.9630 → 1.9650 | 21.2 → 23.7 | 36.6 → **77.0** |
| smithy | 4:4:4 | +0.022% | 1.9041 → 1.9049 | 5.9 → 7.4 | 14.9 → **25.5** |
| smithy | 4:2:0 | +0.004% | 1.8956 → 1.8957 | 9.5 → 11.1 | 16.1 → **32.7** |
| meridianshore | 4:4:4 | +0.025% | 1.8284 → 1.8294 | 1.3 → 1.6 | 3.2 → **5.7** |
| meridianshore | 4:2:0 | +0.009% | 1.9356 → 1.9360 | 2.1 → 2.4 | 3.2 → **6.9** |
| crowdrun | 4:4:4 | −0.009% | 1.9985 → 1.9979 | 1.3 → 1.5 | 3.3 → **5.5** |
| crowdrun | 4:2:0 | −0.011% | 1.9977 → 1.9970 | 2.1 → 2.4 | 3.6 → **6.7** |

- **Size:** total bytes +0.016% (4:4:4) and +0.028% (4:2:0) against P5c. The FFV1 and x264 ratios of §73 are
  unchanged at three decimals.
  - Worst clip: nocturne, +0.32% / +0.47%. It is the smallest frame (table bytes weigh most), and per-sample
    adaptation helps it most (§72).
  - Carmixed's low pair is all kernel tiles: −85% low-pair bits.
- **Decode, 4 threads:** 1.5–2.2× P5c; 4K 1.65–2.2×.
  - Neon 1080p 4:4:4: 28.5 fps; the top 8 bits alone decode at about 35 fps. §74 projected about 30.
  - Neon 4:2:0: 33.4 fps against a projected 37.
  - Variance: an earlier full run of the same builds gave per-cell fps up to 25% apart (short runs on a VM; 4K is
    3 frames, so the one-record pipeline overlaps little). Every ratio range above holds in both runs within ±0.1×,
    except 4K, which was 1.4–2.0× in the first run.
- **Decode, 1 thread:** 1.12–1.26× (carmixed 1.6–2.5×).
  - With one thread nothing overlaps, so the gain is the low-pair loop alone: 18–20 → 9.2–10.6 ns per sample
    (carmixed 14.8 → 0.6).
  - Neon 1 thread, per frame (gprof): base 66 ms, low-pair bands 54 ms, activity 8 ms.
  - The base is now the larger part of the 10-bit decode.
- **Encode:** −10…+10% of P5c's time (the top 8 bits take most of it).
  - The low-pair encoder takes 7–15 ns per sample (nocturne 22: small frames, where table fitting dominates).
  - Removing the third table candidate cut the whole encode by 3–13%. The bytes are identical except on
    sparkselevator 4:4:4 (+58 bytes) and meridianshore (+18 bytes).

**Checks.**
- Unit tests (`tests/test_lowpair4.c`):
  - sizes 1×1 to 640×480, band heights 16 / 32 / default, four content kinds, restart patterns;
  - bands decoded in reverse order;
  - refused records: band index out of range, cut records, a frame without the one before it;
  - byte-flip fuzz, then recovery at a restart.
- `tests/test_lgf.c`:
  - 10-bit files are version 4;
  - a version 3 file built from the P5c coder decodes exactly, and a version 3 codec refuses to encode;
  - version 5 and an 8-bit version 4 are refused;
  - `lgf_codec_push` at 1 and 4 threads: order, seek to a keyframe, a damaged record;
  - a 512×1100 plane in 3 bands, identical at 1 and 4 threads.
- Hard tests (PREFLIGHT C6), all clean on the final build:
  - gcc ASan+UBSan and TSan on all unit tests.
  - Damage fuzz of v4, v3 and v2 files through decode and push, at 1 and 4 threads, including the low-pair section
    alone: 596 runs, 4340 damaged frames, 0 faults.
  - TSan threaded decode, push, CLI decode / verify / encode.
  - clang UBSan (trap) unit tests and fuzz subset.
  - clang release build and ctest.
  - gcc / clang and 1 / 4 thread output identity: same bytes and same decoded pictures.
  - The first ASan run found the `lowpair4_copy` leak described under Encoder.
- Browser:
  - the WASM decoder (rebuilt from the final source) matches the native decode on v4 4:4:4, 4:2:0 and gray 10-bit,
    8-bit, and a v3 file, through decode and push;
  - the worker's push protocol keeps order at 1 and 4 threads (SHA of the narrowed pictures equals native);
  - test-window end to end (4:2:0, 4:4:4, 8-bit) with 0 page errors.

**Next:**
- The 10-bit decode is now limited by the base layer (§74: about 12 ns per sample for the 8-bit layer).
- Remaining low-pair work is the data-parallel part (activity, join, copies: about 8 ms per 1080p 4:4:4 frame) with
  SIMD (§75).
- A deeper pipeline, two records ahead, would help 4K at 4 threads and above.

## 78. S1: base-layer decoder speed, output-identical (built)

S1 speeds up the decoder of the 8-bit base layer (every `.lgf` file; for 10-bit files, the top 8 bits). Rules:
- No format change and no change to any probability model.
- Every change keeps the decoded pictures and the encoded bytes identical, checked by hash and byte comparison on
  every test file (Checks).
- Only implementation changes: threads, memory layout, SIMD, removing redundant work.

Code: `src/logos_pack.c`, `include/logos_pack.h` (`lp_decode_planes`), `src/lgf.c`; WASM rebuilt. Scripts and data:
`scripts/s1_dt.c`, `scripts/s1_bench.py`, `scripts/s1_phases.py`, `results/s1_bench.jsonl`, `results/s1_phases.jsonl`.

**Method**
- The test machine is a VM (4 vCPUs). Whole-run times vary by ±8% and single runs by up to 2×, so one run says
  nothing about a 3% change.
- Every comparison alternates the two builds (A B, then B A), five rounds. Each run decodes the file six times.
- Time per frame = the sum over frames of each frame's fastest time (`DT_FMIN`). Interference only adds time, so
  the per-frame minimum filters it. With it, round-to-round ratios mostly stay within about ±5%.
- Reported: the median of the per-round ratios.
- Instruction counts (callgrind) for changes below the timing noise.
- Phase times: `s1_phases.py`, which adds timers to a copy of the source (never to the tree).

**Where the time was** (before S1, 1080p 4:4:4, 30 frames)
- Instructions (callgrind):
  - mc3: entropy decode (`decode_group`) 36%, reconstruction 24%, raw low bits (`lsb_pass`) 16%, deinterleave
    to planes 11.5%;
  - csgo: entropy 52%, reconstruction 18%, low bits 15%.
- At 4 threads the slices scaled about 3×, while the serial work around them took 0.7–6 ms per frame, mostly the
  tile-store update (hash 15%, copy 70% of it).

**Changes** (each measured against the build before it; output identical in every run)

1. **Planar output from the slice jobs** (`lp_decode_planes`).
   - Before: each slice copied its rows into an interleaved buffer; `lgf` then split it into planes on one thread
     (first with SSSE3 shuffles: 0.74–0.95× at 4 threads).
   - Now: each slice writes its rows straight to the planes (16 pixels per step, SSSE3 shuffles) and applies the
     value map per plane.
   - The pictures are the same: each map works on one channel, so mapping before or after the split gives the
     same values.
   - Used for YUV 4:4:4, gray and the two-context planar layouts; RGB still uses `lp_decode`.
   - Measured: mc3 0.87×, bbb 0.82× at 4 threads; 0.87–0.88× at 1 thread; 0.96–0.99× on the others.

2. **Tile-store update in three passes**: 0.76–0.92× at 4 threads (sc 0.76, neon8 0.87, csgo 0.91; bbb, few tiles,
   1.00). No change at 1 thread.
   - Hash: in parallel, one key per tile.
   - Table: serial, in raster order as before. Inserted tiles take consecutive slots.
   - Copy: in parallel, with streaming stores. Only the last `hcap` inserts are copied, since earlier ones in the
     same frame would be overwritten.
   - The encoder uses the same function, so encoded bytes are unchanged.

3. **The store in huge pages** (Linux: 2 MiB-aligned, `madvise(MADV_HUGEPAGE)`).
   - The 96 MiB store fills as a ring over the first frames: about 16 frames of csgo, about 60 of mc3. Until then,
     every new 4 KiB page is a page fault.
   - Copy pass, 1 thread, new codec vs a codec whose store is already mapped:

     | clip | new codec | already mapped |
     |---|---|---|
     | mc3 | 1.40 ms | 0.17 ms |
     | csgo | 2.37 ms | 0.54 ms |
     | neon8 | 3.48 ms | 0.56 ms |

   - So most of the store-update time in a short clip was page faults, not copying.
   - With huge pages: mc3 0.47 ms, csgo 1.26–1.54 ms. On this VM the kernel granted only part of the store as
     huge pages (memory too fragmented to compact).
   - mc3 end to end at 1 thread: 0.85×.
   - The advice is harmless where refused. Other systems use `malloc`.

4. **Reconstruction** (`recon_row`).
   - Residual rows are un-zigzagged, colour-transformed and interleaved 16 pixels at a time (SSSE3).
   - Branches per tile operation (add, xor, left, median) are hoisted out of the pixel loop.
   - Measured: 0.83–0.97× at 1 thread, 0.87–0.96× at 4.

5. **Raw low bits** (`lsb_pass`).
   - When the group's bits are known to lie in the buffer, each read is one 8-byte load at the bit position, with
     no refill branches. The same bits are read in the same order.
   - Near the end of a slice's stream, the exact bit count of the group is summed first; the old reader is used
     only if the group would read past the end.
   - Effect: −6% (mc3) and −11% (csgo) instructions; time changes are within the noise.
   - The old reader's branches were well predicted. About 15 instructions per symbol remain.

6. **Value map** (`vmap_apply`): the channel mask is hoisted out of the pixel loop; −33% of its instructions.

7. **The symbol table stays hot between frames** (`norm_ctx`).
   - The symbol table `slut` has one 4 KiB row of 4096 slots per context: 712 KiB in all, read by every slice
     thread.
   - It used to be rewritten in full on the frame's own thread at every frame start. Each store invalidates that line
     in the other cores' caches, even when it writes the same value, so every slice thread fetched the table again.
   - Now only the slots whose symbol changes are written: between each old and new boundary of the cumulative table.
   - A shadow copy (`scum`, 6 KiB) records which table the row holds. It starts all zero (nothing written), so the
     first update writes the whole row.
   - About 1.1–1.5 KiB of each 4 KiB row is written per update (csgo 1096 B, bbb 1325, mc3 1479).
   - The rows equal a full rebuild in every update on every test file (checked in a debug build).
   - Measured: 0.96–1.00× at 4 threads, 0.91–0.99× at 1 thread.

**Tried and rejected**
- **Full groups through a copy of the entropy loop with the tile count fixed at 4, unrolled** (`#pragma GCC unroll`).
  - Measured 0.97–0.99× at `-O2`, and about neutral at `-O3` (0.98–1.00×, the release flags).
  - It added 19 KiB (+15%) to the browser module: emcc also unrolls the generic loop. Removed.
  - The rest of S1 adds 9.5 KiB to the module (120.6 → 130.0 KiB).
- **Symbol from the cumulative table instead of `slut`** (SSE2: two 8-lane compares of `sl + 1` against
  `cum[1..16]`, pack, movemask, ctz; `cum` strictly increases, so the lanes below `sl` are a prefix).
  - The data per symbol drops from a 4 KiB row to 34 B. Simulated L1 read misses in the entropy decode fell 99%:
    csgo 20.7 M → 0.23 M, mc3 2.37 M → 0.04 M (cachegrind, D1 48 KiB, L2 2 MiB).
  - But it was 1.07–1.16× slower at 1 thread on 5 of 6 clips (mc3 0.99×), and 1.02–1.12× at 4 threads (mc3 0.94×).
  - The `slut` reads hit in L2, and the 4 interleaved tile chains hide that latency. The compare sequence put more
    latency on the chain than the L2 hit it replaced.
  - So the table is kept, and kept warm instead (change 7).
- Left neighbour as the symbol just decoded (a combined table `hq2[s][a] = hq_tab[msym(s) + a]`, so the
  magnitude store and reload are off the dependency chain): 1.01–1.05× slower. The extra select cost more than the
  store-forward it removed.

**Result** (`results/s1_bench.jsonl`; before = the P5d tree, after = S1)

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

**What remains**
- The entropy decode is latency-bound, not instruction-bound. In csgo, about 12 cycles per symbol come from the
  chain: symbol → magnitude → neighbour context → table row → next symbol. Each of the 4 interleaved tiles is
  its own chain.
  - Shortening the chain means a different context, which is a model change and outside S1.
- At 4 threads the slice jobs keep the threads 76–90% busy. Each frame has 9 slices, and 9 slices on 4 threads
  cannot balance.
  - Each job also runs about 1.5× slower when four run at once than alone, so the vCPUs share host cores or memory
    bandwidth. No scheduling change on this machine recovers that.
- **Next step (S2, not built): frames in flight with the tile store.**
  - The model already allows it: counts join the model `LP_DELAY` frames late.
  - The batch decoder already runs several frames' entropy at once, but only when no store, map or panel is in use.
  - With the store, frame t+1's entropy decode could run during frame t's last slices and store update. Frame
    t+1's reconstruction would wait for the store.
  - Ceiling on this machine: the idle 10–24% of the slice phase plus the serial store update.

**Checks** (hard tests, `hard8`)
- ASan+UBSan, TSan and clang UBSan on the unit tests (`test_lgf`, `test_pack`, `test_lowpair4`): clean.
- ASan+UBSan damage fuzz of v4, v3 and 8-bit layout files through decode and push at 1 and 4 threads: 596 runs, 0
  faults. Clang UBSan fuzz subset and TSan (threaded damaged decode and push, CLI decode / verify / encode): clean.
- ASan CLI per 10-bit route at 1 and 3 threads: 12 ok. Clang release build: ctest 3 of 3.
- gcc / clang and 1 / 4 threads: identical output.
- Against the source before S1: decoded pictures hash the same for the 6 clips, the 8-bit layout files and the v4 /
  v3 10-bit files at 1 and 4 threads (46 of 46).
  - Encoded bytes are identical for sc, mc3, csgo and two 10-bit sources at 1 and 4 threads.
  - ducks converted to gray, 4:2:0, 4:2:2 and RGB: identical bytes and decodes.
- Baseline x86-64 build (no SSSE3, scalar fallbacks): unit tests under ASan+UBSan pass; decodes hash the same as
  before S1.
- WASM build (no x86 intrinsics, so the scalar paths): identical to the native decode on 5 10-bit routes and 2 8-bit
  files.
- `slut` after every change-only rewrite equals a full rebuild (debug build, all test files).

## 79. Keeping the symbol table hot: three probes (measured, none built)

The question (after S1): the decoder's symbol table `slut` (174 contexts × 4096 slots, 712 KiB, one byte per slot)
is read once per symbol at a uniformly random slot of the context's row. Can it be made hotter, without any format
or model change? Three probes, each on a patched copy of the S1 tree, timed against S1 with the S1 harness
(alternating rounds, sum of per-frame minima, 5 rounds × 6 reps; `docs/bench/scripts/s1_lut_probes.py`, results
`s1_lut_probes.jsonl`). Every variant decoded identical pictures.

| probe | what | 1 thread | 4 threads |
|---|---|---|---|
| hugectx | decoder context (797 KiB, holds `slut`) 2 MiB-aligned + `MADV_HUGEPAGE`; huge page confirmed in `smaps` | 0.94–1.00× | 0.97–1.01× |
| pin | pool worker *i* pinned to CPU *i*+1 (also tried with the caller on CPU 0: 0.99–1.00×) | 0.98–1.01× | 0.94–1.03× |
| hotlut | two-level lookup: 64 one-byte blocks per context (11 KiB, L1-resident); a single-symbol block answers directly, a mixed block falls back to `slut` | 1.03–1.18× | 1.02–1.16× |

(median ratio after / before per clip, mc3, bbb, csgo, neon8; VM noise is about ±8%, so hugectx and pin are neutral.)

- **TLB:** neutral. 174 4 KiB pages fit the second-level TLB; one huge page removes misses that were not occurring.
- **Core migration:** neutral. On an otherwise idle machine the scheduler already keeps the pool threads in place,
  so each core's L2 keeps its copy of `slut` (712 KiB of a 2 MiB L2).
- **L1 first level:** slower. 6.9–11.0% of symbols land in a mixed block (mc3 6.9%, bbb 7.6%, neon8 7.4%, csgo
  11.0%). Those branches are data-random; their mispredicts cost more than the L2 latency the other 89–93% save.
- Together with §78 (cum-compare: 99% fewer simulated L1 misses, slower), this closes the question: the `slut` L2
  reads are not what limits the entropy loop. The four lockstep tile chains hide them. A faster loop needs fewer
  instructions or mispredicts per symbol, not a hotter table.
- The table *is* kept hot across frames already: S1's change-only rewrite stores only the slots whose symbol moved,
  so the slice threads' cached lines stay valid between frames.
- Nothing changes in the source. S2 (frames in flight with the tile store) remains the next speed step: the
  measured idle time is in the slice phase (76–90% busy at 4 threads, 9 slices on 4 threads).

**Addendum: can the lookup be prefetched? Perfect-prefetch ceiling (measured)**
- For one tile, the next lookup's address cannot be known early: its slot comes from the rANS state, which needs the
  current symbol's `cum` entry, and its context depends on the symbol just decoded (neighbour magnitudes). Across the
  4 lockstep tiles each tile's next address is already known about 3 symbol-times before use, so the core issues the
  load as early as a software prefetch could.
- Ceiling probe (`scripts/s1_oracle_probe.py`, results `s1_oracle.jsonl`): the first decode records every symbol of
  the group decoder per slice; later decodes replay them from a sequential log (cursor in a register, a separate copy
  of the loop) instead of reading `slut`. The symbol is then known with no load on the state's chain: the most any
  prefetch could give. Replayed decodes hash the same as the recorded one (4 clips × 1 / 4 threads); with the oracle
  off, the patched build times the same as S1 (0.99×, 1.05×).
- Oracle / S1, 7 rounds (another host: Xeon 2.8 GHz, 4 vCPU, noisier than the §78 host): 1 thread 0.89–0.95×
  (mc3 0.94, bbb 0.91, csgo 0.89, neon8 0.95), 4 threads 0.87–0.98× (mc3 0.96, bbb 0.95, csgo 0.98, neon8 0.87).
- So a free, always-right symbol saves about 5–11%. A real prefetch would have to guess the symbol and add
  instructions; the L1 first-level table above already gets 89–93% of symbols on the fast path and is slower. Not built.
- About 90% of the per-symbol time is the rest: context from neighbours, state arithmetic, renormalisation reads and
  the count update. Faster decoding there means less work per symbol, not earlier loads.

## 80. Symbol speed: where the per-symbol time goes (measured)

The question: the MSB group decoder (`decode_group`) is the largest part of the frame. What does each symbol cost,
and which part can be made cheaper without a format or model change? Host: Xeon 2.8 GHz, 4 vCPU (as the §79
addendum; noisier than the §78 host). Scripts `s1_symbol_ablation.py` (built on `s1_oracle_probe.py`), results
`s1_symbol_cost.jsonl`.

**Breakdown by removal.** Replayed symbols do not depend on the model, so the replay build can drop parts of the
per-symbol work and still decode the same pictures (checked at every level). Each level is a separate compiled copy
of the loop. Share of the whole frame at 1 thread (5 rounds; marginal costs, so approximate):

| part | mc3 | bbb | csgo | neon8 |
|---|---|---|---|---|
| `slut` read | 14% | 10% | 11% | 7% |
| rANS state update + 16-bit refill | 13% | 17% | 25% | 20% |
| count update + context from neighbours | 5% | 9% | 15% | 11% |
| loop skeleton (zero flags, magnitudes, output stores) | 14% | 4% | 8% | 10% |
| **group decoder total** | **46%** | **40%** | **58%** | **48%** |
| rest of the frame (low bits, reconstruction, headers, store) | 54% | 60% | 42% | 52% |

**Instruction count** (callgrind, csgo, one pass, 200 M symbols): the group decoder runs 13.1 G instructions, about
**66 per symbol**. By line: refill 13.8, context from neighbours 11.2, state update 7.7, `slut` read with its
address 5.7, `cum` row address 5.3, count update 4.6, slot mask 2.1; the rest is loop and index bookkeeping. The
4-tile state array lives on the stack (runtime tile index).
- At about 58% of csgo's 1.42 s, that is 4.5–5.7 instructions per cycle (2.8 GHz nominal): near the core's retire
  width. The loop is throughput-bound, not latency-bound. This is why every latency change (§79: huge page, pinning,
  L1 first-level table, perfect prefetch) gave little or nothing: only fewer instructions per symbol can help.

**Instruction-level rewrites tried** (identical output; none built):
- `freq | cum << 16` in one 32-bit entry (one load, no subtract): 12.90 G instructions (−1.7%); time 0.93–1.12×.
- That plus one 64-byte context stride for `fcum`, `cnt` and `slut` (one scaled index instead of ×34, ×64, ×4096):
  12.53 G (−4.5%, about 3 per symbol); time 0.98–1.03× over 7 rounds. Below the noise; not built.
- Refill as an explicit select: gcc compiles the mask form back to the same `cmov`s as now, and the ternary form to
  a branch (0.95–1.04×). The current refill is already branch-free.

**What follows.** A measurable gain needs roughly 20% or more fewer instructions per symbol. The lead without a
format change: decode the lockstep tiles' states as SIMD lanes. The format already decodes 4 tiles (8 states in the
plane-0/2 pass) in lockstep from one byte stream with refills read in tile order, the layout fast SIMD rANS decoders
use (interleaved N-way rANS with lane-order refill compaction). The tables are fixed for the frame, so gathers are
safe. Open: zero-block lanes (masking) and per-lane contexts (gathers). Not started.

## 81. SIMD tile lanes for the symbol decoder (probe, measured, not built)

The question (§80's lead): the group decoder runs about 66 instructions per symbol at near the core's retire width.
Decoding the lockstep tiles as vector lanes should cut instructions without a format change. Does it cut time?

**Probe** (`docs/bench/scripts/s1_simd_probe.py` patches a copy of the tree; `LP_SIMD` picks the mode at run time,
so the A/B compares one binary):
- Plane-1 magnitudes as 4 lanes (one per tile); plane-0/2 magnitudes as 8 lanes in refill order (tile 0 plane 0,
  tile 0 plane 2, tile 1 plane 0, ...).
- Per step and lane: the context from a transposed copy of the tiles' magnitudes (the 3 neighbours of all lanes are 3
  word loads), `hq_tab`, `slut` and a packed `freq | cum << 16` entry by AVX2 gather, the state update by one vector
  multiply, the 16-bit refill for the lanes that need it in lane order (`pshufb` table indexed by the lane mask,
  pointer += 2 × popcount). Zero-block lanes are masked; counts stay scalar. Unchecked path only.
- Variant B: the same with each gather replaced by scalar loads into a vector.
- Output: identical in every mode, on mc3, bbb, csgo and neon8 at 1 and 4 threads (and through every A/B run).

**Results** (`s1_simd.jsonl`; charts `tests/bench/charts/s1_simd_time.png`, `s1_simd_instr.png`; median of 5
alternating rounds; time / scalar, so above 1 is slower; Xeon 2.8 GHz host):

| variant | 1 thread | 4 threads | csgo instructions / scalar |
|---|---|---|---|
| plane-1 pass, 4 lanes | 1.04–1.18× | 1.05–1.10× | 0.92 |
| plane-0/2 pass, 8 lanes | 1.05–1.15× | 1.00–1.11× | 0.83 |
| both passes, gathers | 1.18–1.31× | 1.11–1.21× | 0.74 (group decoder 0.60) |
| both passes, scalar loads (B) | 1.13–1.18× | 1.03–1.12× | 0.80 |

The scalar mode of the probe binary times the same as the current build (1.00×, 1.01×).

**Why it loses.** Within a tile, each symbol's context needs the previous symbol's magnitude, so each tile is one
serial chain.
- Scalar: the 4 tiles' chains are independent and the core overlaps them freely.
- Vector: the tiles advance together, so a step is one long chain: magnitude-word load → `hq` gather → `slut` gather
  → `fcum` gather → multiply → refill mask, `movemask`, table `pshufb`, blend → store that the next step reloads.
- That trades instructions, which were not the limit, for chain latency, which was. Gathers make the chain longer
  still (B, without them, recovers about a third of the loss but stays slower).
- Fast SIMD rANS decoders win with 16–32 independent states and fixed contexts. This format has 4 states (8 in the
  plane-0/2 pass), each with a context from its own previous symbols: too few independent chains for lanes to pay.

**Consequence.** The per-symbol limit is the number of independent chains in flight, not instructions or table
latency (§79, §80). No format change leaves more chains than the lockstep tiles. What remains without one: two
independent streams per thread, i.e. two slices' groups interleaved in one loop (8 scalar chains), for the
1-thread case and for threads that hold several slices. Not built.

## 82. GPU / tensor decode: where the parallelism is and what it costs (measured; no GPU here)

The question: §79–81 show the symbol decoder is limited by the number of independent chains, and the format gives 4
(8) per group. A GPU hides chain latency with occupancy, so the question becomes: how many independent units can a
frame offer, and at what cost? No GPU is available in this environment (no device), so this section measures the
format side and lays out the gaps; GPU throughput itself is not measured.

**What already parallelises.** Contexts reset at every 4-tile group (`m` and the zero flags start at 0), and the
model tables are fixed for a whole frame (counts join `LP_DELAY` frames late). Between groups only the rANS states
(8 × 32 bit) and the two stream positions (MSB bytes, LSB bits) carry over. Today the only start points are the 6–9
slice starts.

**Split points as metadata** (`scripts/s1_gpu_units.py`, `results/s1_gpu_units.jsonl`, chart
`tests/bench/charts/s1_gpu_units.png`). A checkpoint at a group boundary (8 states + 2 offsets, 38 B) makes that
group a start point. Per checkpoint interval G (groups between checkpoints), 1080p:

| file | G = 1: units in the largest frame | metadata, % of file | G = 4 | G = 16 |
|---|---|---|---|---|
| csgo | 2040 | 3.3% | 512 / 0.8% | 131 / 0.20% |
| neon8 | 1799 | 6.4% | 452 / 1.6% | 116 / 0.39% |
| bbb | 1530 | 7.4% | 387 / 1.8% | 100 / 0.41% |
| mc3 | 1404 | 10.7% | 355 / 2.6% | 92 / 0.56% |
| ducks | 900 | 2.3% | 225 / 0.6% | 57 / 0.13% |
| sc | 858 | 6.6% | 215 / 1.6% | 55 / 0.38% |

- GPU-scale parallelism (1000+ units, each 4–8 cooperating lanes, so 4k–16k threads) needs a checkpoint at nearly
  every group: 2–11% of the file. Small files pay most (the 38 B is fixed per group, the payload is not).
- Recoil (Lin et al., ICPP 2023) carries such checkpoints as metadata beside an unchanged rANS bitstream, and lets a
  server drop or merge them to match the decoder. Applied here: an optional side record in the container. CPU decoders
  ignore it and pay nothing; only a GPU-bound stream carries the 2–11%. The core bitstream does not change.
- More units per frame: frames t+1 … t+`LP_DELAY` use tables already known, so their entropy decode can be batched
  with frame t's on the GPU (reconstruction still waits for references).

**Gaps to a GPU decoder** (reference systems: DietGPU and Recoil for GPU rANS, about 90–400 GB/s on data-centre GPUs by
their authors' figures, with fixed tables and independent or split streams; HTJ2K / nvJPEG2000 for a lossless image
coder built around independent code blocks, with tier-2 parsing on the CPU):

| gap | current | needed | reference |
|---|---|---|---|
| entropy start points | slice starts (6–9 per frame) | checkpoint per group, as side metadata | Recoil |
| refill order inside a group | 4/8 states share one stream in lane order | warp-level prefix sum over lanes needing a refill | DietGPU, Recoil |
| tables on device | `slut` 712 KiB + `fcum` per frame | upload once per frame (fixed within it) | all |
| header / skip-map parse | serial per slice, cheap | stay on CPU, pass group metadata to the GPU | nvJPEG2000 (tier 2 on CPU) |
| low bits | per group, after the symbols | independent per group once its offset is known (in the checkpoint) | — |
| reconstruction | row order, MED prediction from neighbours, motion and history copies | wavefront over tiles (anti-diagonals) + copy kernels | HTJ2K GPU decoders |
| tile store / history | CPU hash table | device hash table or CPU-resolved copy lists | — |
| browser | WASM + WebGL draw | WebGPU compute (the player's target) | — |

**Next steps.** (1) Encoder writes optional group checkpoints in a side record (container addition, CPU decode
unchanged, byte-identical pictures). (2) A CPU reference that decodes from checkpoints in any order, to prove the
split. (3) A GPU entropy kernel (CUDA or WebGPU), which needs a GPU-equipped environment. Not started.

## 83. Review of the `gem` branch (standalone `logos_codec` v6.3), measured here

The `gem` branch (another agent's work, commits up to b5cc82a) adds a separate codec tree, `logos_codec/` (v6.3:
tile folding, GF(2)…GF(16) tables, IBC, AVX2 kernels, `.lgs` container, GF(16) Reed–Solomon transport) and
`docs/bench/*_V63.md` with its own benchmarks, verified there with MSVC on Windows. Reviewed here on Linux
(`docs/bench/scripts/gem_compare.sh`, results `gem_compare.txt`); nothing from it is merged.

**Build and tests.**
- gcc Release: builds clean, its `ctest` (1 test) passes; ASan + UBSan on that test: clean.
- clang `-Werror`: fails on three counts. Two are portability bugs: `compat.h` uses `clock_gettime` /
  `CLOCK_MONOTONIC` under `-std=c11` without `_POSIX_C_SOURCE`, and `logos_simd.c` has an unused static function
  (`zz8_enc_s`). The third, `-march=native` on this AVX10 host, is a clang quirk, not the code.
- `gf_bucket_probe.c` does not compile on gcc/Linux (`ptrdiff_t` without `<stddef.h>`).
- TSan: 27 reports, all across an OpenMP region's join (write in `_omp_fn`, read after the region); consistent with
  false positives from an uninstrumented libgomp, not confirmed.
- Its docs cite `code/codec/...` paths; the code is in `logos_codec/`. Its probe inputs point to a private Windows path.

**Whole-codec comparison** (30 frames, 4:4:4, 4 threads, all round trips byte-exact):

| clip | v6.3 best N | logos_pack | v6.3 / logos_pack size | encode s v6.3 N32 / logos_pack |
|---|---|---|---|---|
| sc (screen) | 26.70 MB | 14.71 MB | 1.81× | 0.45 / 3.27 |
| mc3 (game) | 11.39 MB | 4.01 MB | 2.84× | 0.33 / 2.19 |
| csgo (game) | 118.28 MB | 69.90 MB | 1.69× | 1.17 / 8.51 |
| bbb (animation) | 5.52 MB | 3.35 MB | 1.65× | 0.28 / 1.06 |
| ducks (camera) | 47.59 MB | 43.52 MB | 1.09× | 0.50 / 3.17 |

Decode wall time (including writing the raw output) is at parity (0.2–0.9 s either way; run-to-run spread is about as
large as the gap). v6.3 encodes 4–7× faster and is 1.1–2.8× larger: a fast-encode design, not a size or decode win.
Its own head-to-head table agrees (larger than FFV1 on natural content, e.g. MINECRAFT 20.7 vs 13.1 MiB).

**Odd-width GF(8)/GF(32) quotient bucketing** (its newest probe, run on frame-0 luma of the same clips, filled into
its 5 slots): its best scheme on every clip is plain MED + Rice; the GF(32) / Can16 buckets add 0–8.9 KB (0–1.5% of
that size, 0 on two clips). Against real coders on the same luma frames, in bits per pixel:

| clip | gem best (MED + Rice + GF32) | logos_pack | FFV1 level 3 |
|---|---|---|---|
| sc | 3.88 | 3.43 | 3.50 |
| mc3 | 2.30 | 1.56 | 1.62 |
| csgo | 5.09 | 4.69 | 5.05 |
| bbb | 1.92 | 1.60 | 1.50 |
| ducks | 4.78 | 4.65 | 5.05 |

Its "% saved" figures are against raw bits, not against a real coder; against one they are 3–47% behind logos_pack.
Nothing to take from the bucketing.

**Rectangular partitions: already measured here (§65), correction.** An earlier draft of this section listed them
as untested. They were probed in §65 (`LP_RTPROBE`, `results/rect_probe.txt`, 17 clips): halves 16×8 / 8×16 give −0.14%
on real clips, all shapes −0.39%, nearly all of it on motion edges of synthetic clips. The two-part cut it pointed at is
covered by the mask split (§67). The −9 to −13% that `gem` reports is an intra gain inside a codec 1.1–2.8× larger;
in logos_pack's inter coding the same shapes are worth well under 1%. Nothing from `gem` is open here.

## 84. Probe code removed from the release source

Rule: a probe leaves `src/` once it has produced its result (spec section + results file). Removed from
`src/logos_pack.c` (4,892 → 4,471 lines, −421): the analysis-only compile switches `LP_PTPROBE` (8×8 partitions, §60),
`LP_RTPROBE` (rectangular partitions, §65), `LP_SHPROBE` (shape families, §66), `LP_IBCPROBE` / `LP_IBCLOG` (intra block
copy, §59), `LP_DUMP` (payload dump, entropy-context probes) and `LP_HDUMP` (skip-map and header dumps, §52, §61). None
was compiled into a normal build. Their code is in git history (`logos_pack/src/logos_pack.c` at d643dd8) and in the
saved versions under `tests/bench/versions/`.

Kept, because they are not probes: tuning constants that the tuning matrix still compiles variants of
(`scripts/tune_variants.txt`: `MREF_FORCE`, `LP_QFILT`, gate constants), encoder ablation switches of built features
(`LP_VIDX`, `LP_SUBPEL`, `LP_GCACHE`, `LP_MREF`), and `PC_PROBE` / `MREF_PROBE`, which are gate cadences in the
encoder, not analysis code.

Check before the push: encoded bytes and decoded output identical before and after on 8 clips (sc, mc3, csgo, bbb,
ducks 8-bit; smithy, nocturne, sparkselevator 10-bit; 20 frames, 1 and 4 threads); gcc and clang `-Wall -Wextra
-Werror` clean; ctest 3/3; full hard-test suite (sanitizers, fuzz, TSan, thread and compiler identity) rerun.

## 85. The test app made usable and tested end to end; long runs; Windows paths of the CLI

**One-command start.** `python3 web/server.py --open` (from `logos_pack/`) finds the `lgf` CLI under `build/` (any
CMake generator: `lgf`, `lgf.exe`, `Release/lgf.exe`), builds it with CMake when missing, starts the server and opens
the test window. A taken port gives a one-line message instead of a traceback. Checked from a checkout with no
`build/` folder.

**Bugs found by the new end-to-end test, fixed.**
- File names with markup ran as HTML in the job list (`innerHTML` with the decoded name): a file named
  `<img src=x onerror=…>.mp4` executed script in the test window. Names and tool messages (ffmpeg errors) are now
  escaped wherever they enter HTML.
- Long non-ASCII names broke the job list. The page cut the URI-encoded name at 200 characters, which can split a
  `%XX` escape; `decodeURIComponent` then threw and the whole list failed to render. The page now cuts the name
  before encoding (whole characters), the server stores one canonical encoding, and decoding cannot throw.
- Download names came out percent-encoded (`vid%C3%A9o.lgf`). Now RFC 6266: an ASCII fallback plus
  `filename*=UTF-8''…`.
All three were reproduced against the old code by the test first (3 FAIL), then fixed (38 PASS).

**End-to-end test** (`web/tests/test_app.py`, also `ctest -L app`; 38 checks, about 20 s). Generates its inputs with
ffmpeg (H.264 4:2:0, RGB, 10-bit 4:2:0, 12-bit, gray, a PNG still, a non-video file, a hostile name) and runs its own
server. Server: pages, COOP/COEP, wasm MIME type, no path escape, upload and probe, encode + verify per format,
12-bit refusal and the 8-bit option, FFV1 / x264 comparison, Range requests (header, suffix), download (re-verified
against the source), job events, concurrent encode refused (409), jobs kept across a restart, delete. node: the
WebAssembly decoder against the native one, every frame of 8-bit YUV, RGB, gray and 10-bit (rounded to 8 as the
player shows it). Chromium (node playwright): the test window driven as a user, the player playing the job to the
end (60 frames, WebGL, 4 decoder threads, 0 stalls), seeks compared pixel for pixel with the native decoder in
WebGL, the 2D canvas and one-thread mode, a damaged file resuming at the next keyframe, the hostile name shown as
text. Optional parts are SKIP where node or playwright are missing.

**Long runs (PREFLIGHT C4).** The `.lgf` container has had keyframes since P1 (`--key auto`: byte-budgeted, 1–10 s
apart; the decoder resets at each one), so a damaged frame costs at most the rest of its segment; the open part was
length. `docs/bench/scripts/long_run.py` + `long_check.js`, `results/long_runs.jsonl`, 4 threads:

| input | frames | encode fps | encode memory | verify | decode fps | decoder memory | keyframes | WebAssembly: all frames / seeks / damage |
|---|---|---|---|---|---|---|---|---|
| real camera 720p50 4:2:0, 4 sequences joined (Xiph park_joy, old_town_cross, ducks_take_off, in_to_tree) | 2000 | 10.3 | 258.5 MiB, flat | exact | 82.4 | 187.4 MiB, flat | 40, 1.0 s apart, 2.4% of bytes | identical / 40 identical / 3 detected, resumed identical |
| synthetic 720p60 4:2:0 (testsrc2 through H.264) | 3600 | 30.7 | 168.9 MiB, flat | exact | 348.8 | 105.5 MiB, flat | 60, 1.0 s apart, 2.2% | identical / 60 identical / 3 detected, resumed identical |
| synthetic 360p30 10-bit 4:2:0 with noise | 1200 | 20.2 | 68.9 MiB, flat | exact | 181.9 | 56.6 MiB, flat | 40, 1.0 s apart, 3.6% | (10-bit: compared in the app test) |

Memory is sampled every 0.2 s: it reaches its level within the first keyframe interval and stays there (25 / 50 /
75 % / end identical), so no state grows with length. The WebAssembly heap peaks at about 306 MiB at 720p (the tile
store and panel). Damage: 16 bit flips in each of 3 frames between keyframes; each is caught by its CRC, the frames
up to the next keyframe are skipped (147 and 177 frames, at most 1 s each) and every later picture is identical to
the native decode of the intact file. On these inputs `--key auto` always lands at the 1 s floor: keyframes are cheap
on camera and on synthetic content (2–4% of the bytes), so the 10× budget is reached within a second.

**Windows paths of the CLI.** Read for the first time against a Windows toolchain (MinGW-w64 13, `-Werror`), three
defects, all in `tools/lgf.c`, none in the codec:
- ffmpeg / ffprobe were started through `_popen`, i.e. `cmd.exe /c`. A command line with more than two quotes loses
  its first and last quote there, so `"ffprobe" "-v" … "path"` breaks; cmd also expands `%VAR%` inside quotes. Now
  `CreateProcess` with a pipe and no shell; each argument is quoted by the C runtime's rules (backslashes before a
  quote doubled, quotes escaped). Round trip checked on Linux: the quoting function's output parsed back by the
  runtime's argv rules gives the original arguments for 2002 argument lists (random strings of backslashes, quotes,
  spaces, tabs, `%`, `&`, `^`, empty arguments): 0 mismatches.
- `-` as output (raw frames or an `.lgf` on stdout, which the test app pipes into FFV1 / x264) was in text mode:
  every 0x0A byte would gain a 0x0D. stdin and stdout are now binary.
- `timespec_get` is missing from MinGW's default runtime; the clock is now `QueryPerformanceCounter` on Windows and
  `CLOCK_MONOTONIC` elsewhere.
The CLI and the three unit tests now build with MinGW `-Werror`. They have not been run on Windows: Wine aborts at
start in this container (glibc `free(): invalid pointer` before any Windows code runs, also for a hello-world). A run
of `web/tests/test_app.py` on a Windows machine is the remaining check.

Not done in this step, with reasons: C12 (planar encoder speed) changes encoder decisions and needs the full size
matrix again; 5.3 (batch path) is a decision between making it reachable and removing it (AUDIT_V1 5.3); E3 (freeze)
waits for both.
