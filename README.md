# logos_pack

Lossless RGB24 video codec in C11, archive-focused, with a fast decoder. Research codec: bitstream 10 is unreleased,
so the format can still change.

| path | what |
|---|---|
| [`logos_pack/`](logos_pack/README.md) | codec source, tests, benchmark scripts and results |
| [`docs/LOGOS_core_spec.md`](docs/LOGOS_core_spec.md) | design notes and measurements (§1–64) |
| [`docs/bench/RESULTS.md`](docs/bench/RESULTS.md) | measured results; `docs/bench/dashboard.html` is the interactive view |
| [`docs/AUDIT_V1.md`](docs/AUDIT_V1.md) | every feature: what, why, evidence, cost, verdict |
| [`docs/PREFLIGHT.md`](docs/PREFLIGHT.md) | open items before release |

Build and test:

    cmake -S logos_pack -B build && cmake --build build && ctest --test-dir build

V1 scope: ≤ 1080p, preset in [RESULTS.md § V1](docs/bench/RESULTS.md). 4K/8K tuning is next.

License: [LICENSE](LICENSE).
