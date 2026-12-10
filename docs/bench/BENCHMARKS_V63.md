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
