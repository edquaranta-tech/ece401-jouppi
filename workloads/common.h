/* Shared helpers for ECE 401 cache workloads.
 * Deterministic xorshift PRNG so every run (native, gem5) sees the same
 * address stream. Each program prints a checksum so baseline and modified
 * caches can be checked for identical functional results. */
#ifndef COMMON_H
#define COMMON_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static uint32_t rng_state = 0x2545F491u;
static inline uint32_t rng(void) {
    uint32_t x = rng_state;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    return rng_state = x;
}

static long arg_or(int argc, char **argv, int i, long dflt) {
    return (argc > i) ? strtol(argv[i], NULL, 10) : dflt;
}

/* Page-aligned allocation so array offsets map to known cache sets. */
static inline void *alloc_aligned(size_t bytes) {
    void *p = NULL;
    if (posix_memalign(&p, 4096, bytes)) { puts("alloc failed"); exit(1); }
    return p;
}
#endif
