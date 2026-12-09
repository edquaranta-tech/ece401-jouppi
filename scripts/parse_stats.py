#!/usr/bin/env python3
"""Collect IPC and L1/L2 miss statistics from gem5 stats.txt files.

usage: parse_stats.py <results-dir>   -> CSV on stdout
Expects <results-dir>/<config>/<workload>/stats.txt.
Stat names differ slightly across gem5 versions, so each metric is matched
against a list of candidate names.
"""
import re
import sys
from pathlib import Path

CANDIDATES = {
    "insts": [r"simInsts"],
    "cycles": [r"system\.cpu\.numCycles"],
    "ipc": [r"system\.cpu\.ipc"],
    "l1d_acc": [r"system\.cpu\.dcache\.demandAccesses::total"],
    "l1d_miss": [r"system\.cpu\.dcache\.demandMisses::total"],
    # line misses that left the L1 (demandMisses also counts accesses
    # merged into an outstanding MSHR)
    "l1d_line_miss": [r"system\.cpu\.dcache\.demandMshrMisses::total"],
    "l1i_acc": [r"system\.cpu\.icache\.demandAccesses::total"],
    "l1i_miss": [r"system\.cpu\.icache\.demandMisses::total"],
    "l2_miss": [r"system\.l2cache\.demandMisses::total"],
    "vc_lookups": [r"system\.cpu\.dvictim\.lookups"],
    "vc_hits": [r"system\.cpu\.dvictim\.hits"],
    # 3C classifier (--classify): real L1D line misses by class, and real
    # victim-cache hits on conflict misses
    "compulsory": [r"system\.cpu\.dclassifier\.misses::compulsory"],
    "capacity": [r"system\.cpu\.dclassifier\.misses::capacity"],
    "conflict": [r"system\.cpu\.dclassifier\.misses::conflict"],
    "vc_conflict_hits": [r"system\.cpu\.dclassifier\.victimHits::conflict"],
    # stream buffers: lines present, and lines still in flight (the miss
    # waited for them)
    "sb_hits": [r"system\.cpu\.dvictim\.streamHits"],
    "sb_late": [r"system\.cpu\.dvictim\.streamLateHits"],
    "sb_prefetches": [r"system\.cpu\.dvictim\.prefetchesIssued"],
    "l2_acc": [r"system\.l2cache\.demandAccesses::total"],
}


def first_dump(text):
    """Return only the first stats dump (whole run)."""
    end = text.find("---------- End Simulation Statistics")
    return text if end < 0 else text[:end]


def grab(text, patterns):
    for pat in patterns:
        m = re.search(rf"^{pat}\s+([-\d.eE+naninf]+)", text, re.M)
        if m:
            try:
                return float(m.group(1))
            except ValueError:
                return None
    return None


def fmt(x, digits=4):
    if x is None:
        return ""
    return str(int(x)) if float(x).is_integer() else f"{x:.{digits}f}"


def main():
    root = Path(sys.argv[1] if len(sys.argv) > 1 else "results")
    print("config,workload,insts,cycles,ipc,l1d_accesses,l1d_misses,"
          "l1d_miss_pct,l1d_mpki,l1i_misses,l1i_miss_pct,l2_misses,"
          "vc_lookups,vc_hits,vc_hit_pct,l1d_line_misses,"
          "misses_removed_pct,compulsory,capacity,conflict,"
          "conflict_pct,vc_conflict_hits,conflict_removed_pct,"
          "sb_hits,sb_late,sb_prefetches,sb_removed_pct,l2_accesses")
    for stats in sorted(root.glob("*/*/stats.txt")):
        cfg, wl = stats.parent.parent.name, stats.parent.name
        v = {k: grab(first_dump(stats.read_text()), p)
             for k, p in CANDIDATES.items()}
        pct = lambda m, a: 100 * m / a if m is not None and a else None
        mpki = (1000 * v["l1d_miss"] / v["insts"]
                if v["l1d_miss"] is not None and v["insts"] else None)
        classes = [v[c] for c in ("compulsory", "capacity", "conflict")]
        classified = (sum(classes) if all(c is not None for c in classes)
                      else None)
        sb_served = (v["sb_hits"] + v["sb_late"]
                     if v["sb_hits"] is not None and v["sb_late"] is not None
                     else None)
        print(",".join([cfg, wl, fmt(v["insts"]), fmt(v["cycles"]),
                        fmt(v["ipc"]), fmt(v["l1d_acc"]), fmt(v["l1d_miss"]),
                        fmt(pct(v["l1d_miss"], v["l1d_acc"]), 2),
                        fmt(mpki, 3), fmt(v["l1i_miss"]),
                        fmt(pct(v["l1i_miss"], v["l1i_acc"]), 2),
                        fmt(v["l2_miss"]), fmt(v["vc_lookups"]),
                        fmt(v["vc_hits"]),
                        fmt(pct(v["vc_hits"], v["vc_lookups"]), 2),
                        fmt(v["l1d_line_miss"]),
                        # Jouppi's metric: L1 misses that no longer go
                        # to the next level
                        fmt(pct(v["vc_hits"], v["l1d_line_miss"]), 2),
                        fmt(v["compulsory"]), fmt(v["capacity"]),
                        fmt(v["conflict"]),
                        fmt(pct(v["conflict"], classified), 2),
                        fmt(v["vc_conflict_hits"]),
                        fmt(pct(v["vc_conflict_hits"], v["conflict"]), 2),
                        fmt(v["sb_hits"]), fmt(v["sb_late"]),
                        fmt(v["sb_prefetches"]),
                        fmt(pct(sb_served, v["l1d_line_miss"]), 2),
                        fmt(v["l2_acc"])]))


if __name__ == "__main__":
    main()
