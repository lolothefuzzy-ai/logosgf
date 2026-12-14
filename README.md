# logos_pack

Lossless video codec in C11: 8-bit RGB, YUV 4:2:0 / 4:2:2 / 4:4:4 and gray; 10-bit YUV and gray. Archive-focused, with a
fast decoder, a command-line tool, and a local test app with a browser player. Research codec: bitstream 10 is
unreleased, so the format can still change.

## Try it on your own videos

Needs Python 3.8+, ffmpeg on PATH, CMake and a C compiler. From `logos_pack/`:

    python3 web/server.py --open

The first run builds the codec; then the test window opens in your browser: drop a video, encode it to `.lgf`, see the
size against raw frames and against FFV1 / x264 lossless, check that it decodes identically, download it or play it in
the browser player. Details: [`logos_pack/web/`](logos_pack/web/README.md).

## Repository

| path | what |
|---|---|
| [`logos_pack/`](logos_pack/README.md) | codec source, tests, benchmark scripts and results |
| [`docs/LOGOS_core_spec.md`](docs/LOGOS_core_spec.md) | design notes and measurements (§1–85) |
| [`docs/bench/RESULTS.md`](docs/bench/RESULTS.md) | measured results; `docs/bench/dashboard.html` is the interactive view |
| [`docs/AUDIT_V1.md`](docs/AUDIT_V1.md) | every feature: what, why, evidence, cost, verdict |
| [`docs/PREFLIGHT.md`](docs/PREFLIGHT.md) | open items before release |
| [`logos_pack/web/`](logos_pack/web/README.md) | test window (encode your own videos, compare) and browser player for `.lgf` files |
| [`docs/APP_ROADMAP.md`](docs/APP_ROADMAP.md) | app plan: gaps, phases, container, measurements |

Build and test (unit tests, plus the app end to end where Python and ffmpeg are found):

    cmake -S logos_pack -B build && cmake --build build && ctest --test-dir build

V1 scope: ≤ 1080p, preset in [RESULTS.md § V1](docs/bench/RESULTS.md). 4K/8K tuning is next.

License: [LICENSE](LICENSE).
