# LOGOS v6.3 Benchmarks, Frontier Head-to-Head, & Rectangular GF Analysis

> **Note:** Standalone benchmark documentation kept separate from READMEs and protocol docs. All metrics were measured on `AVX2` (`OMP_WAIT_POLICY=PASSIVE`) and verified **100% SHA-256 / memcmp bit-exact**.
> Open [viewer.html](viewer.html) locally in any browser for the interactive Pareto scatter, Heatmaps, Codec A-vs-B Head-to-Head comparator, and Side-by-Side SVG chart gallery.

## 1. Testing Graphs

### Speed vs. Lossless Compression Pareto Frontier (22 Clips, 116 Runs)
![Pareto Speed vs Size](charts/pareto_speed_vs_size.svg)

### Frontier Lossless Codec Head-to-Head (AOM CTC & Xiph Derf)
![Head-to-Head Comparison](charts/head_to_head_comparison.svg)

### Rectangular GF (`R×C`) vs. Square-Only GF (`16×16` + `4×8×8`)
![Rectangular vs Square GF](charts/rect_vs_square_gf.svg)

### Odd-Width Bit-Grid Subsampling (`3`-Bit `GF(8)` / `5`-Bit `GF(32)`) & Quotient Bucketing
![Odd-Width GF8/GF32 Bucketing](charts/odd_width_gf32_bucketing.svg)

---

## 2. Frontier Lossless Codec Head-to-Head Summary (Uncompressed Sequences, 4 Threads)

Raw data: [data/head_to_head_results.json](data/head_to_head_results.json). Every reported codec run verified **SHA-256 EXACT** on decode (`libaom-av1` run with `-aom-params lossless=1 -cpu-used 8 -row-mt 1`).

| Clip (`16f` Uncompressed) | LOGOS `BAL_N32` / Best `N16` | UtVideo | FFV1 (`AC`) | `x264` (`UF` / `Med`) | `x265` (`Fast`) | `AV1` (`cpu8`) |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **`Debugging_1920x1080_SCC`** (`yuv420p`) | **1.234 MiB** (+97.40%, **2,186 MB/s dec**) | 9.860 MiB (502 MB/s dec) | 2.671 MiB (200 MB/s dec) | 1.180 / 0.586 MiB | 0.877 MiB | **0.514 MiB** (92.4x) |
| **`Debugging_1920x1080_RGB`** (`rgb24`) | **2.320 MiB** (+97.56%, **2,245 MB/s dec**) | 19.497 MiB (542 MB/s dec) | 4.425 MiB (234 MB/s dec) | 2.568 / 1.459 MiB | 2.302 MiB | **1.208 MiB** (78.6x) |
| **`MobileScreen_1078x2220`** (`yuv420p`) | **2.388 MiB** (+95.64%, **1,707 MB/s dec**) | 9.753 MiB (513 MB/s dec) | 2.361 MiB (231 MB/s dec) | 0.792 / **0.271 MiB** | 0.455 MiB | 0.518 MiB |
| **`MINECRAFT_1920x1080_60`** (`yuv420p`) | 20.661 MiB (+56.47%, 363 MB/s dec) | 18.345 MiB (**513 MB/s dec**) | 13.086 MiB (109 MB/s dec) | 17.259 / **12.945 MiB** | 17.128 MiB | 16.115 MiB |
| **`NoiseOcean_1920x1080_60`** (`yuv420p`) | 8.526 MiB (+82.04%, **1,157 MB/s dec**) | 16.785 MiB (500 MB/s dec) | 12.370 MiB (116 MB/s dec) | 7.491 / 6.523 MiB | 7.946 MiB | **6.219 MiB** (7.63x) |
| **`DucksTakeOff_720p_I444`** (`yuv444p`) | 24.195 MiB (+42.65%, 336 MB/s dec) | 23.222 MiB (**450 MB/s dec**) | 22.449 MiB (72 MB/s dec) | 25.943 / 22.986 MiB | 23.496 MiB | **22.366 MiB** (1.89x) |

---

## 3. Multi-Form-Factor & Public Database Matrix Findings

Raw data: [data/matrix_results.json](data/matrix_results.json) (22 clips, 116 runs across 4K `3840×2160`, portrait `1078×2220` & `720×1280`, cinema `2048×858`, ultrawide `1680×720`, non-aligned `1280×590` & `1280×586`, square `512×512`, and `1080p`/`720p`).

- **Macro-Tile Size (`N=32` vs `N=16`) Depends on Source Structure:** On uncompressed camera/film (`CrowdRun_4K`, `Johnny`, `DucksTakeOff_I444`, `CosmosCinema`), `N=32` beats `N=16` on both size (`66.564` vs `67.930 MiB` on 4K) and decode speed (`542.1` vs `332.6 MB/s`) by amortizing tile headers. On dense UI, non-aligned visualizations (`Polyrhythm 1280×586`), and sharp motion/gameplay (`Hades`, `OBS`), `N=16` improves compression cleanly (`120.4x → 151.5x` on `Polyrhythm`).
- **Rectangular GF (`R×C`) Beats Square-Only GF (`16×16` + `4×8×8`) on All 16 Tested Planes:** Adding `{2×(8×16), 2×(16×8), 4×(4×16), 4×(16×4)}` cut Frame 0 plane size by **`-9.23%` to `-13.38%`** on public SCC clips (`Debugging`, `MobileScreen`, `Wikipedia`) and **`-1.43%` to `-4.90%`** on natural/gaming/camera clips while increasing decode speed on UI/visualizations (`480 → 503 MB/s` on `MobileRec`, `332 → 368 MB/s` on `Debugging_SCC`).
- **Next Frontier Priorities Identified From Head-to-Head Gaps:**
  1. Wire disconnected AVX2 `logos_simd_mixed16`/`mixed32` + analytical single-pass `k_est` Rice (`UtVideo`-like encode throughput).
  2. Wire Rectangular GF (`R×C`) partitions + `PAL_GF8`/`PAL_GF16` rank maps (`AV1` SCC palette parity).
  3. Enable `4:2:0` luma `8×8` IBC + 4-candidate Merge MVs (`x264`/`x265` split-layer scroll parity) + coded `SKIP` runs.

---

## 4. Odd-Width Bit-Grid Subsampling (`3`-Bit `GF(8)` & `5`-Bit `GF(32)`) + Group-Quotient Bucketing

Raw data: [data/gf32_bucket_results.json](data/gf32_bucket_results.json) (compiled live under MSVC `/O2 /W4 /WX /std:c11` via [collect_gf32_buckets.py](scripts_v63/collect_gf32_buckets.py), 100% bit-exact `memcmp == 0` verified).

- **Algebraic Foundation (`8 → 3` Orbits & `32 → Can16 = GF(16)`):** Odd bit widths (`3`, `5`) eliminate even-width Hamming weight ties so complement inversion `~x` acts freely with a unique strict majority bit `maj(x)`. Under `⟨~x, rev(x)⟩`, `GF(8)` collapses to **`3` structural transition orbits (`{000,111}`, `{010,101}`, `{edge}` = `GF(3)`)**; under `~x`, `GF(32)` collapses 2-to-1 into **`16` canonical `popcount ≤ 2` states (`Can16 = GF(16)`)** + a rank-1 `Maj` bitplane—fitting a `2 B` active-subset bitmask and reusing `GF(16)` algebra + a `16 B` `CAN16_REP` LUT (`650.2 MB/s` 1T decode).
- **Distinction vs. `main` §70 (`gf8_collapse`) & Full-Codec Context:** Spec §70 on `main` rejected collapsing 3-neighbor patterns as a context key for 10-bit low-pair adaptive arithmetic coding (`+1–4%` worse) because directional relative-state breaks complement symmetry. Applied instead to **grouped 8-bit bitplanes and vertical struct slices** (`Gray(x^(x>>1))`), odd-width quotient bucketing wins on **isolated bitplanes (`+9.62` to `+15.19 pts` over `R1-BP`)** and structured telemetry (`telemetry_16b.bin`: `36.12%` vs. `25.67%` `R1-BP`). Note that `gf_native16_integration_probe.c` tests Frame-0 single-plane (`Y`) intra `16×16` tiles only (`%` saved vs. uncompressed `8-bit` bytes; e.g. `75%` = `4.0:1`, `88.6%` = `8.8:1`): when added on top of `MED + CLZ Rice + QuadGF`, the net full-core delta is **`+0.00` to `+0.24 pts`** on these intra planes (`≤ 0.4 pts`, matching external cross-checks against `lgf`/`FFV1`), confirming its niche is isolated bitplane/struct payloads rather than replacing inter/entropy coding on camera frames.

| Clip (`Frame 0 Y` Plane) | `8×40 GRAY` `R1-BP` | `1×4 GF(16)` (`12×20`) | `1×5 GF(32)` (`8×40`) | `GF(32)→Can16+R1+Maj` (`8×40`) | Native `16×16 Gray` `R1-BP → Ranked Can16+3Orb` | Full Intra Core Net Delta (`16×16`) |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| **`Debugging_Y`** (`1920×1080`) | 68.31% | 69.45% | 72.10% | **74.01%** (`3.85x`) | `64.53% → 78.94%` (**+14.41 pts**) | **+3,803 B** (`88.58%` / `8.76x`, **+0.19 pts**) |
| **`MobileScreen_Y`** (`1078×2220`) | 67.37% | 72.44% | 73.33% | **75.01%** (`4.00x`) | `67.05% → 82.19%` (**+15.14 pts**) | **+5,679 B** (`90.23%` / `10.24x`, **+0.24 pts**) |
| **`Wikipedia_Y`** (`1920×1080`) | 54.21% | 55.76% | 58.86% | **61.21%** (`2.58x`) | `50.90% → 66.08%` (**+15.19 pts**) | **+1,829 B** (`75.15%` / `4.02x`, **+0.09 pts**) |
| **`NoiseOcean_Y`** (`1920×1080`) | 34.14% | 38.94% | 39.26% | **39.81%** (`1.66x`) | `35.61% → 45.23%` (**+9.62 pts**) | +69 B (`56.84%` / `2.32x`, +0.01 pts) |
| **`DucksTakeOff_Y`** (`1280×720`) | 7.95% | 13.17% | 14.68% | **15.30%** (`1.18x`) | `7.89% → 20.87%` (**+12.98 pts**) | +0 B (`38.32%` / `1.62x`, +0.00 pts) |
| **`telemetry_16b.bin`** (Vert col) | 25.67% (`R1`) | 34.38% (`4×1`) | 31.50% (`5×1`) | **36.12%** (`1.57x`) | — | **+10.45 pts** over `R1-BP` |
