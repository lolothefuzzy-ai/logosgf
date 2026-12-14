# logos_pack

Lossless 8-bit and 10-bit video codec in C11 (RGB, YUV 4:2:0 / 4:2:2 / 4:4:4, gray; 10-bit YUV and gray): reference encoder and decoder. Bitstream 10 is unreleased, so the format can still
change. Current source: v10mask ([VERSIONS.md](tests/bench/VERSIONS.md)).

- Results: [tests/bench/RESULTS.md](tests/bench/RESULTS.md). Interactive view: `tests/bench/dashboard.html`.
- Why each feature exists, what it costs, verdict: [AUDIT_V1.md](AUDIT_V1.md).
- Open items before release: [PREFLIGHT.md](PREFLIGHT.md).
- Design notes and measurements: `LOGOS_core_spec.md` (§ numbers below).
- Try it on your own videos: `lgf` CLI and the local test window / browser player in [web/](web/README.md). Videos
  are stored in their own pixel format (YUV 4:2:0 / 4:2:2 / 4:4:4, gray or RGB; `.lgf` v2, `include/lgf.h`); 10-bit YUV and gray at all 10 bits (`.lgf` v4; v3 files still decode).

## Design

Each frame is cut into 16×16 tiles. One header per tile selects how the tile is coded, so the decoder is a row loop
over tiles. Entropy tables are fixed per frame (carried forward or sent). Frames split into independent slices that
both sides code on parallel threads.

| mechanism | what it does | spec |
|---|---|---|
| Residual operators | MED, LEFT, TSUB or TXOR per tile; R and B optionally predicted from G | §11–14 |
| Payload | Each residual is split into a bit-length symbol (rANS, heat × base-channel context) and raw low bits; symbol LUT, 16-bit refill | §25, §48 |
| Motion | Two global vectors per frame (row/column projection plus phase correlation), candidate copies, explicit vectors (AVX2 SAD search), quarter-pel with a bilinear or bicubic filter per tile | §46, §48 |
| Tile history | Content-addressed store of past tiles (default 2^17). A tile that returns costs 3 B | §35, §39 |
| Multi-reference panel | Explicit vectors may reference t-2 … t-17. An encoder gate keeps the panel live only while the bytes it saves outweigh the decode time it adds. Depth is capped by a 128 MiB budget (floor 4) | §49, §57, §64 |
| Value map | Channels with ≤ 232 values are coded as ranks; kept only if a keyframe trial wins | §48 |
| Skip map | Coded with 3 contexts and binary rANS | §52 |
| Intra block copy (0xB_) | Exact 16×16 copy from the already-decoded part of the frame | §59 |
| Split tile (0x9_) | Four 8×8 quarters, each from t-1, a panel frame or the current frame, then one residual | §60 |
| Mask split | A split tile with two sources and a 16-bit mask over its 4×4 blocks | §67 |
| Header coding | Vectors as a move-to-front index; header nibbles rANS-coded in 66 contexts | §61 |
| Integrity | CRC-32C per frame. A bad frame is rejected before it changes decoder state | §46, §48 |
| Native layouts (`.lgf` v2) | The container stores the source's pixel format: planar YUV as a luma and a chroma stream, 4:4:4 as U,Y,V, gray; colour tags kept; the player converts for display only | §68, §71 |
| 10-bit (`.lgf` v3) | Top 8 bits through this codec; the low 2 bits as one 4-symbol state, adaptive range coder, table keyed by tile activity × previous-frame pair × relative state (`src/lowpair.c`); "low pair unchanged" tile flag; raw fallback per plane | §69, §72, §73 |
| 10-bit decode (`.lgf` v4) | Static low-pair tables per context (compact table records, chosen per frame), speculative next contexts, 8×8 kernel tiles (zero / previous frame / top 8 bits >> 6), planes in bands that decode on worker threads, base of frame t+1 decoded while the low pair of t decodes (`src/lowpair4.c`, `lgf_codec_push`); v3 files still decode | §74–77 |
| Decoder speed (S1) | Slice jobs write the output planes; tile-store update in parallel passes, in huge pages; SIMD reconstruction; the symbol table rewritten only where it changed. No format change, output identical | §78 |
| Memory cap | Counted decoder allocations against `mem_limit` (default 1 GiB); `LP_E_MEMLIMIT` instead of allocating. `lp_decode_mem` / `lp_frame_info` size a stream first | §62 |
| Frame-parallel batches | `lp_encode_frames` / `lp_decode_frames`. Runs only with history and panel off (AUDIT_V1 5.3) | §29–34 |
| Encoder speed | Cost cache for the G channel; `fast = 1` preset | RESULTS § V1 |

V1 preset (≤ 1080p): `hist 17, panel 16, vmap 0 (trial), mem_limit 1 GiB, auto slices`. Fast: `fast = 1` (+0.8% size,
about a third less encode time).

## Build and run

    cmake -S . -B build -G Ninja && cmake --build build && ctest --test-dir build

Windows: clang-cl or MSVC (the CMake file adds /arch:AVX2), or MinGW-w64. Slice threads need pthreads: MinGW-w64
with winpthreads has them; an MSVC build without pthreads decodes on one thread (same output). The Windows code paths
of the `lgf` CLI (child processes without a shell, binary stdout) build cleanly with MinGW `-Werror`; they have not
yet been run on Windows (spec §85).

`ctest` runs the unit tests and, where Python 3 and ffmpeg are found, the app end to end (`web/tests/test_app.py`).
Try the codec on your own videos: `python3 web/server.py --open` ([web/README.md](web/README.md)).

    ffmpeg -i clip.mkv -frames:v 120 -f rawvideo -pix_fmt rgb24 clip.rgb
    build/lp_bench clip.rgb 1920 1080

Threads: `LP_ETHREADS=4 LP_THREADS=4`. Slices: `LP_SLICES=n`. Several streams at once:
`build/lp_multi clip.rgb W H frames streams threads_per_stream`. Benchmarks, stress suite and charts:
[tests/bench](tests/bench/README.md).
