# ECE 401 Fall 2026 — Victim Caches and Stream Buffers in gem5 (RISC-V)

Reproduction of the victim cache and stream buffers from

> N. P. Jouppi, "Improving Direct-Mapped Cache Performance by the Addition of
> a Small Fully-Associative Cache and Prefetch Buffers," *Proc. 17th Annual
> Int'l Symp. on Computer Architecture (ISCA)*, 1990, pp. 364–373.

in gem5 on an RV64 core with small direct-mapped L1 caches.

**Status:** baseline done; victim cache implemented, unit-tested and swept
over 1–15 entries on six workloads; 3C miss classifier with trace-model
victim and miss caches reproduces the paper's "% of conflict misses removed"
figure; single and 4-way stream buffers implemented in the same SimObject
and swept over depth, alone and combined with the victim cache, plus an
allocation filter (extension beyond the paper); L1-size and line-size
sweeps of all of it.

## Original student work vs. reused code

| File | Status |
|---|---|
| `gem5-src/mem/victim_cache/victim_buffer.hh` | **New**: fully associative LRU line store (gem5-independent) |
| `gem5-src/mem/victim_cache/victim_cache.hh/.cc` | **New**: gem5 SimObject — victim buffer (ports, swap, coherence hand-off, snoops, write buffer) and stream buffers (allocation, prefetch issue and tracking, late hits, single-owner-per-line rules), stats |
| `gem5-src/mem/victim_cache/VictimCache.py`, `SConscript` | **New**: Python parameters and build registration |
| `gem5-src/mem/miss_classifier/miss_model.hh` | **New**: 3C classifier and trace models of victim caches, miss caches and stream buffers (gem5-independent) |
| `gem5-src/mem/miss_classifier/miss_classifier.hh/.cc`, `MissClassifier.py`, `SConscript` | **New**: gem5 probe listener on the L1D (and the victim cache's `Hit` probe) |
| `tests/test_victim_buffer.cpp`, `tests/test_miss_classifier.cpp` | **New**: targeted functional tests |
| `configs/rv64_jouppi.py` | **New**: baseline system; every cache parameter the paper sweeps, plus `--victim N`, `--streams W --stream-depth D`, `--classify` |
| `workloads/conflict.c`, `stream.c`, `matmul.c`, `ptrchase.c`, `common.h` | **New**: targeted cache workloads |
| `workloads/qsort_int.c` | Reused from this group's earlier perceptron scaffold |
| `scripts/*` | **New**: install, sweeps, stats extraction |
| gem5 (classic `Cache`, crossbars, O3 CPU, DRAM) | Reused, **unmodified**. The victim cache lives in its own directory, so installing it edits no gem5 file. Its port and coherence code follows the patterns of `src/mem/mem_delay.cc` and `src/mem/cache/cache.cc`. |

## Setup (Ubuntu 24.04 / WSL2, x86-64)

```bash
sudo apt-get install -y build-essential git m4 scons zlib1g-dev \
    libprotobuf-dev protobuf-compiler libgoogle-perftools-dev python3-dev \
    libboost-all-dev gcc-riscv64-linux-gnu
git clone https://github.com/gem5/gem5.git ~/gem5
cd ~/gem5 && git checkout v26.0.0.0 && cd -
bash scripts/install_into_gem5.sh ~/gem5          # copies src/mem/victim_cache
(cd ~/gem5 && scons build/RISCV/gem5.opt -j4)     # ~1 h first time; ~2 GB RAM per job
(cd workloads && make && make native)
```

## Baseline system (requirement a)

| Item | Setting |
|---|---|
| Simulator | gem5 v26.0.0.0, SE mode, `configs/rv64_jouppi.py` |
| ISA | RISC-V RV64GC (`riscv64-linux-gnu-gcc 13`, `-O2 -static`) |
| CPU | `RiscvO3CPU`, 1 core, 2 GHz (`--cpu minor` / `timing` also available) |
| L1I / L1D | 4 KiB, **direct-mapped**, 64 B lines, 1-cycle hit (paper: 4 KB DM) |
| L2 | 1 MiB, 8-way, 10-cycle hit (paper: 1 MB) |
| Memory | DDR3-1600, 2 GiB |
| Existing related mechanism | gem5's classic cache has MSHRs, write buffers and several prefetchers, but no victim cache, miss cache or Jouppi-style stream buffer |

## Workloads

| Name | Behaviour | Expected victim-cache effect |
|---|---|---|
| `conflict K` | K arrays exactly 4 KiB apart (K × len fits in L1), accessed in lockstep | Large once entries ≥ K−1: misses are conflict misses |
| `matmul N` | naive i-j-k double matrix multiply (paper's linpack/liver stand-in) | Small (mostly capacity misses at N=64) |
| `qsort_int` | quicksort of random ints | Small to moderate |
| `stream` | sequential sweep over 1 MiB | ~None (compulsory/capacity misses) |
| `ptrchase` | random pointer chase over 16 KiB | ~None (capacity misses) |

## The mechanism (requirement b)

`VictimCache` is spliced between the L1D and the L2 crossbar:

```
O3 CPU -> L1D (4 KiB DM, writeback_clean=True) -> VictimCache (E entries) -> L2XBar -> L2
```

- **Fill:** every L1D eviction arrives as `WritebackClean`/`WritebackDirty`
  and is stored, fully associative, LRU, with the coherence state the L1
  held (Modified / Exclusive / Shared).
- **Swap:** an L1D read miss (`ReadSharedReq`/`ReadExReq`) that hits is
  answered after `hit_latency` (1 cycle) and the entry is removed; the L1's
  own victim then arrives as the next insertion. The hand-off flags follow
  `Cache::satisfyRequest`, so the L1 reinstalls the line as M, E or S.
- **Miss path:** misses are forwarded cut-through in the same tick with
  timing untouched (lookup in parallel), so a miss costs what it costs
  without the victim cache.
- **Write-back:** the LRU entry that falls out goes downstream exactly as the
  L1 would have sent it (`WritebackDirty` / `CleanEvict`), through an
  8-entry write buffer that yields to waiting reads.
- **Coherence corner cases:** Owned lines bypass the buffer (a gem5 fill can
  never install Owned); any other request to a buffered line evicts it
  first; snoops are forwarded to the L1 and then applied to buffered and
  pending lines as `Cache::handleSnoop` would. The crossbar's snoop filter
  sees L1 + victim cache as one cache.

Two timing artefacts were found and fixed during development, both visible
as a slowdown on `ptrchase`, where the victim cache almost never hits:
evictions were first queued FIFO ahead of reads (no read priority), and
gem5's `PacketQueue` always sends at least one tick late, so every forwarded
packet reached the crossbar off a clock edge and paid ~1 extra cycle each way
(L2 crossbar request-layer occupancy +30%, L1D miss latency +24%). The
write buffer and cut-through ports above remove both; the miss latency on
`ptrchase` now matches the baseline (6684 vs. 6705 ticks).

### Stream buffers (paper Section 4)

The same SimObject optionally holds `--streams W` sequential stream buffers
of `--stream-depth D` lines each:

- **Allocation:** an L1D read or write miss that hits neither the victim
  buffer nor a stream head is forwarded as usual. It also restarts the
  least recently used stream buffer at the next line, which then prefetches
  up to D sequential lines, never across a 4 KiB page.
- **Hit:** a miss that matches a stream head is answered after 1 cycle,
  and the stream prefetches its next line. If the head's prefetch is still
  in flight, the miss waits for it (a *late hit*). `--stream-all-entries`
  compares every entry instead of only the heads.
- **One place per line.** gem5's snoop filter allows one outstanding
  request per line per port, so every line below the L1 is in exactly one
  place: the L1, the victim buffer, a stream entry, a forwarded request or a
  pending eviction. Lines held anywhere else are never prefetched. A miss on
  a line being prefetched always waits for that prefetch. An L1 eviction or
  an `InvalidateReq` drops or poisons the prefetched copy, which may be
  stale.
- **Bandwidth rules** (both found during development, see below):
  - Prefetches go downstream only when no demand request or eviction is
    waiting.
  - At most W × D prefetches are in flight. A flushed stream's outstanding
    fetches keep their slots until the data returns.
- **Request type (`--prefetch-policy`):**
  - *adaptive* (default): a stream started by a load miss asks for a clean
    copy (`ReadCleanReq`); one started by a store miss asks for a line it
    may own (`ReadSharedReq`).
  - *shared* (always `ReadSharedReq`): takes dirty ownership from the L2,
    so unused prefetches must be written back. On `ptrchase`: 984k extra
    writebacks, −7.8% IPC.
  - *clean* (always `ReadCleanReq`): returns Shared lines that a store miss
    cannot use, so write streams re-fetch every line.

- **Allocation filter (`--stream-filter N`, extension beyond the paper,
  off by default):** a miss restarts a stream buffer only if the previous
  line is among the last N misses that no buffer served. Random and strided
  misses then stop flushing useful streams and wasting bandwidth; a real
  sequential stream costs one extra miss before it starts.

Three issues found and fixed while building the stream buffers:

1. Prefetches ranked above evictions kept the write buffer full, and a full
   write buffer delays demand misses. On `matmul` with VC + SB, full-buffer
   sends went 10× up and miss latency 2× up.
2. Flushed streams left their prefetches in flight while new streams issued
   more. With no cap, 910k abandoned prefetches flooded the L2 response path
   on `matmul` (−64% IPC); the W × D cap brings that down to −27%.
3. The prefetch request type itself, as described under `--prefetch-policy`
   above.

## Functional verification (requirement c)

```bash
# 1) victim buffer core + reference model (no gem5 needed, < 1 s)
g++ -std=c++17 -O2 -Igem5-src/mem/victim_cache tests/test_victim_buffer.cpp -o test_vb && ./test_vb
```

| Test | Checks |
|---|---|
| T1–T6 | insert/find/data, LRU order, remove, duplicate insert, dirty data kept on displacement, secure/non-secure separation |
| T7 | DM L1 + 1-entry VC on 2 conflicting lines: only the 2 compulsory misses remain (baseline: 2000) |
| T8 | 4 conflicting lines: 1–2 entries remove nothing (LRU thrash), ≥ 3 = K−1 entries remove all but 4 |
| T9 | capacity-bound sweep larger than L1 + VC: no change in misses |

```bash
# 2) 3C classifier + trace victim/miss caches (no gem5 needed)
g++ -std=c++17 -O2 -Igem5-src/mem/miss_classifier tests/test_miss_classifier.cpp -o test_mc && ./test_mc
```

| Test | Checks |
|---|---|
| C1–C3 | first touches are compulsory; a two-line ping-pong is conflict; a cyclic sweep one line larger than L1 is capacity (and a victim cache still catches it) |
| C4 | K = 2 and K = 4 conflicting lines: the victim cache needs exactly K−1 entries, the miss cache K |
| C5 | a sweep far beyond L1 + buffer: neither buffer removes anything |
| C6–C8 | associative L1 model, `classify()` has no side effects, LRU tag store |
| S1 | sequential sweep: a stream buffer supplies every line after the first (one miss per 4 KiB page with the page limit) |
| S2 | two interleaved sequential streams: 0 hits with one stream buffer, all but 2 with a 4-way stream buffer |
| S3 | stride of two lines: never hits |
| S4 | stream buffers remove compulsory and capacity misses, which a victim cache cannot |
| S5 | allocation filter: a sequential sweep loses only one more miss; stride-2 and ping-pong misses start no stream; two interleaved streams still get one each |

3) In gem5, every workload prints a checksum; all 36 runs of the sweep below
print the same value per workload as the baseline (`run_victim_sweep.sh`
checks this). E.g. `conflict 2 1000 4096 1024 → sum=16551334000`.

4) In every run, each real victim-cache or stream-buffer hit is matched to
an outstanding, classified L1D miss (`victimHitsUnmatched = 0`,
`streamHitsUnmatched = 0`, all 132 runs), and the classifier only
observes: cycle counts are identical with and without it.

5) All 96 stream-buffer runs print the baseline checksum, with no
snoop-filter panics. With stream buffers off, the extended SimObject
reproduces the victim-only runs cycle for cycle.

## Live demo (for the presentation)

```bash
bash scripts/demo.sh          # baseline vs. 4-entry victim cache, ~15 s
bash scripts/demo.sh --all    # adds victim cache + filtered stream buffers
bash scripts/demo.sh --stream # stream workload: victim cache does nothing, stream buffers +31%
```

Runs the conflict K=4 kernel on the baseline and with the victim cache in
parallel. It then prints IPC, how many L1D misses the victim cache caught,
how many requests still reach the L2, and whether the program output is
identical:

```
                               baseline (DM)  + victim cache (4)
IPC                                     2.75          4.56  +66%
  caught by victim cache                   -       360,133 (93%)
misses that reach the L2             130,490        26,184  -80%
identical in every run: YES
```

## Experiments

```bash
bash scripts/run_baseline.sh ~/gem5        # DM vs 4-way L1, no victim cache
bash scripts/run_victim_sweep.sh ~/gem5    # 0/1/2/4/8/15 entries, 36 runs, ~3 min on 10 cores
# -> results/victim/vc<E>/<workload>/{stats.txt,sim.log,config.ini}
# -> results/victim/summary.csv
python3 scripts/plot_3c.py results/victim figures
# -> results/victim/threec.csv, figures/conflict_removed.svg
bash scripts/run_stream_sweep.sh ~/gem5    # 16 configs x 6 workloads, ~8 min on 10 cores
python3 scripts/plot_stream.py results/stream figures
# -> results/stream/stream.csv, figures/stream_removed.svg
```

The sweep attaches the 3C `MissClassifier` (`--classify`) to the L1D. It
observes the L1D's `Hit`/`Miss`/`Fill` probes and does two things:

- **Real misses:** every L1D line miss (MSHR merges and upgrades excluded)
  is classified against a fully associative LRU cache of the same size
  (compulsory = first touch, capacity = the FA cache misses too, conflict =
  the rest), and each hit of the gem5 victim cache is credited to the
  class of the miss it served.
- **Trace models:** the same access stream is replayed through a model of
  the L1 plus victim caches and miss caches of 1–15 entries. This is
  Jouppi's own trace-driven method, and it covers the miss cache too.

Baseline, direct-mapped vs. 4-way L1D of the same size (headroom a victim
cache could recover):

| Workload | L1D miss % (DM) | L1D miss % (4-way) | IPC (DM) | IPC (4-way) |
|---|---|---|---|---|
| conflict K=2 | 24.53 | 0.85 | 3.58 | 5.86 |
| conflict K=4 | 37.30 | 3.05 | 2.75 | 4.60 |
| matmul N=64 | 55.84 | 55.08 | 1.35 | 1.36 |
| qsort 20000×2 | 8.18 | 7.72 | 1.27 | 1.28 |
| stream 1 MiB | 88.72 | 88.63 | 1.70 | 1.70 |
| ptrchase 16 KiB | 75.39 | 74.36 | 0.44 | 0.44 |

Victim cache sweep — **% of L1D line misses removed** (victim hits / L1D
MSHR misses, Jouppi's metric):

| Workload | 1 | 2 | 4 | 8 | 15 |
|---|---|---|---|---|---|
| conflict K=2 | 88.1 | 88.1 | 88.2 | 88.2 | 88.2 |
| conflict K=4 | 63.1 | 84.2 | 93.5 | 93.5 | 93.5 |
| qsort | 10.7 | 13.4 | 15.7 | 17.4 | 18.1 |
| ptrchase | 0.4 | 0.9 | 2.0 | 3.9 | 7.4 |
| matmul | 0.7 | 0.9 | 0.9 | 1.0 | 1.0 |
| stream | 0.2 | 0.3 | 0.3 | 0.3 | 0.4 |

**IPC speedup** over the direct-mapped baseline:

| Workload | 1 | 2 | 4 | 8 | 15 |
|---|---|---|---|---|---|
| conflict K=2 | +34.4% | +34.4% | +34.4% | +34.4% | +34.4% |
| conflict K=4 | +10.8% | +16.4% | +65.8% | +65.8% | +65.8% |
| ptrchase | +0.2% | +0.4% | +0.9% | +2.3% | +4.5% |
| qsort | +0.6% | +0.7% | +0.7% | +0.7% | +0.7% |
| matmul | +0.3% | +0.5% | +0.5% | +0.4% | +0.5% |
| stream | +0.0% | −0.0% | −0.0% | −0.0% | −0.0% |

### 3C breakdown and % of conflict misses removed

Baseline L1D line misses by class (direct-mapped, no victim cache):

| Workload | Compulsory | Capacity | Conflict |
|---|---|---|---|
| conflict K=2 | 2.1% | 0.2% | **97.7%** |
| conflict K=4 | 0.8% | 0.1% | **99.1%** |
| qsort | 8.6% | 77.1% | 14.3% |
| ptrchase | 0.3% | 89.3% | 10.4% |
| matmul | 0.9% | 98.4% | 0.7% |
| stream | 34.5% | 65.2% | 0.4% |

![% of conflict misses removed](figures/conflict_removed.svg)

**% of conflict misses removed**: (a) the gem5 victim cache, measured in each
run; (b) trace-model victim cache and (c) trace-model miss cache, on the
baseline access stream:

| Workload | (a) VC gem5: 1 / 2 / 4 / 8 / 15 | (b) VC trace | (c) MC trace |
|---|---|---|---|
| conflict K=2 | 88.8 / 88.8 / 88.8 / 88.9 / 88.9 | 96.8 / 96.9 / 96.9 / 96.9 / 96.9 | 0 / 93.7 / 93.7 / 93.7 / 93.7 |
| conflict K=4 | 63.4 / 84.5 / 93.7 / 93.7 / 93.7 | 0.0 / 0.2 / 95.3 / 95.3 / 95.3 | 0 / 0 / 93.7 / 93.7 / 93.7 |
| qsort | 60.9 / 76.0 / 88.3 / 96.1 / 98.1 | 66.4 / 82.1 / 91.4 / 97.0 / 98.6 | 0 / 55.0 / 73.6 / 85.3 / 92.4 |
| ptrchase | 2.8 / 5.9 / 14.4 / 25.3 / 43.4 | 2.9 / 6.1 / 14.6 / 25.5 / 43.6 | 0 / 0.3 / 1.7 / 3.0 / 7.3 |
| matmul | 77.3 / 91.7 / 94.2 / 96.9 / 98.6 | 96.8 / 97.5 / 97.8 / 98.6 / 99.6 | 0 / 68.8 / 78.6 / 96.8 / 97.3 |
| stream | 48.4 / 58.2 / 67.6 / 76.9 / 86.7 | 58.0 / 68.5 / 76.1 / 82.8 / 89.5 | 0 / 36.6 / 45.2 / 51.6 / 59.9 |

### Observations

- **Matches the paper.** A victim cache removes most conflict misses with
  very few entries, and always beats a miss cache of the same size. A
  1-entry miss cache removes nothing: the line it holds is the one just
  installed in L1, the paper's argument for victim caching. In the trace
  model, K conflicting lines need exactly K−1 victim entries or K
  miss-cache entries (`conflict K=4`: 0% → 95% between 2 and 4 entries).
- **Where the gem5 victim cache differs from the trace model.** On
  `conflict K=4`, 1–2 entries remove 63–85% of conflict misses in gem5 but
  ~0% in the trace model. The O3 core reorders accesses and merges them into
  outstanding misses (`conflict K=2`: 49k real line misses vs. 513k in the
  in-order trace), so the L1 does not see the strict round-robin that makes
  LRU thrash. On `matmul`, the opposite happens: gem5 removes fewer at 1
  entry (77% vs. 97%).
- **Conflict misses removed ≠ speed-up.** `qsort` and `matmul` lose 88–98%
  of their conflict misses, but conflict misses are only 14% and 0.7% of
  their misses, so IPC rises < 1%. (To check against the paper's own
  conflict-miss shares for its benchmarks.)
- `stream`, `matmul` and `ptrchase` are dominated by capacity (and, for
  `stream`, compulsory) misses, which no small buffer fixes (planned
  negative results).

### Stream buffers

![% of L1D misses served by stream buffers](figures/stream_removed.svg)

**% of L1D line misses served by stream buffers** in gem5 (present lines plus
late hits), and the trace model on the baseline access stream (4-way,
depth 4):

| Workload | 1×2 | 1×4 | 1×8 | 4×2 | 4×4 | 4×8 | 4×4 trace |
|---|---|---|---|---|---|---|---|
| stream | 81.1 | 96.5 | 96.7 | 96.9 | 96.9 | 96.9 | 97.1 |
| qsort | 32.5 | 32.1 | 32.5 | 39.4 | 39.3 | 39.4 | 48.4 |
| conflict K=2 | 15.6 | 11.1 | 10.6 | 23.8 | 23.7 | 23.8 | 11.8 |
| conflict K=4 | 1.1 | 1.1 | 1.7 | 9.7 | 10.7 | 11.9 | 5.6 |
| ptrchase | 0.5 | 0.6 | 0.6 | 2.5 | 2.4 | 2.4 | 1.9 |
| matmul | 0.3 | 0.8 | 1.7 | 0.6 | 1.0 | 1.5 | 1.0 |

**IPC speedup** over the direct-mapped baseline, with the share of useful
prefetches and L2 requests relative to the baseline:

| Workload | 1×4 | 4×2 | 4×4 | 4×8 | 4×4 all | 4×4 shared | 4×4 clean | VC4 | VC4 + 4×4 |
|---|---|---|---|---|---|---|---|---|---|
| stream | +9.5% | +19.8% | **+32.2%** | **+39.9%** | +31.0% | +32.2% | +29.6% | 0.0% | +32.3% |
| qsort | +1.5% | +1.5% | +1.7% | +1.7% | +1.6% | +2.2% | +1.7% | +0.7% | +2.4% |
| ptrchase | +1.3% | +1.8% | +1.8% | −24.2% | +5.7% | −7.8% | +1.8% | +0.9% | +2.6% |
| matmul | +2.3% | −6.3% | −26.5% | −48.9% | −27.0% | +3.2% | −26.5% | +0.5% | −26.5% |
| conflict K=2 | −5.4% | −2.1% | −1.0% | −16.0% | −1.5% | −9.9% | −1.0% | +34.4% | **+68.5%** |
| conflict K=4 | −2.8% | −8.1% | −28.4% | −49.1% | −28.6% | −19.6% | −28.4% | +65.8% | **+104.6%** |

| 4×4 (adaptive) | stream | qsort | ptrchase | matmul | conflict K=2 | conflict K=4 |
|---|---|---|---|---|---|---|
| useful prefetches | 95.7% | 49.5% | 0.7% | 0.3% | 12.8% | 3.1% |
| L2 requests vs. baseline | 104% | 148% | 453% | 206% | 341% | 423% |

### Stream-buffer observations

- **Matches the paper.**
  - Stream buffers remove the misses a victim cache can't. On `stream`,
    `qsort` and `ptrchase` the served misses are compulsory and capacity
    misses; a victim cache removes 0.2–0.4% of `stream`'s misses, the
    stream buffer 97%.
  - A 4-way stream buffer beats a single one on interleaved streams
    (`qsort`: 32% → 39%; trace model 35% → 48%).
  - The two mechanisms are complementary: VC4 + 4×4 is at least as fast as
    the better of VC4 and 4×4 alone on every workload except `matmul`. On
    the conflict kernels it even beats a 4-way L1: IPC 6.03 vs. 5.86 on
    K=2, and 5.63 vs. 4.60 on K=4. The victim cache absorbs the ping-pong,
    and the stream buffer catches the step to the next line that the
    victim cache misses.
- **Depth trades latency hiding for bandwidth.** The trace model has no
  latency, so depth changes nothing there. In gem5, depth is how far ahead
  the stream runs: `stream` gains +9.5% at 1×4 and +40% at 4×8, and a third
  of its served misses still wait for the prefetch. Every unused prefetch
  costs L2 bandwidth, though, and at 4×8 that turns `ptrchase`, `matmul` and
  the conflict kernels into large slowdowns.
- **Negative result: unfiltered allocation.** Jouppi restarts a stream on
  every miss.
  - Random (`ptrchase`), strided (`matmul`'s column walk) and ping-pong
    (conflict) misses start streams that are almost never used: 0.3–13%
    useful.
  - On a single-issue machine that traffic is nearly free. On an O3 core
    with many overlapping misses, 2–4× L2 traffic costs up to 28% IPC at
    depth 4.
- **The coherence protocol matters.** Prefetch with ownership
  (`ReadSharedReq`), and an unused dirty line must be written back
  (`ptrchase`). Prefetch clean copies (`ReadCleanReq`), and store misses
  cannot use them (`stream`'s initialisation re-fetches 16k lines). The
  paper's machine had neither issue.

### Extension: stream allocation filter

16-entry filter (`f`), IPC speedup over the direct-mapped baseline:

| Workload | 4×4 | 4×4 f | 4×8 | 4×8 f | VC4 + 4×4 | VC4 + 4×4 f |
|---|---|---|---|---|---|---|
| stream | +32.2% | +31.3% | +39.9% | +39.8% | +32.3% | +31.2% |
| qsort | +1.7% | +1.6% | +1.7% | +1.8% | +2.4% | +2.3% |
| ptrchase | +1.8% | +1.3% | −24.2% | −1.2% | +2.6% | +2.1% |
| matmul | −26.5% | **+3.4%** | −48.9% | **+4.1%** | −26.5% | **+4.8%** |
| conflict K=2 | −1.0% | −0.6% | −16.0% | −16.6% | +68.5% | +65.3% |
| conflict K=4 | −28.4% | −25.1% | −49.1% | −45.8% | +104.6% | +97.8% |

What the filter does (4×4, adaptive):

| | stream | qsort | ptrchase | matmul | conflict K=2 | conflict K=4 |
|---|---|---|---|---|---|---|
| streams started, without → with filter | 1,447 → 946 | 13,038 → 2,165 | 378k → 23k | 259k → 3.4k | 49.7k → 45.2k | 112.9k → 96.3k |
| useful prefetches, without → with | 95.7 → 98.3% | 49.5 → 77.6% | 0.7 → 8.4% | 0.3 → 17.0% | 12.8 → 13.2% | 3.1 → 2.9% |
| L2 requests vs. baseline, without → with | 104 → 101% | 148 → 113% | 453 → 126% | 206 → 104% | 341 → 317% | 423 → 379% |

- **The filter fixes random and strided misses.** `matmul`'s column walk and
  `ptrchase`'s random chase start 98–99% fewer streams. `matmul` goes from
  −27% to +3%, and at depth 8 `ptrchase` goes from −24% to −1%. Sequential
  code loses almost nothing (`stream` −0.9 points, from one extra miss per
  stream).
- **It does not fix the conflict kernels.** Their ping-pong misses also walk
  forward line by line, so the previous line *has* just missed and the
  filter lets them through (only 9–18% of their allocations are filtered).
  Those misses are the victim cache's job.
- **Together:** the victim cache plus a filtered 4×4 stream buffer is the
  only configuration that is faster than the baseline on every workload,
  from +2.1% (`ptrchase`) to +98% (conflict K=4). Without the filter, the
  same pair loses 26.5% on `matmul`.

### Cache-size and line-size sweeps (paper Figs. 3-6 and 3-7)

```bash
bash scripts/run_size_sweep.sh ~/gem5      # 264 runs, ~20 min on 10 cores
python3 scripts/plot_sizes.py results figures
# -> results/{size,line}/sizes.csv, figures/size_sweep.svg, figures/line_sweep.svg
```

Each point runs the baseline, VC4, the filtered 4×4 stream buffer, and both
together, with everything else unchanged. All 264 runs print the baseline
checksum. "–" marks points with under 500 conflict misses, where a
percentage means nothing.

![vs. L1D size](figures/size_sweep.svg)
![vs. line size](figures/line_sweep.svg)

**% of conflict misses removed by a 4-entry victim cache** (gem5), vs. L1D
size (64 B lines):

| Workload | 1 KiB | 2 KiB | 4 KiB | 8 KiB | 16 KiB | 32 KiB |
|---|---|---|---|---|---|---|
| qsort | 98.4 | 94.2 | 88.3 | 77.1 | 66.3 | 40.8 |
| matmul | 99.0 | 95.8 | 94.2 | 0.2 | 0.1 | 0.1 |
| ptrchase | 44.6 | 16.1 | 14.4 | 8.0 | – | – |
| conflict K=4 | 100.0 | 100.0 | 93.7 | 93.0 | – | – |

…vs. line size (4 KiB L1D):

| Workload | 16 B | 32 B | 64 B | 128 B | 256 B |
|---|---|---|---|---|---|
| conflict K=2 | 50.0 | 80.1 | 88.8 | 95.4 | 100.0 |
| conflict K=4 | 75.0 | 89.2 | 93.7 | 97.1 | 99.1 |
| qsort | 37.3 | 65.8 | 88.3 | 97.7 | 99.5 |
| ptrchase | 2.4 | 7.2 | 14.4 | 30.2 | 50.2 |

**IPC speedup of VC4 + filtered 4×4 stream buffer:**

| Workload | 1 KiB | 4 KiB | 32 KiB | 16 B lines | 64 B lines | 256 B lines |
|---|---|---|---|---|---|---|
| conflict K=2 | +73.1% | +65.3% | +7.5% | +1.8% | +65.3% | +82.8% |
| conflict K=4 | +102.4% | +97.8% | +8.2% | +5.5% | +97.8% | +93.1% |
| stream | +31.2% | +31.2% | +31.3% | +1.2% | +31.2% | +45.5% |
| qsort | +4.2% | +2.3% | +1.5% | +2.6% | +2.3% | +2.5% |
| matmul | +4.9% | +4.8% | +4.2% | +1.9% | +4.8% | +2.4% |
| ptrchase | +1.7% | +2.1% | +2.6% | +0.7% | +2.1% | +1.2% |

The combination is faster than the baseline at every point of both sweeps
(66 workload × size / line points).

Observations:

- **Matches the paper.**
  - Smaller caches benefit more. The share of conflict misses a victim
    cache removes falls as the L1 grows (qsort: 98% at 1 KiB, 41% at
    32 KiB), as in Jouppi's Fig. 3-6: with more lines, conflicts spread
    over more sets than 4 entries can cover.
  - Longer lines benefit more (qsort 37% → 99.5%, ptrchase 2% → 50% from
    16 B to 256 B), as in Fig. 3-7: fewer, larger lines mean each victim
    entry covers more data, and conflicts concentrate on fewer lines.
  - The gem5 numbers track the trace model within about 8 points, except
    on small lines for conflict K=2 (16 B: 50% vs. 87.5%). With short lines,
    the O3 core overlaps more misses and breaks up the strict ping-pong the
    trace sees.
  - (Check the directions above against the paper's Figs. 3-6 and 3-7 when
    writing the report.)
- **The conflict kernels are an artefact of their 4 KiB stride.** Once the
  L1 reaches 8 KiB (K=2) or 16 KiB (K=4) their arrays no longer collide,
  their conflict misses vanish, and so does the victim cache's gain.
- **A victim cache cannot fix many-way conflicts.** At 8 KiB and above,
  86.7% of `matmul`'s misses are conflict misses. Its 64-row column walk
  maps onto a few sets, needing far more than 4 entries, so VC4 removes
  0.1–0.2%; the trace model agrees. The same happens at 16 B and 32 B
  lines.
- **Stream buffers depend on line size and memory timing.**
  - With 16 B lines, each prefetch covers little and the stream buffer
    hides almost nothing (`stream` +1%).
  - Open question for the report: at 128 B, `stream` gains only +4%
    against +31% at 64 B and +46% at 256 B. The baseline's own miss
    latency at 128 B is half that at 64 B or 256 B (12.5k vs. 25.5k / 30.9k
    ticks), so there is less to hide. Why only 61% of misses are served
    there is not yet explained.
- **Filtered stream buffers alone still hurt conflict K=4** at 1–8 KiB
  (−15% to −25%), for the ping-pong reason above. Only with the victim
  cache do they pay off everywhere.

## Next steps

1. Explain the 128 B-line `stream` anomaly (prefetch timing vs. DRAM burst
   size).
2. `--cpu timing` runs, closer to the paper's single-issue machine.
