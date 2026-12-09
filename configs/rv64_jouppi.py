# ECE 401 Fall 2026 -- Jouppi victim cache / stream buffer project
# Baseline gem5 configuration: RV64 core, SE mode, small direct-mapped
# L1 I/D caches (Jouppi 1990, Sec. 2: 4 KB direct-mapped L1s) in front of a
# large unified L2, DDR3 main memory.
#
# Usage (from anywhere):
#   ~/gem5/build/RISCV/gem5.opt --outdir=results/<run> \
#       configs/rv64_jouppi.py workloads/bin/conflict --args "2 200000"
#
# Every cache knob the paper sweeps (L1 size, associativity, line size) is a
# command-line option so the baseline and modified runs share one config.

import argparse

import m5
from m5.objects import *

# ---------------------------------------------------------------- arguments
parser = argparse.ArgumentParser(description="RV64 Jouppi baseline for ECE 401")
parser.add_argument("binary", help="statically linked RV64 Linux binary")
parser.add_argument("--args", default="", help="arguments passed to the binary")
parser.add_argument("--cpu", default="o3", choices=["o3", "minor", "timing"],
                    help="o3 = out-of-order, minor = in-order pipeline, "
                         "timing = single-issue (closest to the paper)")
parser.add_argument("--clock", default="2GHz")
parser.add_argument("--line", type=int, default=64,
                    help="cache line size in bytes (system-wide)")
parser.add_argument("--l1i-size", default="4KiB")
parser.add_argument("--l1i-assoc", type=int, default=1)
parser.add_argument("--l1d-size", default="4KiB")
parser.add_argument("--l1d-assoc", type=int, default=1)
parser.add_argument("--l2-size", default="1MiB")
parser.add_argument("--l2-assoc", type=int, default=8)
parser.add_argument("--victim", type=int, default=0,
                    help="L1D victim cache entries (0 = baseline, no victim "
                         "cache; needs the student VictimCache SimObject)")
parser.add_argument("--victim-latency", type=int, default=1,
                    help="victim cache hit latency in cycles")
parser.add_argument("--streams", type=int, default=0,
                    help="L1D stream buffers (ways); 0 = none")
parser.add_argument("--stream-depth", type=int, default=4,
                    help="lines per stream buffer")
parser.add_argument("--stream-all-entries", action="store_true",
                    help="compare every stream entry, not only the heads")
parser.add_argument("--stream-filter", type=int, default=0,
                    help="allocation filter entries (0 = off, as in the "
                         "paper): start a stream only if the previous line "
                         "missed recently")
parser.add_argument("--prefetch-policy", default="adaptive",
                    choices=["adaptive", "clean", "shared"],
                    help="stream-buffer prefetch request: ReadCleanReq "
                         "(clean), ReadSharedReq (shared), or by the miss "
                         "that started the stream (adaptive)")
parser.add_argument("--classify", action="store_true",
                    help="attach the 3C MissClassifier to the L1D")
parser.add_argument("--shadow-sizes", default="1,2,4,8,15",
                    help="entries of the classifier's shadow victim and "
                         "miss caches")
parser.add_argument("--max-insts", type=int, default=0,
                    help="stop after N committed instructions (0 = run to exit)")
opts = parser.parse_args()

# ---------------------------------------------------------------- caches
class L1ICache(Cache):
    size = opts.l1i_size
    assoc = opts.l1i_assoc
    tag_latency = 1
    data_latency = 1
    response_latency = 1
    mshrs = 8
    tgts_per_mshr = 16


class L1DCache(Cache):
    size = opts.l1d_size
    assoc = opts.l1d_assoc
    tag_latency = 1
    data_latency = 1
    response_latency = 1
    mshrs = 16
    tgts_per_mshr = 16


class L2Cache(Cache):
    size = opts.l2_size
    assoc = opts.l2_assoc
    tag_latency = 10
    data_latency = 10
    response_latency = 10
    mshrs = 32
    tgts_per_mshr = 16


CPU_CLASS = {"o3": "RiscvO3CPU", "minor": "RiscvMinorCPU",
             "timing": "RiscvTimingSimpleCPU"}

# ---------------------------------------------------------------- system
system = System()
system.clk_domain = SrcClockDomain(clock=opts.clock,
                                   voltage_domain=VoltageDomain())
system.mem_mode = "timing"
system.mem_ranges = [AddrRange("2GiB")]
system.cache_line_size = opts.line

system.cpu = getattr(m5.objects, CPU_CLASS[opts.cpu])()
# The O3/Minor fetch buffer must not be wider than a cache line.
if hasattr(system.cpu, "fetchBufferSize"):
    system.cpu.fetchBufferSize = min(opts.line, 64)
if opts.max_insts:
    system.cpu.max_insts_any_thread = opts.max_insts

system.cpu.icache = L1ICache()
system.cpu.dcache = L1DCache()
system.cpu.icache_port = system.cpu.icache.cpu_side
system.cpu.dcache_port = system.cpu.dcache.cpu_side

system.l2bus = L2XBar()
system.cpu.icache.mem_side = system.l2bus.cpu_side_ports
if opts.victim > 0 or opts.streams > 0:
    if not hasattr(m5.objects, "VictimCache"):
        m5.fatal("VictimCache not found -- run scripts/install_into_gem5.sh "
                 "and rebuild gem5")
    # every L1D eviction (clean or dirty) must reach the victim cache
    if opts.victim > 0:
        system.cpu.dcache.writeback_clean = True
    system.cpu.dvictim = VictimCache(
        entries=opts.victim, hit_latency=opts.victim_latency,
        streams=opts.streams, stream_depth=opts.stream_depth,
        stream_head_only=not opts.stream_all_entries,
        prefetch_policy=opts.prefetch_policy,
        stream_filter=opts.stream_filter,
        l1=system.cpu.dcache)
    system.cpu.dcache.mem_side = system.cpu.dvictim.cpu_side
    system.cpu.dvictim.mem_side = system.l2bus.cpu_side_ports
else:
    system.cpu.dcache.mem_side = system.l2bus.cpu_side_ports
if opts.classify:
    if not hasattr(m5.objects, "MissClassifier"):
        m5.fatal("MissClassifier not found -- run "
                 "scripts/install_into_gem5.sh and rebuild gem5")
    # observes the L1D (and the victim cache's hits); timing is unchanged
    system.cpu.dclassifier = MissClassifier(
        manager=system.cpu.dcache, size=opts.l1d_size,
        assoc=opts.l1d_assoc,
        shadow_sizes=[int(e) for e in opts.shadow_sizes.split(",")])
    if opts.victim > 0 or opts.streams > 0:
        system.cpu.dclassifier.victim = system.cpu.dvictim
system.l2cache = L2Cache()
system.l2cache.cpu_side = system.l2bus.mem_side_ports

system.membus = SystemXBar()
system.l2cache.mem_side = system.membus.cpu_side_ports
system.cpu.createInterruptController()
system.system_port = system.membus.cpu_side_ports

system.mem_ctrl = MemCtrl()
system.mem_ctrl.dram = DDR3_1600_8x8()
system.mem_ctrl.dram.range = system.mem_ranges[0]
system.mem_ctrl.port = system.membus.mem_side_ports

# ---------------------------------------------------------------- workload
system.workload = SEWorkload.init_compatible(opts.binary)
process = Process()
process.cmd = [opts.binary] + opts.args.split()
system.cpu.workload = process
system.cpu.createThreads()

root = Root(full_system=False, system=system)
m5.instantiate()

print(f"Config: RV64 {opts.cpu} @ {opts.clock}, line={opts.line}B, "
      f"L1I={opts.l1i_size}/{opts.l1i_assoc}-way "
      f"L1D={opts.l1d_size}/{opts.l1d_assoc}-way "
      f"L2={opts.l2_size}/{opts.l2_assoc}-way, "
      f"L1D victim cache={opts.victim} entries, "
      f"stream buffers={opts.streams}x{opts.stream_depth}")
exit_event = m5.simulate()
print(f"Exited @ tick {m5.curTick()}: {exit_event.getCause()}")
