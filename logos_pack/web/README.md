# LOGOS app: test window and player

A local web app for trying LOGOS on your own videos.

- **Test window** (`/`): drop any video or image ffmpeg reads. The page shows its pixel format, bit depth and colour
  tags, and what LOGOS will store (from `lgf probe`): its own pixel format (YUV 4:2:0 for most video, 4:2:2, 4:4:4,
  gray, RGB…) and whether that is lossless. 10-bit YUV and gray are stored losslessly at 10 bits (spec §73). Options:
  layout (native, or convert to RGB) and, for sources above 8 bits, storing only the top 8 bits (not lossless; other
  depths above 8 bits, such as 12-bit or 10-bit RGB, are refused without it). It is encoded to `.lgf` with live progress, verified
  frame by frame against the source (the same pass times the decoder, with slice threads), and optionally compared
  with FFV1 and x264 lossless on exactly the samples LOGOS stored (off by default). Ratios are shown against raw
  frames in the stored format and against raw RGB. Download the `.lgf` or open it in the player.
- **Player** (`/player`): plays `.lgf` files while they download. Frames are decoded in the browser (the codec
  compiled to WebAssembly, in a Worker, with slice threads when the page is cross-origin isolated) and drawn with
  WebGL: RGB files as one texture, 1:1 (the decoder's pixels exactly); YUV files as Y, U, V textures converted in the
  shader with the file's matrix, range and chroma siting (display only; within 1 level of zimg); the format and any
  warning (truncated, converted, HDR shown without tone mapping) is shown under the video. 10-bit files are decoded in
  full (the low pairs are checked like everything else) and shown rounded to 8 bits per sample. Seeking jumps to the nearest keyframe; a
  damaged frame skips to the next keyframe. Shows decode and draw time, decode capacity against real time, stalls
  and bitrate. URL switches for comparisons: `?threads=N`, `?draw=2d`.

## Run

From `logos_pack/`:

```bash
python3 web/server.py --open
```

That is the whole start: on the first run it builds the `lgf` CLI with CMake (`build/`, any generator: `lgf`,
`lgf.exe` or `Release/lgf.exe` are found), starts the server on http://127.0.0.1:8765/ and opens it in the default
browser. Ctrl+C stops it. Windows: `py web\server.py --open`.

Needs Python 3.8+ (standard library only), ffmpeg / ffprobe on PATH, and for the first run CMake and a C compiler
(gcc, clang, or MSVC / clang-cl on Windows). Uploads and outputs go to `web/work/` (`--work DIR` to move them) and
are listed again after a restart. The server listens on 127.0.0.1 only unless `--host` says otherwise. `--port N` if
8765 is taken; `--threads N`: decoder threads for the verify pass (default: up to 4); `--lgf PATH`: a CLI built
elsewhere.

## Test

```bash
python3 web/tests/test_app.py          # or: ctest --test-dir build -L app
```

Generates its own inputs with ffmpeg (H.264 4:2:0, RGB, 10-bit, 12-bit, gray, a still image, a non-video file, a
hostile file name), starts a server on a free port with a temporary work folder, and checks: every page and route
(cross-origin isolation headers, wasm MIME type, no path escape), upload and probe, encode + verify for each format,
the 12-bit refusal and the 8-bit option, FFV1 / x264 comparison, HTTP Range requests and download (the downloaded
file verifies against the source), job events, a second encode refused while one runs, jobs kept across a restart,
delete. With node: the WebAssembly decoder against the native decoder, frame by frame. With node's `playwright`
package and its Chromium: the test window driven as a user (choose file, encode, result), the player playing the
job to the end, seeks compared pixel for pixel with the native decoder (WebGL, 2D canvas, one thread), a damaged
file resuming at the next keyframe, and the job list showing a file name with markup as plain text. Missing optional
tools are reported as SKIP. About 20 s; exit code 0 when everything passes.

The browser decoder is prebuilt in two variants with the same output: `static/lgfdec.{js,wasm}` (one thread, any
page) and `static/lgfdec_mt.{js,wasm}` (pthreads). The threaded one needs SharedArrayBuffer, which browsers give only
to cross-origin isolated pages: the server sends `Cross-Origin-Opener-Policy: same-origin` and
`Cross-Origin-Embedder-Policy: require-corp`. Served by anything else, the player falls back to one thread. Rebuild
both after codec changes with `web/wasm/build.sh` (needs Emscripten).

## Command line

The same pipeline without the browser:

```bash
build/lgf probe input.mp4                          # what encode would store (JSON)
build/lgf encode input.mp4 output.lgf --progress   # any ffmpeg input, stored in its own pixel format;
                                                   # --layout rgb, --depth8 (top 8 bits only), --key auto|0|N, --fast 1, --frames N
build/lgf info output.lgf
build/lgf verify output.lgf input.mp4              # decode and compare every frame with the source; decode speed
                                                   # (decode and verify use 4 slice threads: --threads N)
build/lgf decode output.lgf output.mkv             # back to FFV1 with the colour tags (or .yuv / .rgb raw, any ffmpeg output)
```

## Notes

- LOGOS is lossless: it stores exactly the frames ffmpeg decodes, in their own pixel format (no RGB conversion,
  which changes 24–73% of the samples and costs 39–59% in size; spec §68, §71). A lossy original (MP4, WebM) is far
  smaller than any lossless copy; the test window compares against raw frames and other lossless codecs instead.
- Keyframes (`--key auto`): one is placed when the bytes since the last keyframe reach 10× its size, 1–10 s apart,
  which keeps their cost near 10% on screen content, where a keyframe is expensive, and makes them frequent on camera
  content, where they are nearly free.
- Decode speed (headless Chromium, 4-core container; output identical in every mode):

  | clip | native 1 / 4 threads | browser 1 / 4 threads |
  |---|---|---|
  | mc3 1080p CG | 66 / 135 fps | 48 / 84 fps |
  | ducks 720p camera | 43 / 110 fps | 32 / 55 fps |

  Slices are whole tile rows (auto: 1 per 8 rows), so threads help most at 1080p and above. Next step if needed:
  one decoder per keyframe segment (frame-level parallelism on top of slices).
- Drawing: WebGL uploads the decoded picture as is; the 2D-canvas fallback needs an RGBA conversion in the decoder
  (YUV with nearest chroma)
  (mc3: 11.9 ms per frame decode + copy with WebGL, 23.6 ms with the RGBA path, same threads).
- File format: `include/lgf.h`.
