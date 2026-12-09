/* qsort_int: realistic, data-dependent control flow.
 * Sorts arrays of pseudo-random ints with a hand-written quicksort
 * (insertion sort below 16 elements) and verifies the result.
 * usage: qsort_int [n=100000] [reps=5]                                    */
#include "common.h"

static void isort(int *a, long lo, long hi) {
    for (long i = lo + 1; i <= hi; i++) {
        int v = a[i]; long j = i - 1;
        while (j >= lo && a[j] > v) { a[j + 1] = a[j]; j--; }
        a[j + 1] = v;
    }
}
static void qs(int *a, long lo, long hi) {
    while (hi - lo > 16) {
        int p = a[lo + (hi - lo) / 2];
        long i = lo, j = hi;
        while (i <= j) {
            while (a[i] < p) i++;
            while (a[j] > p) j--;
            if (i <= j) { int t = a[i]; a[i] = a[j]; a[j] = t; i++; j--; }
        }
        if (j - lo < hi - i) { qs(a, lo, j); lo = i; }
        else                 { qs(a, i, hi); hi = j; }
    }
    isort(a, lo, hi);
}

int main(int argc, char **argv) {
    long n = arg_or(argc, argv, 1, 100000);
    long reps = arg_or(argc, argv, 2, 5);
    int *a = malloc(sizeof(int) * n);
    if (!a) return 1;
    unsigned long check = 0;
    for (long r = 0; r < reps; r++) {
        for (long i = 0; i < n; i++) a[i] = (int)(rng() % 1000000);
        qs(a, 0, n - 1);
        for (long i = 1; i < n; i++)
            if (a[i - 1] > a[i]) { printf("SORT FAILED rep %ld idx %ld\n", r, i); return 2; }
        check += (unsigned long)a[n / 2];
    }
    printf("qsort_int n=%ld reps=%ld OK check=%lu\n", n, reps, check);
    free(a);
    return 0;
}
