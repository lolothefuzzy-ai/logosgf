# LOGOS app roadmap: test window and streaming player

Goal: a user-friendly program where anyone can drop in their own video, encode it to the LOGOS file type, compare it
fairly, download it, and play `.lgf` files back as they stream. Web first (local server + browser), wrapped as a
desktop app later. Decisions (Dec 2026): web first; progressive playback (not live broadcast) first; any input format
through ffmpeg.

## Feasibility, measured

The C codec compiles to WebAssembly unchanged (Emscripten, `-O3 -msimd128`, no threads): 77 KB module, bit-exact on
every clip tried. Decode speed, 30 frames, one thread:

| clip | browser (WASM) | native | WASM / native |
|---|---|---|---|
| mc3 1080p screen | 77 fps | 99 fps | 0.78 |
| bbb 1080p cg | 122 fps | 176 fps | 0.69 |
| sc 720p game | 35 fps | 51 fps | 0.68 |
| ducks 720p camera | 33 fps | 44 fps | 0.74 |
| fence_pan 360p | 213 fps | 446 fps | 0.48 |

Screen and CG content plays above real time at 1080p on one thread; camera and game content is at the real-time edge
at 720p.
These are the measurements of that time, on the machine of that time. S1 (spec §78) since made the native decoder
0.77–0.90× the time on one thread, 0.61–0.80× on four, with identical output; the WASM build was not re-timed.

Slice threads (P3.1, Dec 2026): the codec's own slice threads compiled with Emscripten pthreads (`lgfdec_mt`, needs a
cross-origin isolated page) and the CLI decoder on 4 threads. Output identical in every mode. 4-core container,
headless Chromium, whole clip:

| clip | native 1 / 2 / 4 threads | browser 1 / 4 threads |
|---|---|---|
| mc3 1080p screen (60 f) | 66 / 104 / 135 fps | 48 / 84 fps |
| ducks 720p camera (90 f) | 43 / 74 / 110 fps | 32 / 55 fps |

GPU (WebGL / WebGPU) for decoding itself: not used. rANS symbol decoding is serial within a slice, and pixel
prediction reads already-decoded neighbours, so neither maps to GPU threads; tile copies would, but they are cheap
and the frame would cross to the GPU and back. WebGL is used for drawing instead: the RGB24 frame is a texture
(no RGBA conversion; mc3 11.9 ms per frame decode + copy vs 23.6 ms with the RGBA path).

Input decoding is not the bottleneck: ffmpeg turns H.264 into RGB in 0.26 s for both ducks (90 f 720p) and mc3
(60 f 1080p), against 5.3 s and 3.3 s of LOGOS encoding (about 5–8%). The upload's decoded frames are the source
(lossless relative to them); nothing tries to undo the lossy compression.

## Gaps and what fills them

| gap | today | fill | reference systems |
|---|---|---|---|
| File type | frames are raw packets; no header, index or container (PREFLIGHT E1) | `.lgf` container: fixed header, length-prefixed frames, keyframe index at the end | IVF (minimal frame framing), Matroska Cues / MP4 `moov` (seek index), fragmented MP4 (streamable segments) |
| Seeking and joining mid-stream | **filled**: `.lgf` keyframes (`--key auto`, byte-budgeted, 1–10 s apart), index at the end; long runs tested (spec §85) | keyframe interval option (`lp_reset` every K frames; decoder already resumes at a keyframe). Size cost per interval measured below | GOP structure in every inter codec |
| Input | raw RGB only (E2) | ffmpeg decodes any format to its own pixel format on a pipe, stored without conversion (P5, done); 10-bit YUV and gray stored losslessly (P5c, done; faster decode, P5d, done) | ffmpeg CLI; FFV1 / x264 / AV1 lossless all code the source's own planes |
| Tooling | benchmarks only | `lgf` CLI: encode, decode, info, verify | `ffmpeg`, `x264` CLIs |
| Browser decode | — | WASM decoder in a Worker, frames drawn to a canvas | WebCodecs-style pipeline; hls.js / dash.js buffering model |
| Fair comparison | — | report against raw RGB and against FFV1 / x264 lossless on the same frames, not against the lossy original | our own field benchmark (RESULTS.md) |
| Audio | none | out of scope; later: pass through the source audio in a side track | Matroska tracks |

## Phases

| phase | what | done when |
|---|---|---|
| P0 | WASM feasibility | **done** (table above) |
| P1 | `.lgf` container + `lgf` CLI (encode from ffmpeg, decode, info, verify); keyframe interval; size cost per interval measured | **done**: round trips exact (raw clips, H.264 input, pipe output, FFV1 export); 300 damaged / cut files under ASan + UBSan: every damaged frame detected, no fault or leak; `test_lgf` (seek from every keyframe, cut file, bad header) |
| P2 | Test window (local web app): drag and drop a video, probe, encode with live progress, results (ratio vs raw RGB, vs FFV1 / x264 lossless, speeds, verification), download `.lgf` | **done** (`web/`): tested in Chromium on H.264 uploads (1080p screen, 720p camera). One-command start (`python3 web/server.py --open` builds the CLI on first run); automated end-to-end test `web/tests/test_app.py` (also `ctest -L app`, spec §85) |
| P3 | Streaming player: open a local or HTTP `.lgf`, decode while it downloads (Range requests), seek by the index, live stats (fps, decode ms, bitrate, stalls) | **done**: canvas identical to the source after seeks; damaged frame skips to the next keyframe. P3.1: slice threads in the browser (1.7× at 4 threads), WebGL drawing, one-thread fallback on pages without isolation. Next if needed: one decoder per keyframe segment on top; Firefox / Safari check |
| P3.2 | Browser-only intake: WebCodecs `VideoDecoder` (hardware H.264 / VP9 / AV1) to RGB, encoder in WASM; no server, no ffmpeg | open: colour conversion differs per browser (fine: the encoded frames are the reference), encoder speed in WASM to measure |
| P4 | Desktop wrap (Tauri or Electron) around P2 + P3 | one installable app per OS. Before it: a run on real Windows (the CLI's Windows paths now build with MinGW `-Werror`, argument quoting verified by round trip; not yet run there, spec §85) |
| P5 | Native colour layouts (spec §68, §71). P5a: `.lgf` v2 header carries the layout and the source's colour tags (H.273 codes); the CLI presorts by probed pixel format; the player converts YUV → RGB in the WebGL shader, display only; verify compares the native planes; the test window shows the source format and what will be stored. P5b: planes as two codec streams in the container (luma; chroma at its own size), no bitstream change. P5b′: plane mode inside the codec (vectors shared between planes, no constant channels), bitstream 11. P5c: > 8-bit samples as top 8 bits + the low pair as a context-coded 4-symbol state (spec §69, §70) | **P5a, P5b done**: 20 pixel formats verified; 0.41–0.62× the RGB path, within −1.3…+2.5% of the §68 estimate, smaller than FFV1 on native 4:2:0 on all 10 stream files; player within 1 level of zimg; encode +32% vs RGB (PREFLIGHT C12). P5b′: open (shared vectors; encode no slower than RGB). **P5c done** (spec §73): 10-bit YUV / gray lossless in `.lgf` v3, 0.93–0.94× FFV1 and 0.90–0.93× x264 in total; the browser player decodes all 10 bits and shows them rounded to 8; decode 0.35–0.45× the top-8 speed (PREFLIGHT C13). **P5d done** (spec §77): `.lgf` v4 with static low-pair tables, kernel tiles, bands on worker threads and a base / low-pair pipeline; decode 1.5–2.2× P5c at 4 threads (neon 1080p 4:4:4 28.5 fps, top 8 alone about 35), size +0.02–0.03% in total; v3 files still decode |

## Keyframe cost (measured, 120 frames, one extra keyframe per 60 / 30 frames)

| clip | every 60 | every 30 |
|---|---|---|
| hui (screen) | +18.7% | +46.8% |
| mc3 (screen) | +9.0% | +23.9% |
| scroll (screen) | +8.1% | +19.3% |
| pan | +5.8% | +18.3% |
| bbb (cg) | +5.6% | +14.1% |
| sc (game) | +0.9% | +2.9% |
| csgo (game) | +0.24% | +0.66% |
| ducks (camera) | +0.04% | +0.13% |

A fixed interval is wrong for both ends, so the default is byte-budgeted: a keyframe once the bytes since the last
one reach 10× its size, 1–10 s apart (`--key auto`).

## Uploads: what users will send

Typical uploads are H.264 / 4:2:0, converted to RGB by ffmpeg. LOGOS vs FFV1 on such frames (60–90 frames, x264
CRF 23 sources): mc3 screen 3.5× smaller, bbb cg 5.6× smaller, sc game 1.6× smaller, ducks camera 1.45× **larger**.
The camera gap (PREFLIGHT C3) is the first compression priority for the app.

## `.lgf` container (built, v1)

- Header, 64 bytes: magic `LOGOSGF\0`, format version, header size, width, height, frame-rate numerator and
  denominator, frame count (0 = unknown, streaming), keyframe interval, offset of the index (0 = none yet), flags,
  CRC of the header.
- Frame record: 4-byte size with the keyframe flag in the top bit, then the codec frame (which carries its own CRC).
- Index at the end: entries of (frame number, byte offset) for every keyframe, then a fixed trailer pointing at it,
  so a player can fetch the tail first with one Range request (as Matroska Cues). A file without an index still plays
  front to back.
- Open: whether to store per-frame timestamps (variable frame rate) or derive them from the frame rate.
