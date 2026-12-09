/*
 * ECE 401 Fall 2026 -- gem5 victim cache and stream buffers (original
 * student work). See victim_cache.hh for the design. Coherence handling
 * follows Cache::satisfyRequest, Cache::handleSnoop and the write-buffer
 * case of Cache::recvTimingSnoopReq (src/mem/cache/cache.cc); the
 * response-port plumbing follows gem5's MemDelay (src/mem/mem_delay.cc).
 */

#include "mem/victim_cache/victim_cache.hh"

#include <algorithm>

#include "base/logging.hh"
#include "base/trace.hh"
#include "debug/VictimCache.hh"
#include "mem/cache/base.hh"
#include "params/VictimCache.hh"
#include "sim/system.hh"

namespace gem5
{

VictimCache::VictimCache(const VictimCacheParams &p)
    : ClockedObject(p),
      blkSize(p.block_size),
      hitLatency(p.hit_latency),
      writeBuffers(p.write_buffers),
      hasVictim(p.entries > 0),
      // the line store needs at least one slot; unused when entries == 0
      buffer(std::max(p.entries, 1u), p.block_size),
      streamDepth(p.stream_depth),
      headOnly(p.stream_head_only),
      prefetchPolicy(p.prefetch_policy == "clean" ? PrefetchPolicy::Clean :
                     p.prefetch_policy == "shared" ? PrefetchPolicy::Shared :
                     PrefetchPolicy::Adaptive),
      pageBytes(p.page_bytes),
      l1(p.l1),
      prefetchRequestor(p.system->getRequestorId(this, "stream")),
      streams(p.streams),
      filterEntries(p.stream_filter),
      cpuSidePort(name() + ".cpu_side", *this),
      memSidePort(name() + ".mem_side", *this),
      respQueue(*this, cpuSidePort),
      snoopRespQueue(*this, memSidePort),
      stats(this)
{
    maxInFlightPrefetches = p.streams * p.stream_depth;
    fatal_if(p.entries == 0 && p.streams == 0,
             "%s: needs victim entries and/or stream buffers", name());
    fatal_if(p.write_buffers < 1, "%s: write_buffers must be >= 1", name());
    fatal_if(p.streams > 0 && (p.stream_depth < 1 || !p.l1),
             "%s: stream buffers need stream_depth >= 1 and the l1 param",
             name());
    fatal_if(p.prefetch_policy != "clean" && p.prefetch_policy != "shared" &&
             p.prefetch_policy != "adaptive",
             "%s: prefetch_policy must be clean, shared or adaptive", name());
    fatal_if(pageBytes && (pageBytes % blkSize),
             "%s: page_bytes must be a multiple of the line size", name());
    inform("%s: %u-entry victim cache, %u x %u-line stream buffers "
           "(%s), %u B lines, %u-cycle hit\n", name(), p.entries,
           p.streams, p.stream_depth, headOnly ? "head only" : "all entries",
           blkSize, (unsigned)hitLatency);
}

void
VictimCache::init()
{
    fatal_if(!cpuSidePort.isConnected() || !memSidePort.isConnected(),
             "%s is not connected on both sides", name());
    cpuSidePort.sendRangeChange();
}

Port &
VictimCache::getPort(const std::string &if_name, PortID idx)
{
    if (if_name == "cpu_side")
        return cpuSidePort;
    if (if_name == "mem_side")
        return memSidePort;
    return ClockedObject::getPort(if_name, idx);
}

// ------------------------------------------------- downstream sending

void
VictimCache::forwardRequest(PacketPtr pkt)
{
    requestQueue.push_back(pkt);
    trySendRequests();
}

void
VictimCache::forwardDemand(PacketPtr pkt)
{
    if (pkt->needsResponse() && !pkt->cacheResponding())
        outstanding.insert({pkt->getBlockAddr(blkSize), pkt->isSecure()});
    forwardRequest(pkt);
}

void
VictimCache::trySendRequests()
{
    // sending can call back into us (e.g. a snoop): let the outer loop
    // pick up anything queued meanwhile
    if (inTrySend)
        return;
    inTrySend = true;
    while (!waitingOnRetry) {
        // priority: a full write buffer, demand requests, the remaining
        // evictions, then prefetches. Prefetches are speculative and only
        // use bandwidth nothing else wants: ahead of evictions they kept
        // the write buffer full, and a full write buffer delays demand
        // misses (matmul: 10x more full-buffer sends, 2x miss latency).
        std::deque<PacketPtr> *q;
        if (!writeBuffer.empty() && writeBuffer.size() >= writeBuffers)
            q = &writeBuffer;
        else if (!requestQueue.empty())
            q = &requestQueue;
        else if (!writeBuffer.empty())
            q = &writeBuffer;
        else if (!prefetchQueue.empty() &&
                 inFlightPrefetches < maxInFlightPrefetches)
            q = &prefetchQueue;
        else
            break;
        PacketPtr pkt = q->front();
        q->pop_front();
        if (!memSidePort.sendTimingReq(pkt)) {
            q->push_front(pkt);
            waitingOnRetry = true;
            break;
        }
        if (q == &writeBuffer && !requestQueue.empty())
            ++stats.writeBufferFullSends;
        if (q == &prefetchQueue) {
            auto it = prefetches.find({pkt->getAddr(), pkt->isSecure()});
            assert(it != prefetches.end() && it->second.pkt == pkt);
            it->second.state = Prefetch::InFlight;
            ++inFlightPrefetches;
        }
    }
    inTrySend = false;
}

PacketPtr
VictimCache::makeEvictPacket(const victim::Line &line)
{
    RequestPtr req = std::make_shared<Request>(
        line.addr, blkSize, 0, Request::wbRequestorId);
    if (line.secure)
        req->setFlags(Request::SECURE);

    PacketPtr pkt;
    if (line.dirty) {
        // as BaseCache::writebackBlk: no hasSharers means we pass the
        // line on in the Modified state
        pkt = new Packet(req, MemCmd::WritebackDirty);
        if (!line.writable)
            pkt->setHasSharers();
        pkt->allocate();
        pkt->setDataFromBlock(line.data.data(), blkSize);
        ++stats.dirtyEvictions;
    } else {
        // as BaseCache::cleanEvictBlk
        pkt = new Packet(req, MemCmd::CleanEvict);
        pkt->allocate();
        ++stats.cleanEvictions;
    }
    return pkt;
}

void
VictimCache::evictDownstream(const victim::Line &line, bool urgent)
{
    PacketPtr pkt = makeEvictPacket(line);
    DPRINTF(VictimCache, "evict %s%s\n", pkt->print(),
            urgent ? " (urgent)" : "");
    if (urgent) {
        forwardRequest(pkt);
    } else {
        writeBuffer.push_back(pkt);
        trySendRequests();
    }
}

void
VictimCache::resolvePendingEviction(PacketPtr pkt)
{
    const Addr blk_addr = pkt->getBlockAddr(blkSize);
    for (auto it = writeBuffer.begin(); it != writeBuffer.end(); ++it) {
        PacketPtr wb = *it;
        if (wb->getAddr() != blk_addr || wb->isSecure() != pkt->isSecure())
            continue;
        writeBuffer.erase(it);
        if (wb->cmd == MemCmd::CleanEvict) {
            // the snoop filter still counts the line as ours and the
            // request refetches it anyway: the CleanEvict is moot
            ++stats.pendingCleanCancelled;
            delete wb;
        } else {
            // dirty data must reach the next level before the request
            ++stats.pendingDirtyForced;
            requestQueue.push_back(wb);
        }
        return;   // at most one pending eviction per line
    }
}

bool
VictimCache::pendingEvictionFor(Addr addr, bool secure) const
{
    for (const auto *q : {&writeBuffer, &requestQueue}) {
        for (PacketPtr wb : *q) {
            if (wb->isEviction() && wb->getAddr() == addr &&
                wb->isSecure() == secure)
                return true;
        }
    }
    return false;
}

// ------------------------------------------------------------ buffer

void
VictimCache::insertVictim(PacketPtr wb)
{
    assert(wb->getSize() == blkSize);
    victim::Line displaced;
    const bool dirty = wb->cmd == MemCmd::WritebackDirty;
    const bool writable = !wb->hasSharers();
    DPRINTF(VictimCache, "insert %#x dirty=%d writable=%d\n",
            wb->getAddr(), dirty, writable);
    ++stats.insertions;
    if (buffer.insert(wb->getAddr(), wb->isSecure(),
                      wb->getConstPtr<uint8_t>(), dirty, writable,
                      displaced)) {
        evictDownstream(displaced, false);
    }
}

void
VictimCache::respondWithLine(PacketPtr pkt, const victim::Line &line,
                             Tick when)
{
    // Same state hand-off as Cache::satisfyRequest for a request from an
    // upper-level cache, so the L1 installs the line as M, E or S.
    if (line.writable) {
        if (line.dirty)
            pkt->setCacheResponding();   // -> Modified
        // else -> Exclusive (no flags)
    } else {
        assert(!line.dirty);             // Owned lines are never stored
        assert(!pkt->needsWritable());
        pkt->setHasSharers();            // -> Shared
    }
    pkt->headerDelay = pkt->payloadDelay = 0;
    pkt->makeTimingResponse();
    pkt->setDataFromBlock(line.data.data(), blkSize);
    DPRINTF(VictimCache, "respond %s\n", pkt->print());
    cpuSidePort.schedTimingResp(pkt, when);
}

void
VictimCache::respondFromBuffer(PacketPtr pkt, victim::Line *line)
{
    const Tick when = clockEdge(hitLatency) + pkt->headerDelay +
        pkt->payloadDelay;
    respondWithLine(pkt, *line, when);
    buffer.remove(line);
}

// ---------------------------------------------------- stream buffers

bool
VictimCache::canPrefetch(Addr addr, bool secure)
{
    // every line has one place below the L1 (see victim_cache.hh)
    if (prefetches.count({addr, secure}) || outstanding.count({addr, secure}))
        return false;
    if (hasVictim && buffer.find(addr, secure))
        return false;
    if (pendingEvictionFor(addr, secure))
        return false;
    return !l1->inCache(addr, secure) && !l1->inMissQueue(addr, secure);
}

void
VictimCache::issuePrefetch(Addr addr, bool secure, int s)
{
    RequestPtr req = std::make_shared<Request>(addr, blkSize, 0,
                                               prefetchRequestor);
    if (secure)
        req->setFlags(Request::SECURE);
    const bool clean = prefetchPolicy == PrefetchPolicy::Clean ||
        (prefetchPolicy == PrefetchPolicy::Adaptive && !streams[s].forWrite);
    PacketPtr pkt = new Packet(req, clean ? MemCmd::ReadCleanReq
                                          : MemCmd::ReadSharedReq);
    pkt->allocate();

    Prefetch &p = prefetches[{addr, secure}];
    p.line.addr = addr;
    p.line.secure = secure;
    p.pkt = pkt;
    p.stream = s;
    streams[s].fifo.push_back(addr);
    prefetchQueue.push_back(pkt);
    ++stats.prefetchesIssued;
    DPRINTF(VictimCache, "prefetch %#x (stream %d)\n", addr, s);
}

void
VictimCache::fillStream(int s)
{
    Stream &st = streams[s];
    if (memRanges.empty())
        memRanges = memSidePort.getAddrRanges();
    unsigned tries = 0;
    while (st.fifo.size() < streamDepth && st.next < st.limit &&
           tries++ < 2 * streamDepth) {
        const Addr a = st.next;
        bool in_range = false;
        for (const auto &r : memRanges)
            in_range = in_range || r.contains(a);
        if (!in_range) {
            st.limit = st.next;
            break;
        }
        st.next += blkSize;
        if (canPrefetch(a, st.secure))
            issuePrefetch(a, st.secure, s);
        else
            ++stats.prefetchesSkipped;
    }
    trySendRequests();
}

void
VictimCache::cancelQueued(Prefetch &p)
{
    assert(p.state == Prefetch::Queued);
    auto it = std::find(prefetchQueue.begin(), prefetchQueue.end(), p.pkt);
    assert(it != prefetchQueue.end());
    prefetchQueue.erase(it);
    delete p.pkt;
    p.pkt = nullptr;
}

void
VictimCache::detachFromStream(Prefetch &p)
{
    if (p.stream < 0)
        return;
    Stream &st = streams[p.stream];
    auto it = std::find(st.fifo.begin(), st.fifo.end(), p.line.addr);
    assert(it != st.fifo.end());
    st.fifo.erase(it);
    const int s = p.stream;
    p.stream = -1;
    fillStream(s);
}

void
VictimCache::dropPrefetch(std::map<LineKey, Prefetch>::iterator it)
{
    Prefetch &p = it->second;
    p.stream = -1;     // the caller handles (or is flushing) the stream
    switch (p.state) {
      case Prefetch::Queued:
        cancelQueued(p);
        prefetches.erase(it);
        break;
      case Prefetch::InFlight:
        // must still arrive (one request per line); dealt with then
        break;
      case Prefetch::Valid:
        // never used: clean (or, rarely, dirty) data nobody asked for
        ++stats.prefetchesUnused;
        discardPrefetched(it);
        break;
    }
}

void
VictimCache::discardPrefetched(std::map<LineKey, Prefetch>::iterator it)
{
    Prefetch &p = it->second;
    if (p.line.dirty) {
        // only possible after a cache-to-cache transfer: the data must
        // not be lost
        evictDownstream(p.line, false);
    }
    // A clean line is dropped silently. A CleanEvict would make the snoop
    // filter forget this port, and the L1 may still be about to write the
    // same line back (it sat in the L1's write buffer when we prefetched);
    // that writeback would then come from a "non-holder" and panic the
    // crossbar. Leaving the filter over-approximate only costs a snoop.
    prefetches.erase(it);
}

void
VictimCache::allocateStream(Addr miss_addr, bool secure, bool for_write)
{
    int lru = 0;
    for (int s = 1; s < (int)streams.size(); ++s)
        if (streams[s].lastUse < streams[lru].lastUse)
            lru = s;
    Stream &st = streams[lru];
    for (Addr a : st.fifo) {
        auto it = prefetches.find({a, st.secure});
        assert(it != prefetches.end());
        dropPrefetch(it);
    }
    st.fifo.clear();
    st.secure = secure;
    st.forWrite = for_write;
    st.next = miss_addr + blkSize;
    st.limit = pageBytes ? (miss_addr & ~(pageBytes - 1)) + pageBytes
                         : MaxAddr;
    st.lastUse = ++streamClock;
    ++stats.streamAllocations;
    fillStream(lru);
}

bool
VictimCache::filterAllows(Addr blk_addr, bool secure)
{
    if (!filterEntries)
        return true;
    // a unit-stride filter: the previous line must have missed recently
    const LineKey prev{blk_addr - blkSize, secure};
    const bool sequential = blk_addr >= blkSize &&
        std::find(missHistory.begin(), missHistory.end(), prev) !=
            missHistory.end();
    missHistory.push_back({blk_addr, secure});
    if (missHistory.size() > filterEntries)
        missHistory.pop_front();
    if (!sequential)
        ++stats.streamAllocFiltered;
    return sequential;
}

VictimCache::StreamResult
VictimCache::streamLookup(PacketPtr pkt)
{
    ++stats.streamLookups;
    const Addr blk_addr = pkt->getBlockAddr(blkSize);
    auto it = prefetches.find({blk_addr, pkt->isSecure()});
    if (it == prefetches.end())
        return StreamResult::Miss;
    Prefetch &p = it->second;

    const bool at_head = p.stream >= 0 &&
        streams[p.stream].fifo.front() == blk_addr;
    const bool usable_pos = at_head || (p.stream >= 0 && !headOnly);
    if (p.stream >= 0 && usable_pos)
        streams[p.stream].lastUse = ++streamClock;

    switch (p.state) {
      case Prefetch::Valid:
        if (usable_pos && (p.line.writable || !pkt->needsWritable())) {
            ++stats.streamHits;
            ppStreamHit->notify(blk_addr);
            // a line that has just arrived may still be streaming in
            const Tick when = std::max(
                clockEdge(hitLatency) + pkt->headerDelay + pkt->payloadDelay,
                p.readyAt + cyclesToTicks(hitLatency));
            respondWithLine(pkt, p.line, when);
            detachFromStream(p);
            prefetches.erase(it);
            return StreamResult::Served;
        }
        // not visible to this lookup: the L1 is about to fetch the line
        // itself, so our copy simply goes away (it stays held by the port)
        ++stats.prefetchesStaleDropped;
        detachFromStream(p);
        prefetches.erase(it);
        return StreamResult::Miss;

      case Prefetch::Queued:
        // never sent: the demand goes down in its place
        cancelQueued(p);
        detachFromStream(p);
        prefetches.erase(it);
        if (usable_pos) {
            ++stats.streamHitsNotIssued;
            return StreamResult::ForwardedNoAlloc;
        }
        return StreamResult::Miss;

      case Prefetch::InFlight:
        // one request per line per port: the miss has to wait for it
        assert(!p.waiter);
        if (usable_pos)
            ++stats.streamLateHits;
        else
            ++stats.streamNonHeadWaits;
        detachFromStream(p);
        pkt->headerDelay = pkt->payloadDelay = 0;
        p.waiter = pkt;
        return StreamResult::Served;
    }
    return StreamResult::Miss;
}

void
VictimCache::handlePrefetchResp(PacketPtr pkt)
{
    auto it = prefetches.find({pkt->getAddr(), pkt->isSecure()});
    panic_if(it == prefetches.end() || it->second.pkt != pkt,
             "%s: unexpected prefetch response %s", name(), pkt->print());
    Prefetch &p = it->second;
    assert(p.state == Prefetch::InFlight);
    assert(inFlightPrefetches > 0);
    --inFlightPrefetches;
    // a tracking slot is free again; send at the end of this call
    struct SendLater
    {
        VictimCache &vc;
        ~SendLater() { vc.trySendRequests(); }
    } send_later{*this};

    // the state BaseCache::handleFill would give the line
    p.line.writable = !pkt->hasSharers();
    p.line.dirty = p.line.writable && pkt->cacheResponding();
    p.line.valid = true;
    p.line.data.assign(pkt->getConstPtr<uint8_t>(),
                       pkt->getConstPtr<uint8_t>() + blkSize);
    const Tick ready = pkt->headerDelay + pkt->payloadDelay;
    delete pkt;
    p.pkt = nullptr;
    p.state = Prefetch::Valid;
    p.readyAt = curTick() + ready;
    DPRINTF(VictimCache, "prefetch fill %#x%s\n", p.line.addr,
            p.poisoned ? " (poisoned)" : "");

    if (p.waiter) {
        PacketPtr w = p.waiter;
        assert(p.stream < 0);
        const bool read_miss = w->cmd == MemCmd::ReadSharedReq ||
            w->cmd == MemCmd::ReadExReq;
        if (read_miss && !p.poisoned &&
            (p.line.writable || !w->needsWritable())) {
            ppStreamHit->notify(p.line.addr);
            respondWithLine(w, p.line, clockEdge(hitLatency) + ready);
            prefetches.erase(it);
        } else {
            // cannot use it: send the request the normal way, now that our
            // request for the line has completed
            ++stats.streamRefetches;
            prefetches.erase(it);
            resolvePendingEviction(w);
            forwardDemand(w);
        }
        return;
    }
    if (p.poisoned) {
        // possibly stale; another copy (L1 writeback, victim buffer) may
        // exist in this port, so drop it silently
        ++stats.prefetchesPoisoned;
        detachFromStream(p);
        prefetches.erase(it);
        return;
    }
    if (p.stream < 0) {
        // its stream was flushed while it was in flight
        ++stats.prefetchesOrphaned;
        discardPrefetched(it);
    }
}

void
VictimCache::l1Evicting(Addr addr, bool secure)
{
    auto it = prefetches.find({addr, secure});
    if (it == prefetches.end())
        return;
    Prefetch &p = it->second;
    // the L1 had the line (its eviction was on its way when we decided to
    // prefetch): the eviction now owns the line, our copy may be stale
    ++stats.prefetchesStaleDropped;
    switch (p.state) {
      case Prefetch::Queued:
        cancelQueued(p);
        detachFromStream(p);
        prefetches.erase(it);
        break;
      case Prefetch::InFlight:
        p.poisoned = true;
        detachFromStream(p);
        break;
      case Prefetch::Valid:
        detachFromStream(p);
        prefetches.erase(it);
        break;
    }
}

// ------------------------------------------------------ request path

bool
VictimCache::handleTimingReq(PacketPtr pkt)
{
    const Addr blk_addr = pkt->getBlockAddr(blkSize);
    const bool from_l1_evict = pkt->isEviction();
    if (streamsEnabled() && from_l1_evict)
        l1Evicting(blk_addr, pkt->isSecure());

    victim::Line *line =
        hasVictim ? buffer.find(blk_addr, pkt->isSecure()) : nullptr;

    // 1) L1 evictions fill the buffer
    if (hasVictim && (pkt->cmd == MemCmd::WritebackDirty ||
                      pkt->cmd == MemCmd::WritebackClean)) {
        if (pkt->cmd == MemCmd::WritebackDirty && pkt->hasSharers()) {
            // Owned: cannot be handed back to the L1 later, pass it on
            ++stats.ownedBypasses;
            forwardRequest(pkt);
            return true;
        }
        insertVictim(pkt);
        delete pkt;
        return true;
    }

    // 2) L1 read misses look up the buffer, then the stream buffers
    const bool lookup = pkt->fromCache() && !pkt->cacheResponding() &&
        !pkt->req->isUncacheable() &&
        (pkt->cmd == MemCmd::ReadSharedReq || pkt->cmd == MemCmd::ReadExReq);
    bool allocate = false;
    if (lookup) {
        if (hasVictim) {
            ++stats.lookups;
            if (line && (line->writable || !pkt->needsWritable())) {
                ++stats.hits;
                ppHit->notify(blk_addr);
                respondFromBuffer(pkt, line);
                return true;
            }
            ++stats.misses;
        }
        if (streamsEnabled()) {
            switch (streamLookup(pkt)) {
              case StreamResult::Served:
                return true;
              case StreamResult::ForwardedNoAlloc:
                break;
              case StreamResult::Miss:
                allocate = true;
                break;
            }
        }
    } else if (streamsEnabled() && !from_l1_evict) {
        // Another request for a line we prefetched (e.g. the InvalidateReq
        // of a whole-line write): our copy must not be used afterwards.
        auto it = prefetches.find({blk_addr, pkt->isSecure()});
        if (it != prefetches.end()) {
            Prefetch &p = it->second;
            ++stats.prefetchesStaleDropped;
            if (p.state == Prefetch::InFlight) {
                p.poisoned = true;
                detachFromStream(p);
                if (pkt->needsResponse()) {
                    // one request per line: send it once ours completes
                    assert(!p.waiter);
                    pkt->headerDelay = pkt->payloadDelay = 0;
                    p.waiter = pkt;
                    return true;
                }
            } else {
                if (p.state == Prefetch::Queued)
                    cancelQueued(p);
                detachFromStream(p);
                prefetches.erase(it);
            }
        }
    }

    // 3) Anything else (or a write miss on a Shared line) must not see a
    //    stale copy here: push the line out first, then forward. The
    //    request queue is FIFO, so the eviction reaches the L2 first.
    if (line) {
        ++stats.flushesOnOtherReq;
        victim::Line copy = *line;
        buffer.remove(line);
        requestQueue.push_back(makeEvictPacket(copy));
    } else {
        resolvePendingEviction(pkt);
    }
    // cut-through: timing fields are passed on untouched. Read what the
    // stream needs first: once sent, the packet belongs to the next level
    // (an L2 hit turns it into a response on the spot).
    const bool secure = pkt->isSecure();
    const bool for_write = pkt->needsWritable();
    forwardDemand(pkt);
    if (allocate && filterAllows(blk_addr, secure))
        allocateStream(blk_addr, secure, for_write);
    return true;
}

// -------------------------------------------------------- snoop path

void
VictimCache::sendSnoopData(PacketPtr pkt, const uint8_t *data)
{
    // as Cache::doTimingSupplyResponse: timing snoop responses need their
    // own packet
    PacketPtr resp = new Packet(pkt, false, pkt->isRead());
    resp->makeTimingResponse();
    if (resp->isRead())
        resp->setDataFromBlock(data, blkSize);
    resp->headerDelay = resp->payloadDelay = 0;
    ++stats.snoopDataResponses;
    snoopRespQueue.schedSendTiming(resp, clockEdge(Cycles(1)));
}

bool
VictimCache::snoopPendingEvictions(PacketPtr pkt)
{
    // modelled on the write-buffer case of Cache::recvTimingSnoopReq
    const Addr blk_addr = pkt->getBlockAddr(blkSize);
    for (auto *q : {&writeBuffer, &requestQueue}) {
        for (auto it = q->begin(); it != q->end(); ++it) {
            PacketPtr wb = *it;
            if (!wb->isEviction() || wb->getAddr() != blk_addr ||
                wb->isSecure() != pkt->isSecure())
                continue;
            ++stats.snoopHits;

            if (pkt->mustCheckAbove()) {
                pkt->setBlockCached();
                return true;
            }

            const bool respond = wb->cmd == MemCmd::WritebackDirty &&
                pkt->needsResponse() && !pkt->cacheResponding();
            const bool have_writable = !wb->hasSharers();
            const bool invalidate = pkt->isInvalidate();

            if (!pkt->req->isUncacheable() && pkt->isRead() &&
                !invalidate) {
                assert(!pkt->needsWritable());
                pkt->setHasSharers();
                wb->setHasSharers();
            }
            if (respond) {
                pkt->setCacheResponding();
                if (have_writable)
                    pkt->setResponderHadWritable();
                sendSnoopData(pkt, wb->getConstPtr<uint8_t>());
            }
            if (invalidate) {
                // invalidation trumps our writeback: discard it
                ++stats.snoopInvalidations;
                q->erase(it);
                delete wb;
            }
            return true;
        }
    }
    return false;
}

VictimCache::SnoopAction
VictimCache::applySnoop(PacketPtr pkt, victim::Line &line)
{
    ++stats.snoopHits;
    if (pkt->mustCheckAbove()) {
        // eviction or prefetch from below: tell it the block is cached
        pkt->setBlockCached();
        return SnoopAction::Keep;
    }

    fatal_if(pkt->isClean(), "%s: cache maintenance snoop %s is not "
             "supported", name(), pkt->print());

    const bool invalidate = pkt->isInvalidate();
    const bool respond = line.dirty && pkt->needsResponse() &&
        !pkt->cacheResponding();
    const bool had_writable = line.writable;

    if (pkt->isRead() && !invalidate) {
        assert(!pkt->needsWritable());
        pkt->setHasSharers();
        line.writable = false;
    }

    if (respond) {
        pkt->setCacheResponding();
        if (had_writable)
            pkt->setResponderHadWritable();
        sendSnoopData(pkt, line.data.data());
    }

    if (invalidate) {
        ++stats.snoopInvalidations;
        return SnoopAction::Remove;
    }
    // a dirty line that is now Owned could not be handed back to the L1:
    // write it out (with hasSharers set) instead of keeping it
    return line.dirty && !line.writable ? SnoopAction::WriteOut
                                        : SnoopAction::Keep;
}

void
VictimCache::handleTimingSnoopReq(PacketPtr pkt)
{
    // Let the L1 see it first, as Cache::handleSnoop does. A line is in at
    // most one place: the L1, the buffer, a stream entry or an eviction.
    cpuSidePort.sendTimingSnoopReq(pkt);

    if (snoopPendingEvictions(pkt))
        return;

    const Addr blk_addr = pkt->getBlockAddr(blkSize);
    if (victim::Line *line =
            hasVictim ? buffer.find(blk_addr, pkt->isSecure()) : nullptr) {
        const SnoopAction act = applySnoop(pkt, *line);
        if (act != SnoopAction::Keep) {
            victim::Line copy = *line;
            buffer.remove(line);
            if (act == SnoopAction::WriteOut)
                evictDownstream(copy, true);
        }
        return;
    }

    auto it = prefetches.find({blk_addr, pkt->isSecure()});
    if (it == prefetches.end())
        return;
    Prefetch &p = it->second;
    if (p.state == Prefetch::Valid) {
        const SnoopAction act = applySnoop(pkt, p.line);
        if (act != SnoopAction::Keep) {
            victim::Line copy = p.line;
            detachFromStream(p);
            prefetches.erase(it);
            if (act == SnoopAction::WriteOut)
                evictDownstream(copy, true);
        }
    } else if (p.state == Prefetch::InFlight && !pkt->mustCheckAbove()) {
        // whatever arrives may no longer be the right state: never use it
        ++stats.snoopInflight;
        p.poisoned = true;
        detachFromStream(p);
    }
}

// --------------------------------------------------- functional path

void
VictimCache::handleFunctional(PacketPtr pkt, bool from_cpu_side)
{
    pkt->pushLabel(name());
    bool done = false;
    const Addr blk_addr = pkt->getBlockAddr(blkSize);
    if (!pkt->isPrint()) {
        // reads are satisfied (the L1 never has a newer copy); writes
        // update our copy and keep going
        victim::Line *line =
            hasVictim ? buffer.find(blk_addr, pkt->isSecure()) : nullptr;
        auto it = prefetches.find({blk_addr, pkt->isSecure()});
        if (!line && it != prefetches.end()) {
            if (it->second.state == Prefetch::Valid)
                line = &it->second.line;
            else if (it->second.state == Prefetch::InFlight &&
                     pkt->isWrite())
                it->second.poisoned = true;   // data on its way is stale
        }
        if (line) {
            done = pkt->trySatisfyFunctional(nullptr, line->addr,
                                             line->secure, blkSize,
                                             line->data.data());
        }
    }
    for (auto *q : {&writeBuffer, &requestQueue}) {
        for (auto it = q->begin(); !done && it != q->end(); ++it)
            done = pkt->trySatisfyFunctional(*it);
    }
    done = done || cpuSidePort.trySatisfyFunctional(pkt) ||
        snoopRespQueue.trySatisfyFunctional(pkt);
    pkt->popLabel();

    if (done) {
        pkt->makeResponse();
    } else if (from_cpu_side) {
        memSidePort.sendFunctional(pkt);
    } else {
        cpuSidePort.sendFunctionalSnoop(pkt);
    }
}

// -------------------------------------------------------------- ports

VictimCache::CpuSidePort::CpuSidePort(const std::string &_name,
                                      VictimCache &_parent)
    : QueuedResponsePort(_name, _parent.respQueue), parent(_parent)
{
}

Tick
VictimCache::CpuSidePort::recvAtomic(PacketPtr pkt)
{
    panic("%s: atomic mode is not supported (use timing)", name());
}

bool
VictimCache::CpuSidePort::recvTimingReq(PacketPtr pkt)
{
    return parent.handleTimingReq(pkt);
}

void
VictimCache::CpuSidePort::recvFunctional(PacketPtr pkt)
{
    parent.handleFunctional(pkt, true);
}

bool
VictimCache::CpuSidePort::recvTimingSnoopResp(PacketPtr pkt)
{
    // a snoop response from the L1: pass it straight down, in order
    if (parent.snoopRespQueue.size() == 0 &&
        parent.memSidePort.sendTimingSnoopResp(pkt))
        return true;
    parent.snoopRespQueue.schedSendTiming(pkt, curTick());
    return true;
}

AddrRangeList
VictimCache::CpuSidePort::getAddrRanges() const
{
    return parent.memSidePort.getAddrRanges();
}

VictimCache::MemSidePort::MemSidePort(const std::string &_name,
                                      VictimCache &_parent)
    : RequestPort(_name), parent(_parent)
{
}

bool
VictimCache::MemSidePort::recvTimingResp(PacketPtr pkt)
{
    if (pkt->req->requestorId() == parent.prefetchRequestor) {
        parent.handlePrefetchResp(pkt);
        return true;
    }
    auto it = parent.outstanding.find(
        {pkt->getBlockAddr(parent.blkSize), pkt->isSecure()});
    if (it != parent.outstanding.end())
        parent.outstanding.erase(it);
    // cut-through to the L1, timing fields untouched. Responses to
    // different lines need no ordering, and caches always accept them, so
    // this does not have to wait behind queued hit responses.
    if (parent.cpuSidePort.sendTimingResp(pkt))
        return true;
    parent.cpuSidePort.schedTimingResp(pkt, curTick());
    return true;
}

void
VictimCache::MemSidePort::recvTimingSnoopReq(PacketPtr pkt)
{
    parent.handleTimingSnoopReq(pkt);
}

void
VictimCache::MemSidePort::recvFunctionalSnoop(PacketPtr pkt)
{
    parent.handleFunctional(pkt, false);
}

Tick
VictimCache::MemSidePort::recvAtomicSnoop(PacketPtr pkt)
{
    panic("%s: atomic mode is not supported (use timing)", name());
}

void
VictimCache::MemSidePort::recvReqRetry()
{
    assert(parent.waitingOnRetry);
    parent.waitingOnRetry = false;
    parent.trySendRequests();
}

void
VictimCache::MemSidePort::recvRetrySnoopResp()
{
    parent.snoopRespQueue.retry();
}

void
VictimCache::MemSidePort::recvRangeChange()
{
    parent.memRanges.clear();
    parent.cpuSidePort.sendRangeChange();
}

void
VictimCache::regProbePoints()
{
    ppHit = new ProbePointArg<Addr>(getProbeManager(), "Hit");
    ppStreamHit = new ProbePointArg<Addr>(getProbeManager(), "StreamHit");
}

// -------------------------------------------------------------- stats

VictimCache::VictimCacheStats::VictimCacheStats(statistics::Group *parent)
    : statistics::Group(parent),
      ADD_STAT(lookups, statistics::units::Count::get(),
               "L1 read misses looked up in the victim cache"),
      ADD_STAT(hits, statistics::units::Count::get(),
               "Lookups served from the victim cache (swaps)"),
      ADD_STAT(misses, statistics::units::Count::get(),
               "Lookups not served by the victim cache"),
      ADD_STAT(hitRate, statistics::units::Ratio::get(),
               "hits / lookups", hits / lookups),
      ADD_STAT(insertions, statistics::units::Count::get(),
               "L1 victims stored"),
      ADD_STAT(dirtyEvictions, statistics::units::Count::get(),
               "Dirty lines written back to the next level"),
      ADD_STAT(cleanEvictions, statistics::units::Count::get(),
               "Clean lines dropped (CleanEvict sent)"),
      ADD_STAT(ownedBypasses, statistics::units::Count::get(),
               "Owned L1 writebacks passed through unbuffered"),
      ADD_STAT(flushesOnOtherReq, statistics::units::Count::get(),
               "Buffered lines evicted because another request hit them"),
      ADD_STAT(writeBufferFullSends, statistics::units::Count::get(),
               "Evictions sent ahead of waiting requests because the "
               "write buffer was full"),
      ADD_STAT(pendingCleanCancelled, statistics::units::Count::get(),
               "Pending CleanEvicts cancelled by a request to the line"),
      ADD_STAT(pendingDirtyForced, statistics::units::Count::get(),
               "Pending dirty writebacks sent early for a request"),
      ADD_STAT(snoopHits, statistics::units::Count::get(),
               "Snoops that found the line in the victim / stream buffers"),
      ADD_STAT(snoopDataResponses, statistics::units::Count::get(),
               "Snoops answered with dirty data"),
      ADD_STAT(snoopInvalidations, statistics::units::Count::get(),
               "Lines invalidated by snoops"),
      ADD_STAT(streamLookups, statistics::units::Count::get(),
               "L1 read misses looked up in the stream buffers"),
      ADD_STAT(streamHits, statistics::units::Count::get(),
               "Misses served from a prefetched line already present"),
      ADD_STAT(streamLateHits, statistics::units::Count::get(),
               "Misses that matched a stream head still in flight (wait)"),
      ADD_STAT(streamHitsNotIssued, statistics::units::Count::get(),
               "Misses that matched a head not yet sent (sent instead)"),
      ADD_STAT(streamNonHeadWaits, statistics::units::Count::get(),
               "Misses that had to wait for an in-flight prefetch outside "
               "a head (one request per line)"),
      ADD_STAT(streamRefetches, statistics::units::Count::get(),
               "Waiting misses the arrived prefetch could not serve"),
      ADD_STAT(streamAllocations, statistics::units::Count::get(),
               "Stream buffers (re)started by a miss"),
      ADD_STAT(streamAllocFiltered, statistics::units::Count::get(),
               "Misses the allocation filter kept from starting a stream"),
      ADD_STAT(prefetchesIssued, statistics::units::Count::get(),
               "Prefetches queued"),
      ADD_STAT(prefetchesSkipped, statistics::units::Count::get(),
               "Sequential lines not prefetched (already held here or in "
               "the L1)"),
      ADD_STAT(prefetchesUnused, statistics::units::Count::get(),
               "Prefetched lines flushed without being used"),
      ADD_STAT(prefetchesOrphaned, statistics::units::Count::get(),
               "Prefetches that arrived after their stream was flushed"),
      ADD_STAT(prefetchesPoisoned, statistics::units::Count::get(),
               "Prefetches dropped on arrival as possibly stale"),
      ADD_STAT(prefetchesStaleDropped, statistics::units::Count::get(),
               "Prefetched copies dropped for an L1 eviction or a "
               "non-head miss"),
      ADD_STAT(snoopInflight, statistics::units::Count::get(),
               "Snoops that poisoned an in-flight prefetch")
{
}

} // namespace gem5
