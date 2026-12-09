# Probes: measure a design direction's potential before building it

Each probe is a standalone C file (`cc -O3 -march=native X.c -o X -lm`).

- **mref.c `file.rgb W H frames R K [step]`**: multi-reference potential. For each changed 16x16 tile it reports the
  first category that applies:
  1. an exact integer match within ±R in frame t-1;
  2. the tile's content as a grid tile of any past frame (what the v0.9 tile store can serve);
  3. an exact match only off-grid in t-2..t-K (what extra reference frames would add);
  4. no exact match.
- **subpel.c `file.rgb W H frames R step`**: sub-pel potential. Per changed tile it takes the residual cost proxy
  (Σ log2(1+2|r|)) of the best of MED intra, the best integer vector, and half-pel / quarter-pel bilinear
  (integer-exact filter) around that vector.

Results are in RESULTS.md, section "Direction probes".
