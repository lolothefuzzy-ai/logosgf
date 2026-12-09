# logos_pack (v0.10-dev reference; bitstream version 10, unreleased)

**Status:** research codec. This repository holds the documentation only for now; the source (C, CMake) follows
once testing is complete. Paths such as `src/`, `include/`, `tests/` and `build/` refer to the source tree. The format is not frozen: bitstream 10 still changes without a version bump until release. Current
source = v10split ([version history](docs/bench/VERSIONS.md): what is in use, what is a benchmark anchor, what is archived
research). Open items before release: [PREFLIGHT.md](docs/PREFLIGHT.md).

Header-shaped tile packages for lossless video. The tile header byte chooses the residual operator
(MED / LEFT / TSUB / TXOR, optional cross-channel) or a motion mode: two global vectors per frame,
merge-style candidate copies, explicit vectors (AVX2 SAD diamond search). v0.7 payload: each residual
value is split MSB/LSB: its bit-length symbol is rANS-coded in a heat x base-channel context, the low bits go raw. The encoder's
mode search uses the same cost model. The design is decode-first: tables are fixed per frame (carried
or sent by the encoder), and frames are split into independent slices that encoder and decoder code on
parallel threads (`lp_config.threads`; `LP_ETHREADS=4 LP_THREADS=4 build/lp_bench ...`, `LP_SLICES=n`
overrides the slice count). Contexts are independent, so several input streams can be coded at once:
`build/lp_multi clip.rgb W H frames streams threads_per_stream` reports aggregate throughput (stream
parallelism scales better than slices). See [docs/LOGOS_core_spec.md](docs/LOGOS_core_spec.md) §11–14, §25, §29–35, §39, §46.

Frame-parallel mode (v0.8, `lp_encode_frames` / `lp_decode_frames`): a single stream is split in time
instead of space. Lossless means the encoder's reference is the previous *input* frame, so frames are
analysed independently; a frame's symbol counts join the carried model 4 frames late (LP_DELAY, cost
<= 0.3%), so 5 frames entropy-code at once; the decoder schedules entropy tasks and reconstruction row
chunks as a dataflow graph (row r of frame i runs once the reference rows it reads exist). Use with
`slices = 1` (best ratio). Bench: `LP_SLICES=1 LP_BATCH=120 LP_ETHREADS=4 LP_THREADS=4 build/lp_bench ...`.

Tile history (v0.9, `lp_config.hist = 17` → store of 2^17 tiles = 96 MiB; `LP_HIST=17 build/lp_bench ...`):
both sides keep a content-addressed store of the tiles of past frames (changed tiles only; a repeat moves
to the head, oldest evicted, emptied on key frames). Tile kind 7 HIST copies a store slot (3-byte entry),
so content that comes back after other content (UI states, windows, scrolled-away pages, revisited game
areas) costs 3 bytes and decodes as a memcpy. The encoder verifies matches byte for byte. Frames of
content that never repeats skip the store update (header flag) to keep decode cost at zero. With history
on, batch calls code frame by frame. Spec §35, §39.

Global vectors (v0.10-dev, encoder only, bitstream unchanged): G0/G1 are chosen among the row/column projection
vector, the previous frame's dominant vector and the strongest phase-correlation peaks (G channel decimated, Hann
window, FFT up to 512x512, each peak refined at full resolution by an exhaustive +-d window on sampled changed tiles).
It finds fast motion far outside the explicit search (e.g. +-150 px layers, (-130,+5) grainy pans) at about 10 ms per
1080p frame; `lp_config.no_pcorr = 1` restores the v0.9 choice. Spec §46.

Since v0.10 (bitstream 10, spec §48–59):
- **Per-frame CRC-32C**, value map (channels with ≤ 232 values coded as ranks), quarter-pel motion with a bilinear or
  bicubic filter chosen per tile, decoder symbol LUT with 16-bit rANS refill (v0.10 release candidate).
- **Multi-reference panel** (`lp_config.panel`, default 16 frames): explicit-vector tiles may predict from t-2 ..
  t-(P+1). An encoder gate keeps the panel live only while the bytes it saves outweigh the decode time it adds.
- **Coded skip map**: 3 contexts (left, above, previous frame), a 6-bit probability address per context, binary rANS.
- **Intra block copy** (header 0xB_, 4 B): a tile copied exactly from the already decoded part of the same frame, from
  any slice above (repeated text, UI, tiled patterns). Screen text −14%, desktop −6.5%, camera footage unchanged;
  decoding gets cheaper where it is used. The encoder builds its block index only while copies pay (spec §59).
- **Split tile** (header 0x9_, 2–18 B): four 8×8 quarters, each predicted from t-1, a panel frame or the current frame
  (an intra copy), then one 16×16 residual. Layer edges, sprites, scrolling panes and text: text_scroll −26%, shake −13%,
  parallax3 −9.3%, mc3 −2.4%, hgame −2.0%; 52-clip geomean −2.2%. Encoder +14…+18%, decoder flat or cheaper (spec §60).
- Results since v0.10 and the tuning matrix (tuned vs held-out clips): [RESULTS.md](docs/bench/RESULTS.md).

Benchmarks, stress suite and charts: [docs/bench](docs/bench/README.md), findings in
[docs/bench/RESULTS.md](docs/bench/RESULTS.md).

Build (Linux/macOS):

    cmake -S . -B build -G Ninja && cmake --build build && ctest --test-dir build

Windows: use clang-cl or the MSVC toolchain (the CMake file adds /arch:AVX2).

Benchmark on raw RGB24 frames:

    ffmpeg -i clip.mkv -frames:v 120 -f rawvideo -pix_fmt rgb24 clip.rgb
    build/lp_bench clip.rgb 1920 1080

License: [LICENSE](LICENSE).

## Codec source (V1)

The reference codec is in [`logos_pack/`](logos_pack/README.md) (C11, CMake):

    cmake -S logos_pack -B build && cmake --build build && ctest --test-dir build

- V1 scope and preset: ≤ 1080p; [results](logos_pack/tests/bench/RESULTS.md).
- Why each feature exists: [AUDIT_V1.md](logos_pack/AUDIT_V1.md).
- Format: [spec](docs/LOGOS_core_spec.md) §61–63.
- Bitstream 10 is unreleased and can still change.
