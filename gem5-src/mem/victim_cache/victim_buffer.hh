/*
 * ECE 401 Fall 2026 -- Victim cache storage (original student work).
 *
 * Reproduces the victim cache of:
 *   N. P. Jouppi, "Improving Direct-Mapped Cache Performance by the
 *   Addition of a Small Fully-Associative Cache and Prefetch Buffers,"
 *   Proc. 17th Int'l Symp. on Computer Architecture (ISCA), 1990.
 *
 * This header holds ONLY the fully associative line store (no gem5
 * dependencies) so it can be unit-tested standalone
 * (tests/test_victim_buffer.cpp) and wrapped by the gem5 SimObject in
 * victim_cache.hh/.cc.
 *
 * Organisation (paper Section 3.2):
 *   - E lines, fully associative, LRU replacement.
 *   - Filled with lines evicted from the direct-mapped L1.
 *   - On an L1 miss that hits here, the line moves back to the L1 (the
 *     "swap"; the L1's own victim then arrives as a new insertion).
 * Each line also keeps the coherence state it had in the L1 (dirty,
 * writable) so it can be handed back without losing ownership.
 */

#ifndef __MEM_VICTIM_CACHE_VICTIM_BUFFER_HH__
#define __MEM_VICTIM_CACHE_VICTIM_BUFFER_HH__

#include <cassert>
#include <cstdint>
#include <cstring>
#include <vector>

namespace victim
{

struct Line
{
    uint64_t addr = 0;      // block-aligned address
    bool secure = false;
    bool valid = false;
    bool dirty = false;     // only copy of modified data
    bool writable = false;  // L1 held it Exclusive/Modified
    uint64_t lastUse = 0;   // LRU timestamp
    std::vector<uint8_t> data;
};

class VictimBuffer
{
  public:
    VictimBuffer(unsigned entries, unsigned line_bytes)
        : lineBytes(line_bytes), lines(entries)
    {
        assert(entries > 0);
        assert(line_bytes > 0);
        for (auto &l : lines)
            l.data.resize(line_bytes);
    }

    /** Fully associative lookup; does not change LRU order. */
    Line *
    find(uint64_t addr, bool secure)
    {
        for (auto &l : lines) {
            if (l.valid && l.addr == addr && l.secure == secure)
                return &l;
        }
        return nullptr;
    }

    /**
     * Insert a line, replacing the LRU entry if the buffer is full.
     * @return true if a valid line was displaced (copied to @p evicted).
     */
    bool
    insert(uint64_t addr, bool secure, const uint8_t *data, bool dirty,
           bool writable, Line &evicted)
    {
        bool displaced = false;
        Line *slot = find(addr, secure);
        if (!slot) {
            slot = &lines[0];
            for (auto &l : lines) {
                if (!l.valid) { slot = &l; break; }
                if (l.lastUse < slot->lastUse) slot = &l;
            }
            if (slot->valid) {
                evicted = *slot;
                displaced = true;
            }
        }
        slot->addr = addr;
        slot->secure = secure;
        slot->valid = true;
        slot->dirty = dirty;
        slot->writable = writable;
        slot->lastUse = ++clock;
        std::memcpy(slot->data.data(), data, lineBytes);
        return displaced;
    }

    void remove(Line *l) { assert(l && l->valid); l->valid = false; }

    unsigned
    occupancy() const
    {
        unsigned n = 0;
        for (const auto &l : lines) n += l.valid;
        return n;
    }

    unsigned capacity() const { return lines.size(); }
    unsigned lineSize() const { return lineBytes; }

  private:
    const unsigned lineBytes;
    std::vector<Line> lines;
    uint64_t clock = 0;
};

} // namespace victim

#endif // __MEM_VICTIM_CACHE_VICTIM_BUFFER_HH__
