#!/usr/bin/env python3
"""Stream buffer results (paper Section 4) from run_stream_sweep.sh.

usage: plot_stream.py [results/stream] [figures]
  -> <results>/stream.csv
  -> <figures>/stream_removed.svg   (no matplotlib needed)

Panels: % of L1D line misses served by the stream buffers vs. depth,
(a) 1-way and (b) 4-way in gem5 (hits on present lines + misses that waited
for an in-flight prefetch), (c) 1-way and (d) 4-way in the trace model
replayed on the baseline access stream (Jouppi's methodology).
"""
import re
import sys
from pathlib import Path

WORKLOADS = ["conflict2", "conflict4", "qsort", "ptrchase", "matmul", "stream"]
LABEL = {"conflict2": "conflict K=2", "conflict4": "conflict K=4",
         "qsort": "qsort", "ptrchase": "ptrchase", "matmul": "matmul",
         "stream": "stream"}
# reference categorical palette, slots 1-6 in fixed order (light surface)
COLOR = dict(zip(WORKLOADS, ["#2a78d6", "#eb6834", "#1baf7a", "#eda100",
                             "#e87ba4", "#008300"]))
GEM5_DEPTHS = [2, 4, 8]
TRACE_DEPTHS = [1, 2, 4, 8, 16]
CONFIGS = ["s1d2", "s1d4", "s1d8", "s4d2", "s4d4", "s4d8", "s4d4all",
           "s4d4sh", "s4d4cl", "s1d4f", "s4d4f", "s4d8f", "vc4", "vc4s4d4",
           "vc4s4d4f"]
C = "system.cpu.dclassifier."
V = "system.cpu.dvictim."


def stats(path):
    text = path.read_text()
    end = text.find("---------- End Simulation Statistics")
    text = text if end < 0 else text[:end]
    out = {}
    for m in re.finditer(r"^(\S+)\s+([-\d.eE+]+)", text, re.M):
        try:
            out[m.group(1)] = float(m.group(2))
        except ValueError:
            pass
    return out


def pct(a, b):
    return 100.0 * a / b if b else float("nan")


def collect(root):
    data, rows = {}, []
    for wl in WORKLOADS:
        base = stats(root / "base" / wl / "stats.txt")
        shadow_total = sum(base[C + f"shadowMisses::{c}"]
                           for c in ("compulsory", "capacity", "conflict"))
        d = {"ipc0": base["system.cpu.ipc"],
             "l2_0": base["system.l2cache.demandAccesses::total"]}
        for w in (1, 4):
            d[f"trace{w}"] = [pct(base[C + f"shadowSbHits::w{w}_d{n}"],
                                  shadow_total) for n in TRACE_DEPTHS]
        for cfg in CONFIGS:
            s = stats(root / cfg / wl / "stats.txt")
            lines = s["system.cpu.dcache.demandMshrMisses::total"]
            hits = s.get(V + "streamHits", 0.0)
            late = s.get(V + "streamLateHits", 0.0)
            vch = s.get(V + "hits", 0.0)
            by_class = [s.get(C + f"streamHits::{c}", 0.0)
                        for c in ("compulsory", "capacity", "conflict")]
            d[cfg] = {
                "removed": pct(hits + late, lines),
                "late_share": pct(late, hits + late),
                "vc_removed": pct(vch, lines),
                "speedup": 100.0 * (s["system.cpu.ipc"] / d["ipc0"] - 1),
                # the L2 counts our ReadSharedReq prefetches as demand
                "l2_traffic": pct(s["system.l2cache.demandAccesses::total"],
                                  d["l2_0"]),
                "useful": pct(hits + late, s.get(V + "prefetchesIssued", 0)),
                "class_mix": [pct(x, sum(by_class)) for x in by_class],
            }
            rows.append([wl, cfg, s["system.cpu.ipc"], d[cfg]["speedup"],
                         int(lines), int(hits), int(late),
                         d[cfg]["removed"], int(s.get(V + "prefetchesIssued",
                                                      0)),
                         d[cfg]["useful"], d[cfg]["l2_traffic"]])
        d["gem5_1"] = [d[f"s1d{n}"]["removed"] for n in GEM5_DEPTHS]
        d["gem5_4"] = [d[f"s4d{n}"]["removed"] for n in GEM5_DEPTHS]
        data[wl] = d
    return rows, data


def svg(data):
    W, H = 1010, 640
    pw, ph = 400, 200
    ink, ink2, grid = "#0b0b0b", "#52514e", "#e4e3df"
    panels = [("gem5_1", GEM5_DEPTHS, "(a) 1 stream buffer, gem5 timing"),
              ("gem5_4", GEM5_DEPTHS, "(b) 4-way stream buffer, gem5 timing"),
              ("trace1", TRACE_DEPTHS, "(c) 1 stream buffer, trace model"),
              ("trace4", TRACE_DEPTHS, "(d) 4-way stream buffer, trace model")]
    o = [f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {W} {H}" '
         f'width="100%" style="max-width:{W}px" font-family="Helvetica, '
         f'Arial, sans-serif" font-size="12">',
         f'<rect width="{W}" height="{H}" fill="#fcfcfb"/>',
         f'<text x="70" y="24" font-size="15" font-weight="600" '
         f'fill="{ink}">L1D misses served by sequential stream buffers vs. '
         f'depth (4 KiB direct-mapped L1D)</text>']
    for k, (key, xs_vals, title) in enumerate(panels):
        ox = 70 + (k % 2) * (pw + 110)
        oy = 64 + (k // 2) * (ph + 90)
        n = len(xs_vals)
        xs = lambda i: i * pw / (n - 1)
        ys = lambda v: ph - max(0.0, min(100.0, v)) / 100 * ph
        o.append(f'<g transform="translate({ox},{oy})">')
        o.append(f'<text x="0" y="-12" font-weight="600" fill="{ink}">'
                 f'{title}</text>')
        for v in range(0, 101, 25):
            o.append(f'<line x1="0" x2="{pw}" y1="{ys(v):.1f}" '
                     f'y2="{ys(v):.1f}" stroke="{grid}"/>')
            o.append(f'<text x="-8" y="{ys(v) + 4:.1f}" text-anchor="end" '
                     f'fill="{ink2}">{v}</text>')
        for i, d in enumerate(xs_vals):
            o.append(f'<text x="{xs(i):.1f}" y="{ph + 18}" '
                     f'text-anchor="middle" fill="{ink2}">{d}</text>')
        o.append(f'<text x="{pw / 2}" y="{ph + 36}" text-anchor="middle" '
                 f'fill="{ink2}">lines per stream buffer</text>')
        if k % 2 == 0:
            o.append(f'<text transform="translate(-44,{ph / 2}) '
                     f'rotate(-90)" text-anchor="middle" fill="{ink2}">'
                     f'% of L1D misses served</text>')
        for wl in WORKLOADS:
            vals = data[wl][key]
            pts = " ".join(f"{xs(i):.1f},{ys(v):.1f}"
                           for i, v in enumerate(vals))
            o.append(f'<polyline points="{pts}" fill="none" '
                     f'stroke="{COLOR[wl]}" stroke-width="2" '
                     f'stroke-linejoin="round"/>')
            for i, v in enumerate(vals):
                o.append(f'<circle cx="{xs(i):.1f}" cy="{ys(v):.1f}" r="4" '
                         f'fill="{COLOR[wl]}" stroke="#fcfcfb" '
                         f'stroke-width="2"><title>{LABEL[wl]}, depth '
                         f'{xs_vals[i]}: {v:.1f}%</title></circle>')
        o.append('</g>')
    lx, ly = 70, H - 22
    for wl in WORKLOADS:
        o.append(f'<line x1="{lx}" x2="{lx + 18}" y1="{ly}" y2="{ly}" '
                 f'stroke="{COLOR[wl]}" stroke-width="2"/>')
        o.append(f'<circle cx="{lx + 9}" cy="{ly}" r="4" '
                 f'fill="{COLOR[wl]}"/>')
        o.append(f'<text x="{lx + 24}" y="{ly + 4}" fill="{ink}">'
                 f'{LABEL[wl]}</text>')
        lx += 34 + 7.2 * len(LABEL[wl]) + 24
    o.append('</svg>')
    return "\n".join(o)


def main():
    root = Path(sys.argv[1] if len(sys.argv) > 1 else "results/stream")
    figs = Path(sys.argv[2] if len(sys.argv) > 2 else "figures")
    rows, data = collect(root)
    with open(root / "stream.csv", "w") as f:
        f.write("workload,config,ipc,speedup_pct,l1d_line_misses,sb_hits,"
                "sb_late_hits,sb_removed_pct,prefetches,useful_pct,"
                "l2_traffic_pct_of_base\n")
        for r in rows:
            f.write(",".join(f"{x:.2f}" if isinstance(x, float) else str(x)
                             for x in r) + "\n")
    figs.mkdir(parents=True, exist_ok=True)
    (figs / "stream_removed.svg").write_text(svg(data))

    def table(title, fn, cfgs=CONFIGS):
        print(title)
        print("  workload  " + " ".join(f"{c:>8}" for c in cfgs))
        for wl in WORKLOADS:
            print(f"  {wl:9s} " + " ".join(f"{fn(data[wl], c):8.1f}"
                                           for c in cfgs))
    table("% L1D misses served by stream buffers (gem5)",
          lambda d, c: d[c]["removed"])
    table("  of which the miss waited for the prefetch (%)",
          lambda d, c: d[c]["late_share"])
    table("IPC speedup % over DM baseline", lambda d, c: d[c]["speedup"])
    table("useful prefetches %", lambda d, c: d[c]["useful"])
    table("L2 requests, % of baseline", lambda d, c: d[c]["l2_traffic"])
    print("trace model, % of misses removed, depth " +
          "/".join(map(str, TRACE_DEPTHS)))
    for wl in WORKLOADS:
        print(f"  {wl:9s} 1-way " + " ".join(f"{v:5.1f}"
                                             for v in data[wl]["trace1"]) +
              "   4-way " + " ".join(f"{v:5.1f}" for v in data[wl]["trace4"]))
    print("class of misses served by s4d4 (compulsory / capacity / conflict %)")
    for wl in WORKLOADS:
        print(f"  {wl:9s} " + " / ".join(f"{v:5.1f}"
                                         for v in data[wl]["s4d4"]["class_mix"]))
    print("baseline IPC", {wl: round(data[wl]["ipc0"], 4) for wl in WORKLOADS})


if __name__ == "__main__":
    main()
