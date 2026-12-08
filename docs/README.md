# logos_pack documentation (preliminary)

Lossless RGB video codec (C), archive-focused with a fast decoder. Bitstream 10, unreleased: the format can still
change. The source is not in this repository yet; these are the design notes and measured results so far.

| file | what |
|---|---|
| `LOGOS_core_spec.md` | design notes and decisions, §1–60 (§49 onward: multi-reference panel, gate, audit, skip-map coding, header study, tuning matrix, intra block copy, split tile) |
| `bench/VERSIONS.md` | version history: in use, benchmark anchor, lineage or archived research |
| `PREFLIGHT.md` | gap list before polishing, hard testing and release |
| `bench/RESULTS.md` | measured results, newest first; field comparison is still v0.10 |
| `bench/README.md` | test set, method, how to reproduce, how to add new test data |
| `bench/results/` | every measured number (csv / txt) |
| `bench/dashboard.html` | interactive view of the results tables (offline, one file) |
| `bench/scripts/make_heldout.sh` | held-out clips (new real footage) and 9 form factors |
| `bench/scripts/tune_matrix.py` | tuning matrix: knob variants vs shipped settings, tuned vs held-out clips |

Paths inside the docs (`src/`, `tests/bench/...`) refer to the codec source tree.
