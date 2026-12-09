// ECE 401 Fall 2026 -- targeted tests for the victim buffer core.
// Build (from the repo root):
//   g++ -std=c++17 -O2 -Igem5-src/mem/victim_cache
//       tests/test_victim_buffer.cpp -o test_vb && ./test_vb
//
// T1-T6 check the buffer itself; T7-T9 drive a reference model of a
// direct-mapped L1 + victim buffer (the paper's Figure 3-3 organisation)
// with address patterns whose miss counts are known in closed form.

#include <cstdio>
#include <vector>

#include "victim_buffer.hh"

static int failures = 0;
#define CHECK(cond, ...) do { \
    if (!(cond)) { ++failures; std::printf("  FAIL %s:%d: ", __FILE__, \
        __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } \
} while (0)

static std::vector<uint8_t> pattern(uint8_t seed, unsigned n = 64)
{
    std::vector<uint8_t> v(n);
    for (unsigned i = 0; i < n; ++i) v[i] = uint8_t(seed * 31 + i);
    return v;
}

// Direct-mapped L1 with an optional victim buffer, tracking tags only.
struct DmWithVictim
{
    unsigned sets, line;
    std::vector<int64_t> tags;   // block address per set, -1 = invalid
    victim::VictimBuffer *vb;
    long misses = 0, vbHits = 0;

    DmWithVictim(unsigned cache_bytes, unsigned line_bytes,
                 victim::VictimBuffer *v)
        : sets(cache_bytes / line_bytes), line(line_bytes),
          tags(cache_bytes / line_bytes, -1), vb(v) {}

    void access(uint64_t addr)
    {
        const uint64_t blk = addr / line * line;
        const unsigned set = (blk / line) % sets;
        if (tags[set] == int64_t(blk)) return;            // L1 hit
        victim::Line *l = vb ? vb->find(blk, false) : nullptr;
        if (l) { ++vbHits; vb->remove(l); }               // swap back
        else ++misses;                                    // goes to L2
        if (vb && tags[set] >= 0) {                       // L1 victim
            victim::Line ev;
            std::vector<uint8_t> d(line, 0);
            vb->insert(uint64_t(tags[set]), false, d.data(), false,
                       true, ev);
        }
        tags[set] = int64_t(blk);
    }
};

int main()
{
    std::printf("T1 insert/find/data\n");
    {
        victim::VictimBuffer vb(4, 64);
        victim::Line ev;
        auto d = pattern(7);
        CHECK(!vb.insert(0x1000, false, d.data(), true, true, ev),
              "insert into empty buffer displaced a line");
        victim::Line *l = vb.find(0x1000, false);
        CHECK(l && l->dirty && l->writable, "line/state not found");
        CHECK(l && l->data == d, "data corrupted");
        CHECK(!vb.find(0x1040, false), "false hit");
    }

    std::printf("T2 LRU replacement order\n");
    {
        victim::VictimBuffer vb(2, 64);
        victim::Line ev;
        auto d = pattern(1);
        vb.insert(0x000, false, d.data(), false, true, ev);
        vb.insert(0x040, false, d.data(), false, true, ev);
        bool disp = vb.insert(0x080, false, d.data(), true, false, ev);
        CHECK(disp && ev.addr == 0x000, "expected 0x000 evicted, got %#llx",
              (unsigned long long)ev.addr);
        disp = vb.insert(0x0c0, false, d.data(), false, true, ev);
        CHECK(disp && ev.addr == 0x040, "expected 0x040 evicted");
        CHECK(vb.find(0x080, false) && vb.find(0x0c0, false),
              "newest lines missing");
    }

    std::printf("T3 remove frees a slot (no eviction)\n");
    {
        victim::VictimBuffer vb(2, 64);
        victim::Line ev;
        auto d = pattern(2);
        vb.insert(0x000, false, d.data(), false, true, ev);
        vb.insert(0x040, false, d.data(), false, true, ev);
        vb.remove(vb.find(0x000, false));
        CHECK(vb.occupancy() == 1, "occupancy %u", vb.occupancy());
        CHECK(!vb.insert(0x080, false, d.data(), false, true, ev),
              "insert after remove displaced a line");
    }

    std::printf("T4 re-insert of a present line overwrites in place\n");
    {
        victim::VictimBuffer vb(2, 64);
        victim::Line ev;
        auto a = pattern(3), b = pattern(4);
        vb.insert(0x000, false, a.data(), false, true, ev);
        CHECK(!vb.insert(0x000, false, b.data(), true, false, ev),
              "duplicate insert displaced a line");
        CHECK(vb.occupancy() == 1, "duplicate occupies two slots");
        victim::Line *l = vb.find(0x000, false);
        CHECK(l && l->data == b && l->dirty && !l->writable,
              "duplicate not overwritten");
    }

    std::printf("T5 evicted copy keeps dirty data\n");
    {
        victim::VictimBuffer vb(1, 64);
        victim::Line ev;
        auto a = pattern(5), b = pattern(6);
        vb.insert(0x000, false, a.data(), true, true, ev);
        CHECK(vb.insert(0x040, false, b.data(), false, true, ev),
              "full buffer did not displace");
        CHECK(ev.dirty && ev.data == a, "displaced line lost dirty data");
    }

    std::printf("T6 secure and non-secure lines are distinct\n");
    {
        victim::VictimBuffer vb(2, 64);
        victim::Line ev;
        auto d = pattern(8);
        vb.insert(0x000, true, d.data(), false, true, ev);
        CHECK(!vb.find(0x000, false), "secure line matched non-secure");
        CHECK(vb.find(0x000, true), "secure line not found");
    }

    // 4 KiB direct-mapped L1, 64 B lines: addresses 4 KiB apart conflict.
    const unsigned C = 4096, L = 64;

    std::printf("T7 ping-pong of 2 conflicting lines: VC(1) removes all "
                "but the 2 compulsory misses\n");
    {
        DmWithVictim base(C, L, nullptr);
        victim::VictimBuffer vb(1, L);
        DmWithVictim withvc(C, L, &vb);
        for (int i = 0; i < 1000; ++i)
            for (uint64_t a : {0x0000ull, 0x1000ull}) {
                base.access(a);
                withvc.access(a);
            }
        CHECK(base.misses == 2000, "baseline misses %ld", base.misses);
        CHECK(withvc.misses == 2, "VC misses %ld", withvc.misses);
        CHECK(withvc.vbHits == 1998, "VC hits %ld", withvc.vbHits);
    }

    std::printf("T8 K=4 conflicting lines need K-1 = 3 entries\n");
    {
        const uint64_t addrs[] = {0x0000, 0x1000, 0x2000, 0x3000};
        for (unsigned e = 1; e <= 4; ++e) {
            victim::VictimBuffer vb(e, L);
            DmWithVictim m(C, L, &vb);
            for (int i = 0; i < 100; ++i)
                for (uint64_t a : addrs) m.access(a);
            if (e >= 3)
                CHECK(m.misses == 4, "E=%u misses %ld (want 4)", e, m.misses);
            else
                CHECK(m.misses == 400, "E=%u misses %ld (want 400: LRU "
                      "thrashes when E < K-1)", e, m.misses);
        }
    }

    std::printf("T9 capacity-bound sweep larger than L1+VC gains nothing\n");
    {
        DmWithVictim base(C, L, nullptr);
        victim::VictimBuffer vb(4, L);
        DmWithVictim withvc(C, L, &vb);
        for (int pass = 0; pass < 10; ++pass)
            for (uint64_t a = 0; a < 2 * C; a += L) {
                base.access(a);
                withvc.access(a);
            }
        CHECK(withvc.misses == base.misses,
              "VC changed capacity misses (%ld vs %ld)", withvc.misses,
              base.misses);
    }

    if (failures) {
        std::printf("%d check(s) FAILED\n", failures);
        return 1;
    }
    std::printf("all victim buffer tests passed\n");
    return 0;
}
