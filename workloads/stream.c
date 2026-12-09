/* stream: sequential sweep over an array much larger than L1.
 * Almost every miss is compulsory/capacity, so a victim cache should give
 * little or nothing (a planned negative result); this is the case Jouppi's
 * stream buffers target instead.
 * usage: stream [bytes=1048576] [passes=4]                              */
#include "common.h"

int main(int argc, char **argv) {
    long bytes = arg_or(argc, argv, 1, 1 << 20);
    long passes = arg_or(argc, argv, 2, 4);
    long n = bytes / (long)sizeof(long);
    long *a = alloc_aligned((size_t)bytes);
    for (long i = 0; i < n; i++) a[i] = i ^ 0x5a5a;

    unsigned long sum = 0;
    for (long p = 0; p < passes; p++)
        for (long i = 0; i < n; i++)
            sum += (unsigned long)a[i];

    printf("stream bytes=%ld passes=%ld sum=%lu\n", bytes, passes, sum);
    free(a);
    return 0;
}
