/*
 * ECE 401 Fall 2026 -- gem5 victim cache (original student work).
 *
 * A small fully associative buffer spliced between an L1 data cache and
 * the next level (Jouppi, ISCA 1990, Section 3.2):
 *
 *   L1D.mem_side -> VictimCache.cpu_side
 *   VictimCache.mem_side -> L2 crossbar
 *
 * The L1 must run with writeback_clean = True so every eviction (clean or
 * dirty) reaches this object as a WritebackClean/WritebackDirty packet.
 *
 * Behaviour:
 *  - L1 evictions are absorbed and stored with the coherence state the L1
 *    held (Modified, Exclusive or Shared); the LRU entry that falls out is
 *    sent downstream as the L1 would have sent it (WritebackDirty for
 *    dirty data, CleanEvict otherwise).
 *  - An L1 read miss (ReadSharedReq / ReadExReq) that hits returns the
 *    line after hit_latency cycles and removes it from the buffer (the
 *    swap: the L1's own victim arrives next as an insertion).
 *  - Misses are forwarded cut-through, in the same tick and with their
 *    timing untouched (the lookup is done in parallel), so a miss costs
 *    exactly what it costs without the victim cache. Responses from below
 *    are passed back the same way.
 *  - Lines pushed out of the buffer wait in a small write buffer and are
 *    sent only when no forwarded request is waiting (or the write buffer
 *    is full) -- the same read-over-writeback priority as BaseCache's
 *    MSHR vs. write-buffer arbitration. A request to a line still waiting
 *    there cancels it if clean, or sends it first if dirty.
 *  - Owned lines (dirty but shared) bypass the buffer, because a gem5
 *    cache fill can never install a line as Owned.
 *  - Any other request that touches a buffered line first evicts that
 *    line downstream, then is forwarded unchanged.
 *  - Snoops are forwarded to the L1 and then applied to the buffer and
 *    write buffer like a cache would (set hasSharers, invalidate, supply
 *    dirty data).
 *
 * Together, L1 and buffer behave as one cache to the crossbar's snoop
 * filter: a line is "held" by this port iff it is in the L1, the buffer,
 * or an eviction not yet sent. Only timing mode is supported.
 *
 * Stream buffers (Jouppi Section 4, optional, streams > 0):
 *  - An L1 miss that hits neither the victim buffer nor a stream-buffer
 *    head is forwarded and (re)starts the LRU stream buffer at miss + 1,
 *    which prefetches up to stream_depth sequential lines. Prefetches have
 *    the lowest priority downstream; a stream started by a load miss asks
 *    for a clean copy (ReadCleanReq), one started by a store miss for a
 *    line it may own (ReadSharedReq) -- see prefetch_policy. At most
 *    streams x stream_depth prefetches are in flight: a flushed stream's
 *    outstanding fetches keep their slots until the data returns.
 *  - Optional allocation filter (stream_filter > 0, beyond the paper): a
 *    miss restarts a stream only if the previous line missed recently, so
 *    random, strided and ping-pong misses no longer flush useful streams
 *    or waste bandwidth on prefetches.
 *  - A miss that matches a head is served from it after hit_latency; if the
 *    prefetch is still in flight the miss waits for it. The stream then
 *    shifts and prefetches its next line.
 *  - The snoop filter allows one outstanding request per line per port, so
 *    every line has a single place below the L1: in the L1, the victim
 *    buffer, one stream entry, one forwarded request or one pending
 *    eviction. Lines in any of those are never prefetched, a miss on a line
 *    being prefetched always waits for that prefetch (counted separately
 *    when it is not at a head), and an L1 eviction of a line drops (or, in
 *    flight, poisons) the prefetched copy, which may be stale.
 *  - Unused clean prefetched lines are dropped silently (see
 *    discardPrefetched): the snoop filter may over-approximate, never
 *    under-approximate, what this port holds.
 */

#ifndef __MEM_VICTIM_CACHE_VICTIM_CACHE_HH__
#define __MEM_VICTIM_CACHE_VICTIM_CACHE_HH__

#include <deque>
#include <map>
#include <set>
#include <utility>
#include <vector>

#include "base/statistics.hh"
#include "mem/port.hh"
#include "mem/qport.hh"
#include "mem/victim_cache/victim_buffer.hh"
#include "sim/clocked_object.hh"
#include "sim/probe/probe.hh"

namespace gem5
{

struct VictimCacheParams;
class BaseCache;

class VictimCache : public ClockedObject
{
  public:
    VictimCache(const VictimCacheParams &params);

    void init() override;
    void regProbePoints() override;

    Port &getPort(const std::string &if_name,
                  PortID idx=InvalidPortID) override;

  private:
    class CpuSidePort : public QueuedResponsePort
    {
      public:
        CpuSidePort(const std::string &_name, VictimCache &_parent);

      protected:
        Tick recvAtomic(PacketPtr pkt) override;
        bool recvTimingReq(PacketPtr pkt) override;
        void recvFunctional(PacketPtr pkt) override;
        bool recvTimingSnoopResp(PacketPtr pkt) override;
        AddrRangeList getAddrRanges() const override;
        bool tryTiming(PacketPtr pkt) override { return true; }

      private:
        VictimCache &parent;
    };

    /** Request side with its own read-priority scheduler. */
    class MemSidePort : public RequestPort
    {
      public:
        MemSidePort(const std::string &_name, VictimCache &_parent);

      protected:
        bool recvTimingResp(PacketPtr pkt) override;
        void recvTimingSnoopReq(PacketPtr pkt) override;
        void recvFunctionalSnoop(PacketPtr pkt) override;
        Tick recvAtomicSnoop(PacketPtr pkt) override;
        void recvReqRetry() override;
        void recvRetrySnoopResp() override;
        void recvRangeChange() override;
        // the L1 above is a snooping cache, so we must see snoops
        bool isSnooping() const override { return true; }

      private:
        VictimCache &parent;
    };

    bool handleTimingReq(PacketPtr pkt);
    void handleTimingSnoopReq(PacketPtr pkt);
    void handleFunctional(PacketPtr pkt, bool from_cpu_side);

    /** Store an L1 writeback; push out the LRU line if needed. */
    void insertVictim(PacketPtr wb);

    /** Hit path: turn the L1's miss request into a response. */
    void respondFromBuffer(PacketPtr pkt, victim::Line *line);

    /** Answer an L1 miss with @p line at @p when (M/E/S hand-off). */
    void respondWithLine(PacketPtr pkt, const victim::Line &line, Tick when);

    /** Forward an L1 request, remembering it while it is outstanding. */
    void forwardDemand(PacketPtr pkt);

    /** What a snoop did to a line we hold. */
    enum class SnoopAction { Keep, Remove, WriteOut };
    SnoopAction applySnoop(PacketPtr pkt, victim::Line &line);

    // ---- stream buffers
    using LineKey = std::pair<Addr, bool>;      // block address, secure

    struct Prefetch
    {
        enum State { Queued, InFlight, Valid } state = Queued;
        victim::Line line;          // addr/secure always; data when Valid
        PacketPtr pkt = nullptr;    // the request while Queued/InFlight
        PacketPtr waiter = nullptr; // L1 miss waiting for this line
        int stream = -1;            // owning stream buffer, -1 = none
        bool poisoned = false;      // data may be stale: never use it
        Tick readyAt = 0;           // when the arrived data is usable
    };

    struct Stream
    {
        std::deque<Addr> fifo;      // head = front
        Addr next = 0;              // next line to prefetch
        Addr limit = 0;             // stop before this address
        bool secure = false;
        bool forWrite = false;      // started by a store miss
        uint64_t lastUse = 0;
    };

    enum class StreamResult { Miss, Served, ForwardedNoAlloc };

    bool streamsEnabled() const { return !streams.empty(); }
    StreamResult streamLookup(PacketPtr pkt);
    void allocateStream(Addr miss_addr, bool secure, bool for_write);
    void fillStream(int s);
    bool canPrefetch(Addr addr, bool secure);
    void issuePrefetch(Addr addr, bool secure, int s);
    /** Remove the entry from its stream (if any) and refill that stream. */
    void detachFromStream(Prefetch &p);
    /** Delete a prefetch that was never sent. */
    void cancelQueued(Prefetch &p);
    /** A stream entry is being flushed (unused). */
    void dropPrefetch(std::map<LineKey, Prefetch>::iterator it);
    /** Throw away an arrived, unused prefetched line. */
    void discardPrefetched(std::map<LineKey, Prefetch>::iterator it);
    void handlePrefetchResp(PacketPtr pkt);
    /** The L1 is evicting this line: our prefetched copy may be stale. */
    void l1Evicting(Addr addr, bool secure);
    bool pendingEvictionFor(Addr addr, bool secure) const;

    /** Build the packet the L1 would have sent to evict this line. */
    PacketPtr makeEvictPacket(const victim::Line &line);

    /**
     * Send a line downstream. Urgent evictions (they must precede a
     * request we are about to forward) join the request queue; the rest
     * wait in the write buffer.
     */
    void evictDownstream(const victim::Line &line, bool urgent);

    /** Before forwarding @p pkt: resolve a pending eviction of its line. */
    void resolvePendingEviction(PacketPtr pkt);

    /** Snoop against evictions not yet sent; true if one matched. */
    bool snoopPendingEvictions(PacketPtr pkt);

    /** Answer a snoop with (dirty) data we hold. */
    void sendSnoopData(PacketPtr pkt, const uint8_t *data);

    /** Queue a request downstream and try to send. */
    void forwardRequest(PacketPtr pkt);

    /** Send as much as the crossbar accepts: requests before evictions. */
    void trySendRequests();

    const unsigned blkSize;
    const Cycles hitLatency;
    const unsigned writeBuffers;
    const bool hasVictim;

    victim::VictimBuffer buffer;

    /** "Hit" probe: line address of every victim-cache hit. */
    ProbePointArg<Addr> *ppHit = nullptr;
    /** "StreamHit" probe: line address of every stream-buffer hit. */
    ProbePointArg<Addr> *ppStreamHit = nullptr;

    /** Forwarded L1 requests and urgent evictions, in order. */
    std::deque<PacketPtr> requestQueue;
    /** Buffer evictions waiting for an idle request queue (FIFO). */
    std::deque<PacketPtr> writeBuffer;
    /** Stream-buffer prefetches, sent only when no request waits. */
    std::deque<PacketPtr> prefetchQueue;
    /** Forwarded L1 requests still waiting for their response. */
    std::multiset<LineKey> outstanding;

    const unsigned streamDepth;
    const bool headOnly;
    enum class PrefetchPolicy { Clean, Shared, Adaptive };
    const PrefetchPolicy prefetchPolicy;
    const Addr pageBytes;
    BaseCache *l1;
    RequestorID prefetchRequestor;
    std::vector<Stream> streams;
    std::map<LineKey, Prefetch> prefetches;
    uint64_t streamClock = 0;
    /**
     * Prefetches sent and not yet answered, including ones whose stream
     * was flushed meanwhile. Capped at streams x depth, the number of
     * entries that can track a fetch in hardware.
     */
    unsigned inFlightPrefetches = 0;
    unsigned maxInFlightPrefetches = 0;
    /** Allocation filter: recent misses no buffer served (0 = off). */
    const unsigned filterEntries;
    std::deque<LineKey> missHistory;
    /** Record a miss; true if it may start a stream. */
    bool filterAllows(Addr blk_addr, bool secure);
    AddrRangeList memRanges;
    bool waitingOnRetry = false;
    bool inTrySend = false;

    CpuSidePort cpuSidePort;
    MemSidePort memSidePort;

    RespPacketQueue respQueue;
    SnoopRespPacketQueue snoopRespQueue;

    struct VictimCacheStats : public statistics::Group
    {
        VictimCacheStats(statistics::Group *parent);

        statistics::Scalar lookups;
        statistics::Scalar hits;
        statistics::Scalar misses;
        statistics::Formula hitRate;
        statistics::Scalar insertions;
        statistics::Scalar dirtyEvictions;
        statistics::Scalar cleanEvictions;
        statistics::Scalar ownedBypasses;
        statistics::Scalar flushesOnOtherReq;
        statistics::Scalar writeBufferFullSends;
        statistics::Scalar pendingCleanCancelled;
        statistics::Scalar pendingDirtyForced;
        statistics::Scalar snoopHits;
        statistics::Scalar snoopDataResponses;
        statistics::Scalar snoopInvalidations;

        statistics::Scalar streamLookups;
        statistics::Scalar streamHits;
        statistics::Scalar streamLateHits;
        statistics::Scalar streamHitsNotIssued;
        statistics::Scalar streamNonHeadWaits;
        statistics::Scalar streamRefetches;
        statistics::Scalar streamAllocations;
        statistics::Scalar streamAllocFiltered;
        statistics::Scalar prefetchesIssued;
        statistics::Scalar prefetchesSkipped;
        statistics::Scalar prefetchesUnused;
        statistics::Scalar prefetchesOrphaned;
        statistics::Scalar prefetchesPoisoned;
        statistics::Scalar prefetchesStaleDropped;
        statistics::Scalar snoopInflight;
    } stats;
};

} // namespace gem5

#endif // __MEM_VICTIM_CACHE_VICTIM_CACHE_HH__
