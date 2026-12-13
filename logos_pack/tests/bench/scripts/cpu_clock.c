#define _POSIX_C_SOURCE 200809L
/* Spec §74 addendum: effective core clock (dependent 64-bit multiply chain, 3 cycles per step). */
#include <stdio.h>
#include <stdint.h>
#include <time.h>
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
int main(void) { /* dependent 64-bit multiply chain: 3 cycles per step on Intel cores */
    volatile uint64_t seed = 3; uint64_t x = seed; const long N = 400000000; double best = 1e9;
    for (int r = 0; r < 3; r++) { double t0 = now(); for (long i = 0; i < N; i++) x = x * 0x9E3779B97F4A7C15ull; double t = now() - t0; if (t < best) best = t; }
    printf("multiply chain: %.3f ns per step -> effective clock %.2f GHz (x=%llu)\n", 1e9 * best / N, 3.0 / (1e9 * best / N), (unsigned long long)(x & 1));
}
