#define _POSIX_C_SOURCE 200809L
/* Spec §74 addendum: memcpy bandwidth by working-set size. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
int main(void) { for (size_t sz = 1 << 16; sz <= (size_t)1 << 27; sz <<= 3) { uint8_t *a = malloc(sz), *b = malloc(sz); memset(a, 1, sz); memset(b, 2, sz);
    double best = 1e9; const int reps = (int)((1 << 28) / sz) + 1; for (int r = 0; r < 3; r++) { double t0 = now(); for (int k = 0; k < reps; k++) { memcpy(b, a, sz); a[k % sz] ^= b[(k * 7) % sz]; } double t = now() - t0; if (t < best) best = t; }
    printf("memcpy %8zu KiB: %.1f GB/s\n", sz >> 10, 2.0 * sz * reps / best / 1e9); free(a); free(b); } }
