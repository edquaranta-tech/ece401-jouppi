#!/usr/bin/env python3
"""Cache-size and line-size sweeps (run_size_sweep.sh), paper Figs. 3-6/3-7.

usage: plot_sizes.py [results] [figures]
  -> <results>/size/sizes.csv, <results>/line/sizes.csv
  -> <figures>/size_sweep.svg, <figures>/line_sweep.svg   (no matplotlib)

Panels per sweep:
  (a) conflict misses as a share of all L1D misses (baseline);
  (b) % of conflict misses removed by the 4-entry victim cache (gem5);
  (c) IPC speedup of victim cache + filtered 4x4 stream buffer.
Points with fewer than MIN_CONFLICT conflict misses are left out of (b):
the percentage is meaningless there.
"""
import re
import sys
from pathlib import Path

WORKLOADS = ["conflict2", "conflict4", "qsort", "ptrchase", "matmul", "stream"]
LABEL = {"conflict2": "conflict K=2", "conflict4": "conflict K=4",
         "qsort": "qsort", "ptrchase": "ptrchase", "matmul": "matmul",
         "stream": "stream"}
COLOR = dict(zip(WORKLOADS, ["#2a78d6", "#eb6834", "#1baf7a", "#eda100",
                             "#e87ba4", "#008300"]))
SWEEPS = {
    "size": ("l1d{}k", [1, 2, 4, 8, 16, 32], "L1D size (KiB), 64 B lines",
             "L1D size"),
    "line": ("line{}", [16, 32, 64, 128, 256], "line size (B), 4 KiB L1D",
             "line size"),
}
MECHS = ["vc4", "sbf", "vc4sbf"]
MIN_CONFLICT = 500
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
    return 100.0 * a / b if b else None


def collect(root, fmt, points):
    data, rows = {}, []
    for wl in WORKLOADS:
        d = {k: [] for k in ("conf_share", "vc_conf_removed",
                             "trace_vc_conf_removed", "miss_pct", "ipc0",
                             "sb_served") + tuple(f"sp_{m}" for m in MECHS)}
        for p in points:
            pre = fmt.format(p)
            b = stats(root / f"{pre}_base" / wl / "stats.txt")
            cls = [b[C + f"misses::{c}"]
                   for c in ("compulsory", "capacity", "conflict")]
            shadow_conf = b[C + "shadowMisses::conflict"]
            d["conf_share"].append(pct(cls[2], sum(cls)))
            d["miss_pct"].append(pct(
                b["system.cpu.dcache.demandMisses::total"],
                b["system.cpu.dcache.demandAccesses::total"]))
            d["ipc0"].append(b["system.cpu.ipc"])
            d["trace_vc_conf_removed"].append(
                pct(b[C + "shadowVcConflictHits::e4"], shadow_conf)
                if shadow_conf >= MIN_CONFLICT else None)
            v = stats(root / f"{pre}_vc4" / wl / "stats.txt")
            conf = v[C + "misses::conflict"]
            d["vc_conf_removed"].append(
                pct(v[C + "victimHits::conflict"], conf)
                if conf >= MIN_CONFLICT else None)
            s = stats(root / f"{pre}_sbf" / wl / "stats.txt")
            d["sb_served"].append(pct(
                s.get(V + "streamHits", 0) + s.get(V + "streamLateHits", 0),
                s["system.cpu.dcache.demandMshrMisses::total"]))
            for m in MECHS:
                x = stats(root / f"{pre}_{m}" / wl / "stats.txt")
                d[f"sp_{m}"].append(100 * (x["system.cpu.ipc"] /
                                           b["system.cpu.ipc"] - 1))
            i = len(d["ipc0"]) - 1
            rows.append([wl, p] + [d[k][i] for k in (
                "miss_pct", "conf_share", "vc_conf_removed",
                "trace_vc_conf_removed", "sb_served", "ipc0",
                "sp_vc4", "sp_sbf", "sp_vc4sbf")])
        data[wl] = d
    return rows, data


def svg(data, points, xlabel, title):
    W, H = 1010, 400
    pw, ph = 260, 230
    ink, ink2, grid = "#0b0b0b", "#52514e", "#e4e3df"
    sp_vals = [v for wl in WORKLOADS for v in data[wl]["sp_vc4sbf"]]
    sp_hi = max(25, 25 * (int(max(sp_vals)) // 25 + 1))
    sp_lo = min(0, 25 * (int(min(sp_vals)) // 25 - (min(sp_vals) < 0)))
    panels = [("conf_share", 0, 100, "(a) conflict share of L1D misses, %"),
              ("vc_conf_removed", 0, 100,
               "(b) conflict misses removed by VC4, %"),
              ("sp_vc4sbf", sp_lo, sp_hi,
               "(c) IPC speedup, VC4 + filtered 4x4 SB, %")]
    o = [f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {W} {H}" '
         f'width="100%" style="max-width:{W}px" font-family="Helvetica, '
         f'Arial, sans-serif" font-size="12">',
         f'<rect width="{W}" height="{H}" fill="#fcfcfb"/>',
         f'<text x="60" y="24" font-size="15" font-weight="600" '
         f'fill="{ink}">{title}</text>']
    n = len(points)
    xs = lambda i: i * pw / (n - 1)
    for k, (key, lo, hi, ptitle) in enumerate(panels):
        ox = 60 + k * (pw + 70)
        ys = lambda v: ph - (max(lo, min(hi, v)) - lo) / (hi - lo) * ph
        o.append(f'<g transform="translate({ox},60)">')
        o.append(f'<text x="0" y="-12" font-weight="600" fill="{ink}">'
                 f'{ptitle}</text>')
        step = 25 if hi - lo <= 150 else 50
        for v in range(int(lo), int(hi) + 1, step):
            o.append(f'<line x1="0" x2="{pw}" y1="{ys(v):.1f}" '
                     f'y2="{ys(v):.1f}" stroke="{grid if v else "#b7b6b0"}"/>')
            o.append(f'<text x="-8" y="{ys(v) + 4:.1f}" text-anchor="end" '
                     f'fill="{ink2}">{v}</text>')
        for i, p in enumerate(points):
            o.append(f'<text x="{xs(i):.1f}" y="{ph + 18}" '
                     f'text-anchor="middle" fill="{ink2}">{p}</text>')
        o.append(f'<text x="{pw / 2}" y="{ph + 36}" text-anchor="middle" '
                 f'fill="{ink2}">{xlabel}</text>')
        for wl in WORKLOADS:
            vals = data[wl][key]
            seg = []
            for i, v in enumerate(vals + [None]):
                if v is None:
                    if len(seg) > 1:
                        o.append('<polyline points="' + " ".join(seg) +
                                 f'" fill="none" stroke="{COLOR[wl]}" '
                                 f'stroke-width="2" stroke-linejoin="round"/>')
                    seg = []
                    continue
                seg.append(f"{xs(i):.1f},{ys(v):.1f}")
            for i, v in enumerate(vals):
                if v is None:
                    continue
                o.append(f'<circle cx="{xs(i):.1f}" cy="{ys(v):.1f}" r="4" '
                         f'fill="{COLOR[wl]}" stroke="#fcfcfb" '
                         f'stroke-width="2"><title>{LABEL[wl]}, {points[i]}: '
                         f'{v:.1f}%</title></circle>')
        o.append('</g>')
    lx, ly = 60, H - 22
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


def show(v, f="{:6.1f}"):
    return f.format(v) if v is not None else "     -"


def main():
    root = Path(sys.argv[1] if len(sys.argv) > 1 else "results")
    figs = Path(sys.argv[2] if len(sys.argv) > 2 else "figures")
    figs.mkdir(parents=True, exist_ok=True)
    for sweep, (fmt, points, xlabel, name) in SWEEPS.items():
        if not (root / sweep).is_dir():
            continue
        rows, data = collect(root / sweep, fmt, points)
        with open(root / sweep / "sizes.csv", "w") as f:
            f.write("workload,point,l1d_miss_pct,conflict_share_pct,"
                    "vc4_conflict_removed_pct,trace_vc4_conflict_removed_pct,"
                    "sbf_served_pct,base_ipc,speedup_vc4,speedup_sbf,"
                    "speedup_vc4sbf\n")
            for r in rows:
                f.write(",".join("" if x is None else
                                 (f"{x:.2f}" if isinstance(x, float)
                                  else str(x)) for x in r) + "\n")
        (figs / f"{sweep}_sweep.svg").write_text(svg(
            data, points, xlabel,
            f"Victim cache and stream buffers vs. {name}"))
        print(f"===== {sweep} sweep: {xlabel}")
        hdr = "  workload  " + " ".join(f"{p:>6}" for p in points)
        for key, title in (
                ("miss_pct", "baseline L1D miss rate %"),
                ("conf_share", "conflict share of misses %"),
                ("vc_conf_removed", "conflict misses removed by VC4 (gem5) %"),
                ("trace_vc_conf_removed", "  same, trace model %"),
                ("sb_served", "misses served by filtered 4x4 SB %"),
                ("sp_vc4", "IPC speedup VC4 %"),
                ("sp_sbf", "IPC speedup filtered 4x4 SB %"),
                ("sp_vc4sbf", "IPC speedup VC4 + filtered SB %")):
            print(title)
            print(hdr)
            for wl in WORKLOADS:
                print(f"  {wl:9s} " + " ".join(show(v)
                                               for v in data[wl][key]))


if __name__ == "__main__":
    main()
