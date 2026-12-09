/*
 * ECE 401 Fall 2026 -- 3C miss classification and shadow victim/miss
 * caches (original student work). gem5-independent so it can be unit
 * tested on its own (tests/test_miss_classifier.cpp).
 *
 * Definitions (Hill & Smith, as used by Jouppi, ISCA 1990):
 *  - compulsory: first reference to the line;
 *  - capacity:   not compulsory, and a fully associative LRU cache of the
 *                same capacity would also miss;
 *  - conflict:   every other miss (the fully associative cache would hit).
 *
 * ShadowSystem replays the L1's access stream through a model of the real
 * L1 geometry and, alongside it, any number of victim caches and miss
 * caches of different sizes. Because a victim-cache hit swaps the line
 * back into L1, and a miss-cache hit copies it there, the L1 contents are
 * the same with or without either buffer: one L1 model serves them all.
 * All addresses are line numbers (byte address / line size).
 */

#ifndef __MEM_MISS_CLASSIFIER_MISS_MODEL_HH__
#define __MEM_MISS_CLASSIFIER_MISS_MODEL_HH__

#include <cstdint>
#include <deque>
#include <list>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace missclass
{

enum MissClass { Compulsory = 0, Capacity = 1, Conflict = 2, NumClasses = 3 };

inline const char *
className(int c)
{
    static const char *names[] = {"compulsory", "capacity", "conflict"};
    return names[c];
}

/** Set-associative LRU tag store; sets == 1 makes it fully associative. */
class LruTags
{
  public:
    LruTags(unsigned sets, unsigned ways)
        : numSets(sets ? sets : 1), numWays(ways), setLists(numSets)
    {}

    bool contains(uint64_t line) const { return where.count(line) != 0; }

    /** Make @p line most recently used if present; true on hit. */
    bool touch(uint64_t line)
    {
        auto it = where.find(line);
        if (it == where.end())
            return false;
        auto &l = setLists[setOf(line)];
        l.splice(l.begin(), l, it->second);
        return true;
    }

    /**
     * Install @p line as MRU (it must not be present). If the set was
     * full, the LRU line is removed and returned through @p victim.
     */
    bool insert(uint64_t line, uint64_t &victim)
    {
        bool evicted = false;
        auto &l = setLists[setOf(line)];
        if (numWays == 0)
            return false;
        if (l.size() == numWays) {
            victim = l.back();
            where.erase(victim);
            l.pop_back();
            evicted = true;
        }
        l.push_front(line);
        where[line] = l.begin();
        return evicted;
    }

    void erase(uint64_t line)
    {
        auto it = where.find(line);
        if (it == where.end())
            return;
        setLists[setOf(line)].erase(it->second);
        where.erase(it);
    }

    size_t occupancy() const { return where.size(); }

  private:
    unsigned setOf(uint64_t line) const { return line % numSets; }

    unsigned numSets, numWays;
    std::vector<std::list<uint64_t>> setLists;   // MRU at front
    std::unordered_map<uint64_t, std::list<uint64_t>::iterator> where;
};

/** Compulsory/capacity/conflict classifier for a cache of @p lines. */
class ThreeC
{
  public:
    explicit ThreeC(unsigned lines) : fa(1, lines) {}

    /** Class of a miss on @p line; call before observe(line). */
    MissClass classify(uint64_t line) const
    {
        if (!seen.count(line))
            return Compulsory;
        return fa.contains(line) ? Conflict : Capacity;
    }

    /** Every access (hit or miss) goes through here, in order. */
    void observe(uint64_t line)
    {
        seen.insert(line);
        if (!fa.touch(line)) {
            uint64_t v;
            fa.insert(line, v);
        }
    }

  private:
    LruTags fa;
    std::unordered_set<uint64_t> seen;
};

/**
 * Trace model of Jouppi's (multi-way) stream buffer (Section 4): @p ways
 * FIFOs of @p depth sequential lines. Only the heads are compared. A head
 * hit moves the line to the L1 and prefetches the next line into the tail;
 * a miss in every head flushes the LRU FIFO and restarts it at miss + 1.
 * Prefetches never cross a block of @p page_lines lines (0 = no limit).
 * Prefetch latency is not modelled (the trace view of the paper).
 */
class StreamBufferModel
{
  public:
    /**
     * @param filter if > 0, the allocation filter (an extension beyond the
     * paper): a miss starts a stream only if the line before it is among
     * the last @p filter misses that no stream supplied.
     */
    StreamBufferModel(unsigned ways, unsigned depth, unsigned page_lines = 0,
                      unsigned filter = 0)
        : depth(depth), pageLines(page_lines), filterSize(filter),
          fifos(ways)
    {}

    /** Called on every L1 miss; true if a head supplied the line. */
    bool miss(uint64_t line)
    {
        ++now;
        for (auto &f : fifos) {
            if (!f.q.empty() && f.q.front() == line) {
                f.q.pop_front();
                f.lastUse = now;
                fill(f);
                return true;
            }
        }
        if (filterSize) {
            bool seq = false;
            for (uint64_t h : history)
                seq = seq || (line > 0 && h == line - 1);
            history.push_back(line);
            if (history.size() > filterSize)
                history.pop_front();
            if (!seq) {
                ++filtered;
                return false;
            }
        }
        ++allocations;
        Fifo *lru = &fifos[0];
        for (auto &f : fifos)
            if (f.lastUse < lru->lastUse)
                lru = &f;
        lru->q.clear();
        lru->next = line + 1;
        lru->page = pageLines ? line / pageLines : 0;
        lru->lastUse = now;
        fill(*lru);
        return false;
    }

    uint64_t allocations = 0;   // streams (re)started
    uint64_t filtered = 0;      // misses the filter kept from allocating

  private:
    struct Fifo
    {
        std::deque<uint64_t> q;
        uint64_t next = 0, page = 0, lastUse = 0;
    };

    void fill(Fifo &f)
    {
        while (f.q.size() < depth &&
               (!pageLines || f.next / pageLines == f.page))
            f.q.push_back(f.next++);
    }

    unsigned depth, pageLines, filterSize;
    std::deque<uint64_t> history;
    std::vector<Fifo> fifos;
    uint64_t now = 0;
};

class ShadowSystem
{
  public:
    using Counts = std::vector<uint64_t>;     // indexed by MissClass

    /** A stream buffer configuration: (ways, depth). */
    using StreamCfg = std::pair<unsigned, unsigned>;

    ShadowSystem(unsigned lines, unsigned assoc,
                 const std::vector<unsigned> &buffer_sizes,
                 const std::vector<StreamCfg> &stream_cfgs = {},
                 unsigned page_lines = 0)
        : sizes(buffer_sizes), streamCfgs(stream_cfgs),
          l1(lines / (assoc ? assoc : 1), assoc),
          threeC(lines), misses(NumClasses, 0)
    {
        for (unsigned e : sizes) {
            vc.emplace_back(1, e);
            mc.emplace_back(1, e);
            vcHits.emplace_back(NumClasses, 0);
            mcHits.emplace_back(NumClasses, 0);
        }
        // a stream buffer hit installs the line in L1 exactly like a miss
        // would, so it too leaves the L1 contents unchanged
        for (const auto &[ways, depth] : streamCfgs) {
            sb.emplace_back(ways, depth, page_lines);
            sbHits.emplace_back(NumClasses, 0);
        }
    }

    /** Class the next miss on @p line would get (for the real cache). */
    MissClass classify(uint64_t line) const { return threeC.classify(line); }

    /** What one access did; bit i of a mask = buffer sizes[i] hit. */
    struct Result
    {
        bool miss = false;
        MissClass cls = Compulsory;
        uint64_t vcHitMask = 0;
        uint64_t mcHitMask = 0;
        uint64_t sbHitMask = 0;          // bit i = streamCfgs[i] hit
    };

    /** One L1 access. Returns true if the modelled L1 missed. */
    bool access(uint64_t line) { return access(line, last); }

    bool access(uint64_t line, Result &r)
    {
        ++accesses;
        r = Result();
        bool hit = l1.touch(line);
        if (!hit) {
            MissClass c = threeC.classify(line);
            r.miss = true;
            r.cls = c;
            ++misses[c];
            uint64_t victim = 0;
            bool has_victim = l1.insert(line, victim);
            for (size_t i = 0; i < sizes.size(); ++i) {
                // victim cache: a hit swaps the line out of the buffer;
                // either way the L1's victim goes in
                if (vc[i].contains(line)) {
                    ++vcHits[i][c];
                    r.vcHitMask |= uint64_t(1) << i;
                    vc[i].erase(line);
                }
                if (has_victim) {
                    uint64_t out;
                    vc[i].insert(victim, out);
                }
                // miss cache: filled on every miss, keeps the line on a hit
                if (mc[i].touch(line)) {
                    ++mcHits[i][c];
                    r.mcHitMask |= uint64_t(1) << i;
                } else {
                    uint64_t out;
                    mc[i].insert(line, out);
                }
            }
            for (size_t i = 0; i < sb.size(); ++i) {
                if (sb[i].miss(line)) {
                    ++sbHits[i][c];
                    r.sbHitMask |= uint64_t(1) << i;
                }
            }
        }
        threeC.observe(line);
        return !hit;
    }

    uint64_t totalMisses() const
    {
        return misses[0] + misses[1] + misses[2];
    }

    const std::vector<unsigned> sizes;
    const std::vector<StreamCfg> streamCfgs;
    uint64_t accesses = 0;

  private:
    LruTags l1;
    ThreeC threeC;
    std::vector<LruTags> vc, mc;
    std::vector<StreamBufferModel> sb;
    Result last;

  public:
    Counts misses;                     // modelled L1 misses by class
    std::vector<Counts> vcHits;        // per buffer size, by class
    std::vector<Counts> mcHits;
    std::vector<Counts> sbHits;        // per stream configuration
};

} // namespace missclass

#endif // __MEM_MISS_CLASSIFIER_MISS_MODEL_HH__
