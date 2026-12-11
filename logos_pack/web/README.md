# LOGOS app: test window and player

A local web app for trying LOGOS on your own videos.

- **Test window** (`/`): drop any video ffmpeg reads. It is encoded to `.lgf` (lossless RGB24) with live progress,
  verified frame by frame against the source, and optionally compared with FFV1 and x264 lossless on the same frames.
  Download the `.lgf` or open it in the player.
- **Player** (`/player`): plays `.lgf` files while they download. Frames are decoded in the browser (the codec
  compiled to WebAssembly, in a Worker); seeking jumps to the nearest keyframe; a damaged frame skips to the next
  keyframe. Shows decode time, decode capacity against real time, stalls and bitrate.

## Run

```bash
cmake -S . -B build && cmake --build build      # builds the lgf CLI the server calls
python3 web/server.py                           # http://127.0.0.1:8765/
```

Needs Python 3.8+ (standard library only) and ffmpeg / ffprobe on PATH. Uploads and outputs go to `web/work/`
(`--work DIR` to move them). The server listens on 127.0.0.1 only unless `--host` says otherwise.

The browser decoder (`static/lgfdec.js`, `static/lgfdec.wasm`) is prebuilt; rebuild it after codec changes with
`web/wasm/build.sh` (needs Emscripten).

## Command line

The same pipeline without the browser:

```bash
build/lgf encode input.mp4 output.lgf --progress   # any ffmpeg input; --key auto|0|N, --fast 1, --frames N
build/lgf info output.lgf
build/lgf verify output.lgf input.mp4              # decode and compare every frame with the source
build/lgf decode output.lgf output.mkv             # back to FFV1 (or .rgb, .png pattern, any ffmpeg output)
```

## Notes

- LOGOS is lossless: it stores exactly the RGB frames ffmpeg decodes. A lossy original (MP4, WebM) is far smaller
  than any lossless copy; the test window compares against raw RGB and other lossless codecs instead.
- Keyframes (`--key auto`): one is placed when the bytes since the last keyframe reach 10× its size, 1–10 s apart,
  which keeps their cost near 10% on screen content, where a keyframe is expensive, and makes them frequent on camera
  content, where they are nearly free.
- Browser decode speed (one thread) is 0.5–0.8× native: real time at 1080p for screen and CG content, at the edge
  for 720p camera content. Planned: one Worker per keyframe segment for 1080p camera content.
- File format: `include/lgf.h`.
