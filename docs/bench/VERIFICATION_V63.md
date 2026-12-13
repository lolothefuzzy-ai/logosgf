# LOGOS v6.3 Lossless Verification Report

> **Version Branch:** `v6.3-lossless-verification` (local) · upstream `gem` (synced with `origin/main` through Spec §83 `d643dd8`).
> **Note:** Separate verification document; does not modify existing READMEs or protocol docs.

## Verification Stack Summary (All Checks Run After Latest C11 Edit)

1. **Zero-Warning Build & `ctest` Core Suite** (`logos_codec/build.bat` / CMake `-std=c11`):
   - **Windows MSVC Verified:** MSVC 2022 (`cl.exe` 19.44) with `/O2 /W4 /WX /arch:AVX2 /openmp /std:c11` — **0 warnings**.
   - **Linux GCC/Clang C11 Portability Fixes Applied:** Added `_POSIX_C_SOURCE=200809L` in [CMakeLists.txt](../../logos_codec/CMakeLists.txt) and [compat.h](../../logos_codec/src/core/compat.h) for `clock_gettime`, wrapped scalar-only `zz8_enc_s` in `#if !defined(__AVX2__)` inside [logos_simd.c](../../logos_codec/src/core/logos_simd.c) to satisfy Clang `-Werror,-Wunused-function`, added `LOGOS_ARCH_FLAGS` + `check_c_compiler_flag` fallback for VM `-march=native` failures (e.g. `-DLOGOS_ARCH_FLAGS=-march=x86-64-v3`), and added `<stddef.h>` in probe C files for `ptrdiff_t`. Note: GCC/Clang Linux builds + sanitizers (`ASan`/`UBSan` clean on `logos_codec` per external check; `TSan` reported uninstrumented `libgomp` OpenMP join-barrier noise) should be re-run on Linux to confirm these fixes end-to-end.
   - Targets built on Windows with **0 warnings**: `logos_core.lib`, `logos_core_shared.dll`, `logos-cli.exe`, `test_core_primitives.exe`.
   - `ctest --output-on-failure`: **`core_primitives_and_protocol` PASSED (`0.09 sec`)** — covers bitstream (`bswap64` word-refill + batched Rice), GF(4)/GF(8)/GF(16)/SWAR, spatial predictors, AVX2 `mixed16`/`32` & `BGRA` & `GMV_DELTA` & `GF16 FEC` parity vs. scalar, 1D adaptive `D0-D3` (`'DF'`), `.logos` (`'LGOS'`) 24B wrap/unwrap + CRC/truncation rejection, `.lgs` crash recovery, `LTP-RS`, Quad-GF, `STRIDE2`/`16`/`LZ_LITE`/CSPRNG noise, and `PCM16`.

2. **CLI Multi-Format, Async Pipeline, LTP-RS FEC, & FFmpeg Binary Pipe Suite** (`logos_codec/tests/run_suite.py`, `OMP_WAIT_POLICY=PASSIVE`):
   - **Edge-Case Async Refcounting & Ring Wraparound Stress (`6/6`):** `nf ∈ {1, 2, 3, 7, 33, 40}`, `W ∈ {4, 8}`, `keyint ∈ {1, 3, 10, 120}` — all **`SHA-256 EXACT`** (up to `6,037.6 fps` enc / `6,112.0 fps` dec).
   - **Sync (`4T`) vs. Async Pipeline (`W=4`, `W=8`) Multi-Format Matrix (`14/14`):** `1080p_NV12_PanHUD_40f` (up to `280.6 fps` enc / `159.6 fps` sync dec), `1080p_NV12_NoisyPan_20f`, `1080p_BGRA32_Alpha_16f` (`88.38x`), `1080p_I444_UI_16f` (`1534.98x`, `276.9 fps` enc / `247.5 fps` dec), `720p_RGB24_UI_40f` (`699.3 fps` sync dec), `480p_CSPRNG_Floor_10f` (`-0.06%`, `1.00x`) — all **`SHA-256 EXACT`**.
   - **LTP-RS GF(16) Cauchy FEC (`logos-cli ltp-bench`):** `RS(9,8)` (`387.6/387.6 MB/s` TX/RX), `RS(10,8)` (`30/40` frames intact, `324` packets healed, `354.4/357.9 MB/s`), `RS(11,8)` (`30/40`, `340` packets healed).
   - **FFmpeg 1080p30f NV12 Binary Pipe (`testsrc2`):** `88.99 MiB → 4.47 MiB` (`+94.97%`, `19.90x`), `305.7 fps` enc, `90.7 fps` dec — **`SHA-256 EXACT`**.

3. **Odd / Non-Aligned Dimension Lossless Fix & Verification (`verify_lossless_extra.py`):**
   - **Real bug caught & fixed during verification:** `logos62_frame_raw_bytes` previously returned `px + px / 2u` for odd `NV12`/`I420` dimensions, under-allocating by `835` bytes on `1077×591` (`ceil(W/2) * ceil(H/2) * 2 != (W*H)/2`). Fixed in [codec_v62.c](../../logos_codec/src/core/codec_v62.c) (`px + 2 * ((W+1)/2) * ((H+1)/2)`).
   - **Post-fix Odd/Non-Aligned Dimension Sweep (`14/14`):** Keyframe + P-frame round-trips for `(17×19 RGB24)`, `(1366×645 RGB24)`, `(1366×645 BGRX32)`, `(751×999 BGRA32)`, `(1077×591 NV12)`, `(1078×587 I420)`, `(333×555 I444)` at both `N=16` (`GF=ON`) and `N=32` (`GF=OFF`) — **14/14 `SHA-256 EXACT`**.
   - **Truncation & Fuzz Safety:** `80` truncated frame bitstreams and `100` random/corrupted `1D`/`DF` payloads rejected cleanly (`0` crashes).

4. **Decoupled `.logos` Harness End-to-End Check (`verify_harness.py`):**
   - `ui_dashboard.png` (`+98.16%`), `noisy_photo.png` (`+38.58%`), `telemetry_16b.bin` (`+42.09%`), `telemetry_16b.bin diff1d` (`-0.18%`), `csprng_blob.bin` (`-0.20%`) — encode to disk `.logos` followed by zero-shared-state `/api/decode`: **5/5 `SHA-256 EXACT`**.

5. **Dataset Integrity Audit:**
   - [data/matrix_results.json](data/matrix_results.json): `22` clips, `116` codec runs (`SHA-256 EXACT`), `16` C11 Rectangular-vs-Square GF checks (`memcmp` exact).
   - [data/head_to_head_results.json](data/head_to_head_results.json): `60/60` (`6` uncompressed AOM CTC / Xiph Derf clips × `10` codecs) verified `SHA-256 EXACT`.

6. **Odd-Width Bit-Grid Quotient Bucketing Verification (`collect_gf32_buckets.py`):**
   - Compiled & ran [gf_bucket_probe.c](scripts_v63/gf_bucket_probe.c), [gf_width_and_subsampling_probe.c](scripts_v63/gf_width_and_subsampling_probe.c), and [gf_native16_integration_probe.c](scripts_v63/gf_native16_integration_probe.c) under MSVC C11 (`/O2 /W4 /WX /std:c11`, `0` warnings).
   - Verified `100%` `memcmp == 0` active-bucket encode/decode round-trips, `Can4`/`Can16`/`Can10`/`3-Orbit` table bijections, exact disjointness (`hit[i] == 1`) of the `20×20` `5-Cross` lattice tiling, and emitted [data/gf32_bucket_results.json](data/gf32_bucket_results.json).
   - Synced `gem` branch cleanly with `origin/main` (`d643dd8`, Spec §68–§83) with `0` overlapping files or conflicts.

7. **Directive 9 Cleanup Pass & `gem` vs. `main` (`logos_pack`) Verification:**
   - Trimmed `logos_codec/` from `7,319` to `7,121` C11 lines (`-198` lines net) with `0` MSVC `/W4 /WX` warnings and strict C11 GCC/Clang guard compliance (`__builtin_bswap32`/`__builtin_bswap64` in `compat.h`, zero unused statics).
   - Verified `15/15` compressed frame streams (`5` public clips × `N32_1T`, `N32_4T`, `N16_4T_GF`) remained **100% bit-identical (`0 B` delta)** BEFORE vs. AFTER cleanup (`+16.6%` to `+52.4%` decode gain, `+6.2%` to `+28.6%` encode gain; [data/cleanup_ab_results.json](data/cleanup_ab_results.json)).
   - Built `main`'s `logos_pack/` (`lgf.exe`, unmodified upstream source, Windows MSVC scratch shim, `3/3` `ctest` passing: `pack_roundtrip`, `lgf_container`, `lowpair4`) and ran [bench_gem_vs_main.py](scripts_v63/bench_gem_vs_main.py) across `7` uncompressed public clips × `6` codec modes: **42/42 runs verified `SHA-256 EXACT`** ([data/gem_vs_main_results.json](data/gem_vs_main_results.json)).
