/* conflict: targeted conflict-miss kernel (the victim cache's best case).
 * K arrays are placed exactly STRIDE bytes apart, so element i of every
 * array maps to the same set of a direct-mapped cache of size <= STRIDE.
 * Interleaved accesses a0[i], a1[i], ... then evict each other on every
 * access: almost all misses are conflict misses. A victim cache with at
 * least K-1 entries should remove nearly all of them. Keep K*len within
 * the L1 size so a fully associative cache of the same size would not miss
 * (otherwise the misses are capacity misses, not conflict misses).
 * usage: conflict [K=2] [iters=1000] [stride=4096] [len=1024]          */
#include "common.h"

int main(int argc, char **argv) {
    long k = arg_or(argc, argv, 1, 2);
    long iters = arg_or(argc, argv, 2, 1000);
    long stride = arg_or(argc, argv, 3, 4096);
    long len = arg_or(argc, argv, 4, 1024);   /* bytes touched per array */
    if (k < 1 || k > 16 || len > stride) { puts("bad args"); return 1; }

    char *base = alloc_aligned((size_t)(k * stride));
    long n = len / (long)sizeof(int);
    int *arr[16];
    for (long j = 0; j < k; j++) {
        arr[j] = (int *)(base + j * stride);
        for (long i = 0; i < n; i++) arr[j][i] = (int)(rng() & 0xffff);
    }

    unsigned long sum = 0;
    for (long r = 0; r < iters; r++)
        for (long i = 0; i < n; i++)
            for (long j = 0; j < k; j++)
                sum += (unsigned long)arr[j][i];

    printf("conflict K=%ld iters=%ld stride=%ld len=%ld sum=%lu\n",
           k, iters, stride, len, sum);
    free(base);
    return 0;
}
