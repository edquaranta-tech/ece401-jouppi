/*
 * ECE 401 Fall 2026 -- 3C miss classifier probe (original student work).
 * See miss_classifier.hh. Probe hookup follows gem5's prefetcher
 * (src/mem/cache/prefetch/base.cc) and PcCountTracker.
 */

#include "mem/miss_classifier/miss_classifier.hh"

#include <string>

#include "base/logging.hh"
#include "base/trace.hh"
#include "debug/MissClassifier.hh"
#include "params/MissClassifier.hh"

namespace gem5
{

using missclass::MissClass;
using missclass::NumClasses;

namespace
{

unsigned
linesOf(const MissClassifierParams &p)
{
    fatal_if(p.block_size == 0 || p.size % p.block_size,
             "MissClassifier: size must be a multiple of block_size");
    unsigned lines = p.size / p.block_size;
    fatal_if(p.assoc == 0 || lines % p.assoc,
             "MissClassifier: line count must be a multiple of assoc");
    return lines;
}

std::vector<std::pair<unsigned, unsigned>>
streamCfgsOf(const MissClassifierParams &p)
{
    std::vector<std::pair<unsigned, unsigned>> cfgs;
    for (unsigned w : p.shadow_stream_ways)
        for (unsigned d : p.shadow_stream_depths)
            cfgs.emplace_back(w, d);
    return cfgs;
}

} // anonymous namespace

MissClassifier::MissClassifier(const MissClassifierParams &p)
    : ProbeListenerObject(p),
      victim(p.victim),
      blkSize(p.block_size),
      shadow(linesOf(p), p.assoc, p.shadow_sizes, streamCfgsOf(p),
             p.page_bytes / p.block_size),
      stats(this, p.shadow_sizes, streamCfgsOf(p))
{
    fatal_if(p.shadow_sizes.size() > 64 || streamCfgsOf(p).size() > 64,
             "MissClassifier: at most 64 shadow configurations each");
}

void
MissClassifier::regProbeListeners()
{
    using CacheListener = ProbeListenerArg<MissClassifier,
                                           CacheAccessProbeArg>;
    connectListener<CacheListener>(this, "Hit", &MissClassifier::onHit);
    connectListener<CacheListener>(this, "Miss", &MissClassifier::onMiss);
    connectListener<CacheListener>(this, "Fill", &MissClassifier::onFill);
    if (victim) {
        using VcListener = ProbeListenerArg<MissClassifier, Addr>;
        listeners.push_back(victim->getProbeManager()->connect<VcListener>(
            this, "Hit", &MissClassifier::onVictimHit));
        listeners.push_back(victim->getProbeManager()->connect<VcListener>(
            this, "StreamHit", &MissClassifier::onStreamHit));
    }
}

bool
MissClassifier::isDemand(const PacketPtr pkt)
{
    return (pkt->isRead() || pkt->isWrite()) &&
        !pkt->req->isUncacheable() && !pkt->req->isCacheMaintenance() &&
        !pkt->isCleanEviction() && !pkt->isEviction() &&
        !pkt->req->isPrefetch();
}

void
MissClassifier::shadowAccess(Addr line_addr)
{
    missclass::ShadowSystem::Result r;
    shadow.access(line_addr / blkSize, r);
    ++stats.accesses;
    if (!r.miss)
        return;
    ++stats.shadowMisses[r.cls];
    for (size_t i = 0; i < shadow.sizes.size(); ++i) {
        if (r.vcHitMask >> i & 1) {
            ++stats.shadowVcHits[i];
            if (r.cls == missclass::Conflict)
                ++stats.shadowVcConflictHits[i];
        }
        if (r.mcHitMask >> i & 1) {
            ++stats.shadowMcHits[i];
            if (r.cls == missclass::Conflict)
                ++stats.shadowMcConflictHits[i];
        }
    }
    for (size_t i = 0; i < shadow.streamCfgs.size(); ++i) {
        if (r.sbHitMask >> i & 1) {
            ++stats.shadowSbHits[i];
            if (r.cls == missclass::Conflict)
                ++stats.shadowSbConflictHits[i];
        }
    }
}

void
MissClassifier::onHit(const CacheAccessProbeArg &arg)
{
    const PacketPtr pkt = arg.pkt;
    if (!isDemand(pkt))
        return;
    Addr line = pkt->getBlockAddr(blkSize);
    pending.erase(line);        // present again (e.g. after an upgrade)
    shadowAccess(line);
}

void
MissClassifier::onMiss(const CacheAccessProbeArg &arg)
{
    const PacketPtr pkt = arg.pkt;
    if (!isDemand(pkt))
        return;
    Addr line = pkt->getBlockAddr(blkSize);
    if (pending.count(line)) {
        // merged into an outstanding MSHR: not a new line miss
        ++stats.mergedMisses;
    } else if (arg.cache.inCache(line, pkt->isSecure())) {
        // write to a non-writable copy: a coherence upgrade, not a 3C miss
        ++stats.upgradeMisses;
    } else {
        MissClass c = shadow.classify(line / blkSize);
        pending.emplace(line, c);
        ++stats.misses[c];
        DPRINTF(MissClassifier, "miss %#x %s\n", line,
                missclass::className(c));
    }
    shadowAccess(line);
}

void
MissClassifier::onFill(const CacheAccessProbeArg &arg)
{
    pending.erase(arg.pkt->getBlockAddr(blkSize));
}

void
MissClassifier::onVictimHit(const Addr &line_addr)
{
    auto it = pending.find(line_addr);
    if (it == pending.end()) {
        ++stats.victimHitsUnmatched;
        return;
    }
    ++stats.victimHits[it->second];
}

void
MissClassifier::onStreamHit(const Addr &line_addr)
{
    auto it = pending.find(line_addr);
    if (it == pending.end()) {
        ++stats.streamHitsUnmatched;
        return;
    }
    ++stats.streamHits[it->second];
}

MissClassifier::ClassifierStats::ClassifierStats(
        statistics::Group *parent, const std::vector<unsigned> &sizes,
        const std::vector<std::pair<unsigned, unsigned>> &stream_cfgs)
    : statistics::Group(parent),
      ADD_STAT(accesses, statistics::units::Count::get(),
               "demand L1 accesses observed"),
      ADD_STAT(misses, statistics::units::Count::get(),
               "real L1 line misses by 3C class"),
      ADD_STAT(mergedMisses, statistics::units::Count::get(),
               "misses merged into an outstanding MSHR (not classified)"),
      ADD_STAT(upgradeMisses, statistics::units::Count::get(),
               "write misses on a present, non-writable line"),
      ADD_STAT(victimHits, statistics::units::Count::get(),
               "real victim-cache hits by class of the miss served"),
      ADD_STAT(victimHitsUnmatched, statistics::units::Count::get(),
               "victim-cache hits with no classified miss outstanding"),
      ADD_STAT(streamHits, statistics::units::Count::get(),
               "real stream-buffer hits by class of the miss served"),
      ADD_STAT(streamHitsUnmatched, statistics::units::Count::get(),
               "stream-buffer hits with no classified miss outstanding"),
      ADD_STAT(shadowMisses, statistics::units::Count::get(),
               "modelled L1 misses by 3C class"),
      ADD_STAT(shadowVcHits, statistics::units::Count::get(),
               "shadow victim-cache hits, by entries"),
      ADD_STAT(shadowVcConflictHits, statistics::units::Count::get(),
               "shadow victim-cache hits on conflict misses, by entries"),
      ADD_STAT(shadowMcHits, statistics::units::Count::get(),
               "shadow miss-cache hits, by entries"),
      ADD_STAT(shadowMcConflictHits, statistics::units::Count::get(),
               "shadow miss-cache hits on conflict misses, by entries"),
      ADD_STAT(shadowSbHits, statistics::units::Count::get(),
               "shadow stream-buffer hits, by ways and depth"),
      ADD_STAT(shadowSbConflictHits, statistics::units::Count::get(),
               "shadow stream-buffer hits on conflict misses")
{
    for (auto *v : {&shadowSbHits, &shadowSbConflictHits}) {
        v->init(stream_cfgs.size());
        for (size_t i = 0; i < stream_cfgs.size(); ++i)
            v->subname(i, "w" + std::to_string(stream_cfgs[i].first) +
                       "_d" + std::to_string(stream_cfgs[i].second));
    }
    for (auto *v : {&misses, &victimHits, &streamHits, &shadowMisses}) {
        v->init(NumClasses);
        for (int c = 0; c < NumClasses; ++c)
            v->subname(c, missclass::className(c));
    }
    for (auto *v : {&shadowVcHits, &shadowVcConflictHits, &shadowMcHits,
                    &shadowMcConflictHits}) {
        v->init(sizes.size());
        for (size_t i = 0; i < sizes.size(); ++i)
            v->subname(i, "e" + std::to_string(sizes[i]));
    }
}

} // namespace gem5
