// ECE 401 Fall 2026 -- unit tests for the 3C classifier and the shadow
// victim / miss caches (gem5-src/mem/miss_classifier/miss_model.hh).
//
//   g++ -std=c++17 -O2 -Wall -Wextra -Igem5-src/mem/miss_classifier
//       tests/test_miss_classifier.cpp -o test_mc && ./test_mc

#include <cstdio>
#include <cstdlib>

#include "miss_model.hh"

using namespace missclass;

static int failures = 0;

#define CHECK_EQ(a, b)                                                     \
    do {                                                                   \
        auto _a = (a);                                                     \
        auto _b = (b);                                                     \
        if (_a != _b) {                                                    \
            std::printf("  FAIL %s:%d: %s = %llu, expected %llu\n",        \
                        __FILE__, __LINE__, #a,                            \
                        (unsigned long long)_a, (unsigned long long)_b);   \
            ++failures;                                                    \
        }                                                                  \
    } while (0)

static const unsigned L1_LINES = 64;   // 4 KiB / 64 B, direct-mapped

// C1: first references are compulsory, and nothing else
static void
c1_compulsory()
{
    std::puts("C1 first touches are compulsory");
    ShadowSystem s(L1_LINES, 1, {1});
    for (uint64_t l = 0; l < 10; ++l)
        s.access(l);
    for (uint64_t l = 0; l < 10; ++l)
        s.access(l);                         // all hits now
    CHECK_EQ(s.misses[Compulsory], 10u);
    CHECK_EQ(s.misses[Capacity], 0u);
    CHECK_EQ(s.misses[Conflict], 0u);
}

// C2: two lines in the same set ping-pong: all repeat misses are conflict
static void
c2_conflict()
{
    std::puts("C2 two-line ping-pong is conflict");
    ShadowSystem s(L1_LINES, 1, {});
    for (int i = 0; i < 1000; ++i) {
        s.access(0);
        s.access(L1_LINES);                  // same set as line 0
    }
    CHECK_EQ(s.misses[Compulsory], 2u);
    CHECK_EQ(s.misses[Conflict], 1998u);
    CHECK_EQ(s.misses[Capacity], 0u);
}

// C3: a cyclic sweep one line larger than the cache: the fully associative
// LRU cache misses on everything, so the DM repeat misses are capacity
static void
c3_capacity()
{
    std::puts("C3 cyclic sweep of 65 lines is capacity");
    ShadowSystem s(L1_LINES, 1, {15});
    for (int pass = 0; pass < 10; ++pass)
        for (uint64_t l = 0; l <= L1_LINES; ++l)
            s.access(l);
    CHECK_EQ(s.misses[Compulsory], 65u);
    // only lines 0 and 64 collide in the DM cache: 2 misses per later pass
    CHECK_EQ(s.misses[Capacity], 18u);
    CHECK_EQ(s.misses[Conflict], 0u);
    // ...and the victim cache still catches them (each is the other's
    // victim): a victim cache also removes some capacity misses
    CHECK_EQ(s.vcHits[0][Capacity], 18u);
}

// C4: K conflicting lines: a victim cache needs K-1 entries,
// a miss cache needs K (Jouppi, Section 3.1 vs 3.2)
static void
c4_k_lines(unsigned k)
{
    std::printf("C4 %u conflicting lines: VC needs %u, MC needs %u\n",
                k, k - 1, k);
    std::vector<unsigned> sizes;
    for (unsigned e = 1; e <= k + 1; ++e)
        sizes.push_back(e);
    ShadowSystem s(L1_LINES, 1, sizes);
    for (int i = 0; i < 500; ++i)
        for (unsigned j = 0; j < k; ++j)
            s.access(7 + j * L1_LINES);
    uint64_t conflict = s.misses[Conflict];
    CHECK_EQ(s.misses[Compulsory], (uint64_t)k);
    CHECK_EQ(conflict, (uint64_t)(500 * k - k));
    for (size_t i = 0; i < sizes.size(); ++i) {
        unsigned e = sizes[i];
        CHECK_EQ(s.vcHits[i][Conflict], e >= k - 1 ? conflict : 0);
        CHECK_EQ(s.mcHits[i][Conflict], e >= k ? conflict : 0);
        CHECK_EQ(s.vcHits[i][Compulsory] + s.mcHits[i][Compulsory], 0u);
    }
}

// C5: a sweep far beyond L1 + buffers: no buffer helps
static void
c5_streaming()
{
    std::puts("C5 large cyclic sweep: buffers remove nothing");
    ShadowSystem s(L1_LINES, 1, {1, 4, 15});
    for (int pass = 0; pass < 4; ++pass)
        for (uint64_t l = 0; l < 256; ++l)
            s.access(l);
    CHECK_EQ(s.misses[Compulsory], 256u);
    CHECK_EQ(s.misses[Capacity], 768u);
    for (size_t i = 0; i < 3; ++i) {
        CHECK_EQ(s.vcHits[i][0] + s.vcHits[i][1] + s.vcHits[i][2], 0u);
        CHECK_EQ(s.mcHits[i][0] + s.mcHits[i][1] + s.mcHits[i][2], 0u);
    }
}

// C6: an associative L1 model: 2 lines per set fit in a 2-way cache
static void
c6_assoc()
{
    std::puts("C6 2-way L1 model absorbs a two-line conflict");
    ShadowSystem s(L1_LINES, 2, {});
    for (int i = 0; i < 100; ++i) {
        s.access(0);
        s.access(L1_LINES / 2);              // same set in the 2-way cache
    }
    CHECK_EQ(s.totalMisses(), 2u);
}

// C7: classify() reports what the next miss would be, without changing state
static void
c7_classify_query()
{
    std::puts("C7 classify() matches the modelled miss class");
    ShadowSystem s(L1_LINES, 1, {});
    CHECK_EQ((int)s.classify(3), (int)Compulsory);
    s.access(3);
    s.access(3 + L1_LINES);
    CHECK_EQ((int)s.classify(3), (int)Conflict);
    for (uint64_t l = 100; l < 100 + L1_LINES; ++l)
        s.access(l);
    CHECK_EQ((int)s.classify(3), (int)Capacity);
    CHECK_EQ((int)s.classify(3), (int)Capacity);   // no side effect
}

// C8: LruTags basic behaviour
static void
c8_lru()
{
    std::puts("C8 LruTags LRU order");
    LruTags t(1, 3);
    uint64_t v = 0;
    CHECK_EQ(t.insert(1, v), false);
    t.insert(2, v);
    t.insert(3, v);
    t.touch(1);                              // order: 1 3 2
    CHECK_EQ(t.insert(4, v), true);
    CHECK_EQ(v, 2u);
    t.erase(3);
    CHECK_EQ(t.occupancy(), 2u);
    CHECK_EQ(t.contains(3), false);
    LruTags none(1, 0);
    CHECK_EQ(none.insert(5, v), false);
    CHECK_EQ(none.contains(5), false);
}

// S1: a sequential sweep: one stream buffer supplies every line after the
// first; with a page limit, the first line of every page misses
static void
s1_sequential()
{
    std::puts("S1 sequential sweep: stream buffer hits all but the first");
    for (unsigned depth : {1u, 4u}) {
        StreamBufferModel sb(1, depth);
        unsigned hits = 0;
        for (uint64_t l = 0; l < 256; ++l)
            hits += sb.miss(l);
        CHECK_EQ(hits, 255u);
    }
    StreamBufferModel paged(1, 4, 64);
    unsigned hits = 0;
    for (uint64_t l = 0; l < 256; ++l)
        hits += paged.miss(l);
    CHECK_EQ(hits, 252u);                   // 4 pages, 1 miss each
}

// S2: two interleaved streams thrash a single stream buffer but not a
// 4-way one (Jouppi, Section 4.2)
static void
s2_interleaved()
{
    std::puts("S2 two interleaved streams need a multi-way stream buffer");
    for (unsigned ways : {1u, 4u}) {
        StreamBufferModel sb(ways, 4);
        unsigned hits = 0;
        for (uint64_t i = 0; i < 100; ++i) {
            hits += sb.miss(i);
            hits += sb.miss(100000 + i);
        }
        CHECK_EQ(hits, ways == 1 ? 0u : 198u);
    }
}

// S3: a stride of two lines never matches a sequential head
static void
s3_stride()
{
    std::puts("S3 stride-2 misses never hit a sequential stream buffer");
    StreamBufferModel sb(4, 4);
    unsigned hits = 0;
    for (uint64_t l = 0; l < 512; l += 2)
        hits += sb.miss(l);
    CHECK_EQ(hits, 0u);
}

// S4: in the shadow system, stream buffers remove compulsory and capacity
// misses, which a victim cache cannot
static void
s4_shadow_stream()
{
    std::puts("S4 shadow stream buffer removes compulsory/capacity misses");
    ShadowSystem s(L1_LINES, 1, {15}, {{1, 4}, {4, 4}});
    for (int pass = 0; pass < 3; ++pass)
        for (uint64_t l = 0; l < 256; ++l)
            s.access(l);
    CHECK_EQ(s.misses[Compulsory], 256u);
    CHECK_EQ(s.misses[Capacity], 512u);
    // each pass restarts at line 0: one miss per pass is not removed
    for (size_t i = 0; i < 2; ++i) {
        CHECK_EQ(s.sbHits[i][Compulsory], 255u);
        CHECK_EQ(s.sbHits[i][Capacity], 510u);
    }
    CHECK_EQ(s.vcHits[0][0] + s.vcHits[0][1] + s.vcHits[0][2], 0u);
}

// S5: the allocation filter keeps non-sequential misses from starting
// streams and costs a sequential stream only one extra miss
static void
s5_filter()
{
    std::puts("S5 allocation filter: sequential streams only");
    StreamBufferModel seq(4, 4, 0, 16);
    unsigned hits = 0;
    for (uint64_t l = 0; l < 256; ++l)
        hits += seq.miss(l);
    CHECK_EQ(hits, 254u);                   // lines 0 and 1 miss
    CHECK_EQ(seq.allocations, 1u);

    StreamBufferModel strided(4, 4, 0, 16);
    for (uint64_t l = 0; l < 512; l += 2)
        strided.miss(l);
    CHECK_EQ(strided.allocations, 0u);      // unfiltered: 256
    CHECK_EQ(strided.filtered, 256u);

    StreamBufferModel pingpong(4, 4, 0, 16);   // conflict ping-pong
    for (int i = 0; i < 100; ++i) {
        pingpong.miss(7);
        pingpong.miss(7 + 64);
    }
    CHECK_EQ(pingpong.allocations, 0u);

    // two interleaved sequential streams still both get a stream buffer
    StreamBufferModel two(4, 4, 0, 16);
    hits = 0;
    for (uint64_t i = 0; i < 100; ++i) {
        hits += two.miss(i);
        hits += two.miss(100000 + i);
    }
    CHECK_EQ(hits, 196u);
    CHECK_EQ(two.allocations, 2u);
}

int
main()
{
    c1_compulsory();
    c2_conflict();
    c3_capacity();
    c4_k_lines(2);
    c4_k_lines(4);
    c5_streaming();
    c6_assoc();
    c7_classify_query();
    c8_lru();
    s1_sequential();
    s2_interleaved();
    s3_stride();
    s4_shadow_stream();
    s5_filter();
    if (failures) {
        std::printf("%d check(s) FAILED\n", failures);
        return EXIT_FAILURE;
    }
    std::puts("all miss-classifier tests passed");
    return EXIT_SUCCESS;
}
