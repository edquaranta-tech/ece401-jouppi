/* matmul: naive i-j-k double matrix multiply (stands in for the paper's
 * linpack/liver numeric codes). With N a power of two, B's column walk
 * strides by N*8 bytes and the three matrices alias in a small
 * direct-mapped cache, giving a mix of conflict and capacity misses.
 * usage: matmul [N=64]                                                  */
#include "common.h"

int main(int argc, char **argv) {
    long n = arg_or(argc, argv, 1, 64);
    double *a = alloc_aligned(sizeof(double) * n * n);
    double *b = alloc_aligned(sizeof(double) * n * n);
    double *c = alloc_aligned(sizeof(double) * n * n);
    for (long i = 0; i < n * n; i++) {
        a[i] = (double)(rng() % 100) / 10.0;
        b[i] = (double)(rng() % 100) / 10.0;
    }

    for (long i = 0; i < n; i++)
        for (long j = 0; j < n; j++) {
            double s = 0.0;
            for (long k = 0; k < n; k++)
                s += a[i * n + k] * b[k * n + j];
            c[i * n + j] = s;
        }

    double trace = 0.0;
    for (long i = 0; i < n; i++) trace += c[i * n + i];
    printf("matmul N=%ld trace=%.3f\n", n, trace);
    free(a); free(b); free(c);
    return 0;
}
