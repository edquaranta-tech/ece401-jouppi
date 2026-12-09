#!/usr/bin/env python3
"""3C summary and Jouppi-style figure from a victim sweep (--classify runs).

usage: plot_3c.py [results/victim] [figures]
  -> <results>/threec.csv
  -> <figures>/conflict_removed.svg   (no matplotlib needed)

Three panels of "% of conflict misses removed vs. entries":
  (a) the gem5 VictimCache, measured in each vcE run (victim hits on misses
      the classifier labelled conflict / conflict misses in that run);
  (b) the trace-driven victim-cache model and (c) miss-cache model,
      both replayed on the baseline (vc0) L1D access stream.
"""
import re
import sys
from pathlib import Path

ENTRIES = [1, 2, 4, 8, 15]
WORKLOADS = ["conflict2", "conflict4", "qsort", "ptrchase", "matmul", "stream"]
LABEL = {"conflict2": "conflict K=2", "conflict4": "conflict K=4",
         "qsort": "qsort", "ptrchase": "ptrchase", "matmul": "matmul",
         "stream": "stream"}
# reference categorical palette, slots 1-6 in fixed order (light surface)
COLOR = dict(zip(WORKLOADS, ["#2a78d6", "#eb6834", "#1baf7a", "#eda100",
                             "#e87ba4", "#008300"]))
P = "system.cpu.dclassifier."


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
    rows, data = [], {}
    for wl in WORKLOADS:
        base = stats(root / "vc0" / wl / "stats.txt")
        shadow_conf = base[P + "shadowMisses::conflict"]
        d = {"real": [], "svc": [], "smc": []}
        cls = [base[P + "misses::" + c]
               for c in ("compulsory", "capacity", "conflict")]
        d["mix"] = [pct(c, sum(cls)) for c in cls]
        for e in ENTRIES:
            s = stats(root / f"vc{e}" / wl / "stats.txt")
            real = pct(s[P + "victimHits::conflict"], s[P + "misses::conflict"])
            svc = pct(base[P + f"shadowVcConflictHits::e{e}"], shadow_conf)
            smc = pct(base[P + f"shadowMcConflictHits::e{e}"], shadow_conf)
            d["real"].append(real)
            d["svc"].append(svc)
            d["smc"].append(smc)
            rows.append([wl, e, int(s[P + "misses::conflict"]),
                         int(s[P + "victimHits::conflict"]), real,
                         int(shadow_conf), svc, smc])
        data[wl] = d
    return rows, data


def svg(data):
    W, H = 1010, 380
    pw, ph, top, left0, gap = 260, 230, 60, 60, 50
    xs = lambda i: i * pw / (len(ENTRIES) - 1)
    ys = lambda v: ph - max(0.0, min(100.0, v)) / 100 * ph
    ink, ink2, grid = "#0b0b0b", "#52514e", "#e4e3df"
    o = [f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {W} {H}" '
         f'width="100%" style="max-width:{W}px" font-family="Helvetica, Arial, '
         f'sans-serif" font-size="12">',
         f'<rect width="{W}" height="{H}" fill="#fcfcfb"/>',
         f'<text x="{left0}" y="24" font-size="15" font-weight="600" '
         f'fill="{ink}">Conflict misses removed vs. buffer entries '
         f'(4 KiB direct-mapped L1D, 64 B lines)</text>']
    panels = [("real", "(a) Victim cache, gem5 timing"),
              ("svc", "(b) Victim cache, trace model"),
              ("smc", "(c) Miss cache, trace model")]
    for p, (key, title) in enumerate(panels):
        ox = left0 + p * (pw + gap + 20)
        o.append(f'<g transform="translate({ox},{top})">')
        o.append(f'<text x="0" y="-12" font-weight="600" fill="{ink}">'
                 f'{title}</text>')
        for v in range(0, 101, 25):
            y = ys(v)
            o.append(f'<line x1="0" x2="{pw}" y1="{y:.1f}" y2="{y:.1f}" '
                     f'stroke="{grid}" stroke-width="1"/>')
            o.append(f'<text x="-8" y="{y + 4:.1f}" text-anchor="end" '
                     f'fill="{ink2}">{v}</text>')
        for i, e in enumerate(ENTRIES):
            o.append(f'<text x="{xs(i):.1f}" y="{ph + 18}" '
                     f'text-anchor="middle" fill="{ink2}">{e}</text>')
        o.append(f'<text x="{pw / 2}" y="{ph + 38}" text-anchor="middle" '
                 f'fill="{ink2}">entries</text>')
        if p == 0:
            o.append(f'<text transform="translate(-42,{ph / 2}) rotate(-90)" '
                     f'text-anchor="middle" fill="{ink2}">% of conflict '
                     f'misses removed</text>')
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
                         f'stroke-width="2"><title>{LABEL[wl]}, '
                         f'{ENTRIES[i]} entries: {v:.1f}%</title></circle>')
        o.append('</g>')
    # legend, one row under the panels
    lx, ly = left0, top + ph + 70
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
    root = Path(sys.argv[1] if len(sys.argv) > 1 else "results/victim")
    figs = Path(sys.argv[2] if len(sys.argv) > 2 else "figures")
    rows, data = collect(root)
    with open(root / "threec.csv", "w") as f:
        f.write("workload,entries,conflict_misses,vc_conflict_hits,"
                "conflict_removed_pct,trace_conflict_misses,"
                "trace_vc_removed_pct,trace_mc_removed_pct\n")
        for r in rows:
            f.write(",".join(f"{x:.2f}" if isinstance(x, float) else str(x)
                             for x in r) + "\n")
    figs.mkdir(parents=True, exist_ok=True)
    (figs / "conflict_removed.svg").write_text(svg(data))

    print("baseline L1D line-miss mix (compulsory / capacity / conflict %)")
    for wl in WORKLOADS:
        print(f"  {wl:9s} " + " / ".join(f"{v:5.1f}" for v in data[wl]["mix"]))
    for key, name in (("real", "gem5 victim cache"),
                      ("svc", "trace victim cache"),
                      ("smc", "trace miss cache")):
        print(f"% conflict misses removed, {name}")
        print("  workload  " + " ".join(f"{e:>6}" for e in ENTRIES))
        for wl in WORKLOADS:
            print(f"  {wl:9s} " + " ".join(f"{v:6.1f}" for v in data[wl][key]))


if __name__ == "__main__":
    main()
