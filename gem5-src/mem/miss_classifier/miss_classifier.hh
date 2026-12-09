/*
 * ECE 401 Fall 2026 -- 3C miss classifier probe (original student work).
 *
 * Listens to an L1 cache's Hit / Miss / Fill probe points and, if given a
 * VictimCache, to its Hit probe. It does not change simulated behaviour.
 *
 *  1. Real misses: every demand line miss of the real L1 (MSHR merges and
 *     upgrades excluded) is classified compulsory / capacity / conflict
 *     against a fully associative LRU cache of the same capacity, and
 *     every real victim-cache hit is credited to the class of the miss it
 *     served. This gives "% of conflict misses removed" for the hardware
 *     victim cache in this run.
 *  2. Shadow buffers: the same access stream is replayed through a model
 *     of the L1 with victim caches and miss caches of several sizes
 *     (shadow_sizes), Jouppi's trace-driven methodology, in one run.
 */

#ifndef __MEM_MISS_CLASSIFIER_MISS_CLASSIFIER_HH__
#define __MEM_MISS_CLASSIFIER_MISS_CLASSIFIER_HH__

#include <unordered_map>

#include "base/statistics.hh"
#include "mem/cache/cache_probe_arg.hh"
#include "mem/miss_classifier/miss_model.hh"
#include "sim/probe/probe_listener_object.hh"

namespace gem5
{

struct MissClassifierParams;

class MissClassifier : public ProbeListenerObject
{
  public:
    MissClassifier(const MissClassifierParams &p);

    void regProbeListeners() override;

  private:
    void onHit(const CacheAccessProbeArg &arg);
    void onMiss(const CacheAccessProbeArg &arg);
    void onFill(const CacheAccessProbeArg &arg);
    void onVictimHit(const Addr &line_addr);
    void onStreamHit(const Addr &line_addr);

    /** Demand load/store from the CPU (not uncacheable, not maintenance). */
    static bool isDemand(const PacketPtr pkt);

    /** Feed one access to the shadow models and their stats. */
    void shadowAccess(Addr line_addr);

    SimObject *victim;
    const unsigned blkSize;
    missclass::ShadowSystem shadow;

    /** Outstanding real misses: line address -> class. */
    std::unordered_map<Addr, missclass::MissClass> pending;

    struct ClassifierStats : public statistics::Group
    {
        ClassifierStats(statistics::Group *parent,
                        const std::vector<unsigned> &sizes,
                        const std::vector<std::pair<unsigned, unsigned>>
                            &stream_cfgs);

        statistics::Scalar accesses;
        statistics::Vector misses;
        statistics::Scalar mergedMisses;
        statistics::Scalar upgradeMisses;
        statistics::Vector victimHits;
        statistics::Scalar victimHitsUnmatched;
        statistics::Vector streamHits;
        statistics::Scalar streamHitsUnmatched;

        statistics::Vector shadowMisses;
        statistics::Vector shadowVcHits;
        statistics::Vector shadowVcConflictHits;
        statistics::Vector shadowMcHits;
        statistics::Vector shadowMcConflictHits;
        statistics::Vector shadowSbHits;
        statistics::Vector shadowSbConflictHits;
    } stats;
};

} // namespace gem5

#endif // __MEM_MISS_CLASSIFIER_MISS_CLASSIFIER_HH__
