# LOGOS v6.3 Standalone Codec & Verification Extension (`gem` Branch)

> Kept separate from root [README.md](../README.md), [docs/README.md](README.md), and [logos_pack/](../logos_pack/).

## Added Directories & Documents

- **`logos_codec/`** — Standalone zero-external-dependency C11 codec (`v1.0` bitstream / `v6.3` L1D-locked engine):
  - `include/`: `logos_codec.h`, `logos_container.h` (`.lgs` crash-safe + `.logos` 24B `LGOS` CRC32 wrapper), `logos_transport.h` (`LTP-RS` GF(16) Cauchy FEC)
  - `src/core/`: `bitstream.h`, `compat.h`, `gf_math.c/.h` (`384 B` static LUT + `0 B` SWAR `GF(2)`/`GF(4)`), `predictors.h`, `tile_fold.c/.h` (Quad-GF + Gray-Code on `0xD1`), `ibc_frame.c/.h` (`8x8` IBC + sub-grid probes, `0 B` dec LUT), `logos_simd.c/.h` (AVX2 `mixed16`/`32`, `BGRA`, `vpshufb` `GF16` FEC, SWAR inverse Gray), `diff_fold.c/.h` (1D `D0-D3` `'DF'` + 2D differentials), `codec_buffer.c` (`STRIDE2/4/16`, `LZ_LITE`, `PCM16`), `codec_v62.c/.h`
  - `src/container/lgs.c`, `src/transport/ltp_rs.c`
  - `tools/`: `logos_cli.c`, `test_harness_server.py`, decoupled `ui/encode.html` & `ui/decode.html`
  - `tests/` & `test_inputs/`: `test_core_primitives.c`, `run_suite.py`, sample PNG/binary inputs
- **`docs/bench/`** — Verified benchmarks, SVG charts, and interactive comparison viewer:
  - [BENCHMARKS_V63.md](bench/BENCHMARKS_V63.md) — Tuning matrix, frontier head-to-head comparison (`UtVideo`, `MagicYUV`, `FFV1`, `x264`, `x265`, `AV1`), Rectangular GF, Odd-Width GF(8)/GF(32), Directive 9 cleanup A/B, and direct `gem` vs. `main` (`logos_pack`) benchmarks
  - [VERIFICATION_V63.md](bench/VERIFICATION_V63.md) — Full lossless `SHA-256` & fuzzing verification record
  - [viewer.html](bench/viewer.html) — Self-contained interactive viewer (Pareto scatter, heatmaps, Codec A-vs-B comparator, Rect-GF breakdown, Odd-Width GF8/GF32 quotient explorer, `Gem vs. Main` & Cleanup A/B panel, side-by-side SVG chart gallery)
  - `charts/`: `pareto_speed_vs_size.svg`, `head_to_head_comparison.svg`, `rect_vs_square_gf.svg`, `odd_width_gf32_bucketing.svg`, `gem_vs_main_comparison.svg`
  - `data/`: `matrix_results.json`, `head_to_head_results.json`, `gf32_bucket_results.json`, `cleanup_ab_results.json`, `gem_vs_main_results.json`
  - `scripts_v63/`: Reproducible matrix, head-to-head, `bench_gem_vs_main.py`, Rectangular-GF (`rect_gf_bench.c`), Odd-Width Quotient (`gf_bucket_probe.c`, `gf_width_and_subsampling_probe.c`, `gf_native16_integration_probe.c`, `collect_gf32_buckets.py`), and verification scripts

## Build & Verify `logos_codec/`

```powershell
# Windows (MSVC 2022 + Ninja)
cd logos_codec
.\build.bat
```

```bash
# Linux / macOS (GCC / Clang)
cmake -S logos_codec -B logos_codec/build -G Ninja
cmake --build logos_codec/build
ctest --test-dir logos_codec/build --output-on-failure
OMP_WAIT_POLICY=PASSIVE python3 logos_codec/tests/run_suite.py
```
