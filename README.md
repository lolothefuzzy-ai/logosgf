# logos_pack

Lossless 8-bit video codec in C11 (RGB, YUV 4:2:0 / 4:2:2 / 4:4:4, gray), archive-focused, with a fast decoder. Research codec: bitstream 10 is unreleased,
so the format can still change.

| path | what |
|---|---|
| [`logos_pack/`](logos_pack/README.md) | codec source, tests, benchmark scripts and results |
| [`docs/LOGOS_core_spec.md`](docs/LOGOS_core_spec.md) | design notes and measurements (§1–71) |
| [`docs/bench/RESULTS.md`](docs/bench/RESULTS.md) | measured results; `docs/bench/dashboard.html` is the interactive view |
| [`docs/AUDIT_V1.md`](docs/AUDIT_V1.md) | every feature: what, why, evidence, cost, verdict |
| [`docs/PREFLIGHT.md`](docs/PREFLIGHT.md) | open items before release |
| [`logos_pack/web/`](logos_pack/web/README.md) | test window (encode your own videos, compare) and browser player for `.lgf` files |
| [`docs/APP_ROADMAP.md`](docs/APP_ROADMAP.md) | app plan: gaps, phases, container, measurements |

Build and test:

    cmake -S logos_pack -B build && cmake --build build && ctest --test-dir build

Try it on your own video (needs ffmpeg):

    python3 logos_pack/web/server.py --lgf build/lgf     # then open http://127.0.0.1:8765/

V1 scope: ≤ 1080p, preset in [RESULTS.md § V1](docs/bench/RESULTS.md). 4K/8K tuning is next.

License: [LICENSE](LICENSE).
