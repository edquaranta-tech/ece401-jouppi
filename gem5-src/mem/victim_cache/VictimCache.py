# ECE 401 Fall 2026 -- Jouppi (ISCA 1990) victim cache and stream buffers
# (original student work)

from m5.objects.ClockedObject import ClockedObject
from m5.params import *
from m5.proxy import *


class VictimCache(ClockedObject):
    type = "VictimCache"
    cxx_header = "mem/victim_cache/victim_cache.hh"
    cxx_class = "gem5::VictimCache"

    entries = Param.Unsigned(
        4, "Fully associative victim lines (0 = no victim cache)"
    )
    hit_latency = Param.Cycles(
        1, "Cycles to return a line to the L1 on a victim / stream hit"
    )
    write_buffers = Param.Unsigned(
        8, "Evictions held back so reads go first (as the L1 write buffer)"
    )
    block_size = Param.Unsigned(
        Parent.cache_line_size, "Line size in bytes (must match the L1)"
    )

    # Jouppi Section 4: sequential stream buffers
    streams = Param.Unsigned(0, "Stream buffers (ways); 0 = none")
    stream_depth = Param.Unsigned(4, "Lines per stream buffer")
    stream_head_only = Param.Bool(
        True,
        "Compare only the head of each stream buffer (as in the paper); "
        "False compares every entry",
    )
    prefetch_policy = Param.String(
        "adaptive",
        "Request used for prefetches: 'clean' (ReadCleanReq: the L2 keeps "
        "any dirty copy and returns a Shared line, which a store miss cannot "
        "use), 'shared' (ReadSharedReq: may take dirty ownership from the L2, "
        "so unused lines must be written back), or 'adaptive' (a stream "
        "started by a store miss uses 'shared', one started by a load miss "
        "uses 'clean')",
    )
    stream_filter = Param.Unsigned(
        0,
        "Allocation filter (extension beyond the paper): a miss restarts a "
        "stream buffer only if the line before it is among this many recent "
        "misses that no buffer served; 0 = off (the paper: every miss "
        "allocates)",
    )
    page_bytes = Param.Unsigned(
        4096, "Prefetches never cross this boundary (0 = no limit)"
    )
    l1 = Param.BaseCache(
        NULL, "The L1 above (required with streams: lines it holds are "
        "not prefetched)"
    )
    system = Param.System(Parent.any, "System (for the prefetch requestor id)")

    cpu_side = ResponsePort("Port towards the L1 cache (its mem_side)")
    mem_side = RequestPort("Port towards the next level (L2 crossbar)")
