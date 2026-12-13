#!/bin/bash
# Spec §74: overlap prototype. Builds a copy of src/lgf.c with the 10-bit decode split into a base stage and a
# low-pair stage (ov_base / ov_low), then lowpair_overlap.c times serial vs a 2-stage pipeline (base of frame t+1 on
# its own thread while the low pair of frame t decodes) and checks the output is identical.
# Usage: lowpair_overlap.sh LOGOS_PACK_DIR FILE.lgf THREADS [reps]
set -eu
R=$1 W=$(mktemp -d) H=$(dirname "$(readlink -f "$0")")
python3 - "$R/src/lgf.c" "$W/lgf_ov.c" <<'PY'
import sys
s = open(sys.argv[1]).read()
def rep(a, b):
    global s
    assert s.count(a) == 1, a[:60]; s = s.replace(a, b)
rep("typedef struct { lgf_codec *k; int p, key, enc; const uint8_t *in; size_t len; size_t res; } lpjob;",
    "typedef struct { lgf_codec *k; int p, key, enc; const uint8_t *in; size_t len; size_t res; const uint8_t *hi; } lpjob;")
rep(": lowpair_decode(k->lp[p], k->hi + k->poff[p], j->in, j->len, j->key, k->lo + k->poff[p]);",
    ": lowpair_decode(k->lp[p], (j->hi ? j->hi : k->hi) + k->poff[p], j->in, j->len, j->key, k->lo + k->poff[p]);")
rep("jb[p] = (lpjob){k, p, key, 1, NULL, 0, 0};", "jb[p] = (lpjob){k, p, key, 1, NULL, 0, 0, NULL};")
rep("jb[p] = (lpjob){k, p, key, 0, in + o, b, 0};", "jb[p] = (lpjob){k, p, key, 0, in + o, b, 0, NULL};")
s += r'''
int ov_base(lgf_codec *k, const uint8_t *in, size_t len, uint8_t *hi) {
    if (len < 5) return 0; const size_t a = g32(in); if (a == 0 || a > len - 5) return 0;
    return decode8(k, in + 4, a, hi);
}
int ov_low(lgf_codec *k, const uint8_t *in, size_t len, const uint8_t *hi, uint8_t *pic) {
    const size_t a = g32(in); size_t o = 4 + a; const int key = in[o++]; lpjob jb[3];
    for (int p = 0; p < k->np; p++) {
        if (len - o < 5 || g32(in + o + 1) > len - o - 5) return 0;
        const size_t b = 5 + (size_t)g32(in + o + 1); jb[p] = (lpjob){k, p, key, 0, in + o, b, 0, hi}; o += b;
    }
    if (o != len) return 0;
    run_planes(k, jb);
    for (int p = 0; p < k->np; p++) if (jb[p].res != jb[p].len) return 0;
    const size_t n = k->poff[k->np - 1] + (size_t)k->pw[k->np - 1] * k->ph[k->np - 1];
    for (size_t i = 0; i < n; i++) { const uint32_t v = (uint32_t)hi[i] << 2 | k->lo[i]; pic[2 * i] = (uint8_t)v; pic[2 * i + 1] = (uint8_t)(v >> 8); }
    return 1;
}
size_t ov_hibytes(const lgf_codec *k) { return k->poff[k->np - 1] + (size_t)k->pw[k->np - 1] * k->ph[k->np - 1]; }
'''
open(sys.argv[2], 'w').write(s)
PY
gcc -O2 -march=native -std=c11 -D_POSIX_C_SOURCE=200809L -DLP_THREADS=1 -I"$R/include" "$H/lowpair_overlap.c" "$W/lgf_ov.c" \
  "$R/src/logos_pack.c" "$R/src/lowpair.c" -o "$W/ov" -lm -lpthread
"$W/ov" "$2" "$3" "${4:-3}"
rm -rf "$W"
