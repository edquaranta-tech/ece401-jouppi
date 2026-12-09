/* ptrchase: random pointer chase over a working set of WS bytes.
 * With WS a few times larger than L1, misses are mostly capacity misses
 * spread over all sets, so a small victim cache should help very little:
 * the second planned negative result.
 * usage: ptrchase [ws_bytes=16384] [steps=1000000]                       */
#include "common.h"

int main(int argc, char **argv) {
    long ws = arg_or(argc, argv, 1, 16384);
    long steps = arg_or(argc, argv, 2, 1000000);
    long n = ws / (long)sizeof(long);
    long *next = alloc_aligned((size_t)ws);

    /* Sattolo's algorithm: one random cycle through all n slots. */
    for (long i = 0; i < n; i++) next[i] = i;
    for (long i = n - 1; i > 0; i--) {
        long j = (long)(rng() % (uint32_t)i);
        long t = next[i]; next[i] = next[j]; next[j] = t;
    }

    long p = 0;
    unsigned long sum = 0;
    for (long s = 0; s < steps; s++) { p = next[p]; sum += (unsigned long)p; }

    printf("ptrchase ws=%ld steps=%ld sum=%lu\n", ws, steps, sum);
    free(next);
    return 0;
}
