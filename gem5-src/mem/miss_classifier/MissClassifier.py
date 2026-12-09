# ECE 401 Fall 2026 -- 3C miss classifier probe (original student work).

from m5.params import *
from m5.proxy import *
from m5.objects.Probe import ProbeListenerObject


class MissClassifier(ProbeListenerObject):
    type = "MissClassifier"
    cxx_header = "mem/miss_classifier/miss_classifier.hh"
    cxx_class = "gem5::MissClassifier"

    # 'manager' (inherited) is the L1 cache whose Hit/Miss/Fill probes
    # are observed; size/assoc must describe that cache.
    size = Param.MemorySize("capacity of the observed cache")
    assoc = Param.Unsigned("associativity of the observed cache")
    block_size = Param.Unsigned(Parent.cache_line_size, "line size")
    victim = Param.SimObject(
        NULL, "VictimCache behind the cache (optional, for its Hit probe)"
    )
    shadow_sizes = VectorParam.Unsigned(
        [1, 2, 4, 8, 15], "entries of the shadow victim / miss caches"
    )
    shadow_stream_ways = VectorParam.Unsigned(
        [1, 4], "ways of the shadow stream buffers"
    )
    shadow_stream_depths = VectorParam.Unsigned(
        [1, 2, 4, 8, 16], "depths of the shadow stream buffers (all pairs "
        "with shadow_stream_ways are modelled)"
    )
    page_bytes = Param.Unsigned(
        4096, "shadow stream buffers never prefetch across this boundary"
    )
