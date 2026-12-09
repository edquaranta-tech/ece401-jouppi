#!/usr/bin/env bash
# Live demo for the presentation: the conflict K=4 kernel (4 arrays exactly
# 4 KiB apart, so they fight over the same sets of the 4 KiB direct-mapped
# L1D) on the baseline and with a 4-entry victim cache, run side by side.
#
# usage: scripts/demo.sh [--all] [--stream] [--iters N] [gem5 root, default ~/gem5]
#   --all      add a third run: victim cache + filtered 4x4 stream buffers
#   --stream   use the sequential stream workload instead (1 MiB, 2 passes):
#              no conflicts, so the victim cache does nothing and only the
#              stream buffers help (implies --all)
#   --iters N  kernel iterations (default 1000; the slide's numbers)
set -uo pipefail
REPO=$(cd "$(dirname "$0")/.." && pwd)
GEM5=$HOME/gem5
ALL=0
STREAM=0
ITERS=1000
while [ $# -gt 0 ]; do
  case $1 in
    --all) ALL=1 ;;
    --stream) STREAM=1; ALL=1 ;;
    --iters) ITERS=$2; shift ;;
    *) GEM5=$1 ;;
  esac
  shift
done
BIN="$GEM5/build/RISCV/gem5.opt"
if [ $STREAM = 1 ]; then
  WNAME=stream; ARGS="1048576 2"
else
  WNAME=conflict; ARGS="4 $ITERS 4096 512"
fi
WL="$REPO/workloads/bin/$WNAME"
OUT=${TMPDIR:-/tmp}/jouppi-demo-$WNAME
[ -x "$BIN" ] || { echo "gem5 not found at $BIN"; exit 1; }
[ -x "$WL" ] || { echo "build the workloads first: (cd workloads && make)"; exit 1; }
rm -rf "$OUT"; mkdir -p "$OUT"

B=$(tput bold 2>/dev/null || true); N=$(tput sgr0 2>/dev/null || true)
echo
if [ $STREAM = 1 ]; then
  echo "${B}Jouppi stream buffer demo${N}: stream kernel, reads 1 MiB in order, twice"
  echo "No two lines fight over a set, so a victim cache has nothing to catch;"
  echo "stream buffers prefetch the next lines before they are needed"
else
  echo "${B}Jouppi victim cache demo${N}: conflict kernel, 4 arrays 4 KiB apart"
  echo "4 KiB direct-mapped L1D: all four arrays map to the same sets"
fi
echo

configs=("base|" "vc4|--victim 4")
[ $ALL = 1 ] && configs+=("vc4sb|--victim 4 --streams 4 --stream-depth 4 --stream-filter 16")

start=$(date +%s)
for c in "${configs[@]}"; do
  IFS='|' read -r name flags <<< "$c"
  mkdir -p "$OUT/$name"
  echo "  \$ gem5.opt configs/rv64_jouppi.py ${flags:+$flags }--classify $WNAME --args \"$ARGS\""
  "$BIN" --outdir="$OUT/$name" "$REPO/configs/rv64_jouppi.py" $flags \
      --classify "$WL" --args "$ARGS" > "$OUT/$name/sim.log" 2>&1 &
done
echo
spin='|/-\'
i=0
while [ -n "$(jobs -r)" ]; do
  printf "\r  simulating ... %s  %3ds" "${spin:i++%4:1}" $(( $(date +%s) - start ))
  sleep 0.25
done
wait
printf "\r  done in %ds                    \n\n" $(( $(date +%s) - start ))

python3 - "$OUT" $ALL $WNAME <<'EOF'
import re, sys
from pathlib import Path
out, all_, wname = Path(sys.argv[1]), sys.argv[2] == "1", sys.argv[3]
names = ["base", "vc4"] + (["vc4sb"] if all_ else [])
heads = {"base": "baseline (DM)", "vc4": "+ victim cache (4)",
         "vc4sb": "+ VC + stream bufs"}

def stats(n):
    t = (out / n / "stats.txt").read_text()
    t = t.split("---------- End Simulation Statistics")[0]
    g = lambda k: float(m.group(1)) if (m := re.search(
        rf"^{re.escape(k)}\s+([-\d.eE+]+)", t, re.M)) else 0.0
    log = (out / n / "sim.log").read_text()
    chk = re.search(rf"^({wname} .*?)(\s+time=.*)?$", log, re.M)
    return {
        "ipc": g("system.cpu.ipc"),
        "cycles": g("system.cpu.numCycles"),
        "lines": g("system.cpu.dcache.demandMshrMisses::total"),
        "conflict": g("system.cpu.dclassifier.misses::conflict"),
        "vchits": g("system.cpu.dvictim.hits"),
        "sbhits": g("system.cpu.dvictim.streamHits")
                  + g("system.cpu.dvictim.streamLateHits"),
        "l2": g("system.l2cache.demandAccesses::total"),
        "check": chk.group(1) if chk else "(no output)",
    }

S = {n: stats(n) for n in names}
b = S["base"]
w = 20
def row(label, f, delta=None):
    cells = []
    for n in names:
        txt = f(S[n])
        if delta and n != "base":
            txt += f"  {delta(S[n]):+.0f}%"
        cells.append(f"{txt:>{w}}")
    print(f"  {label:<28}" + "".join(cells))

print(f"  {'':<28}" + "".join(f"{heads[n]:>{w}}" for n in names))
print("  " + "-" * (28 + w * len(names)))
row("IPC", lambda s: f"{s['ipc']:.2f}",
    lambda s: 100 * (s["ipc"] / b["ipc"] - 1))
row("cycles", lambda s: f"{s['cycles']:,.0f}")
row("L1D misses *", lambda s: f"{s['lines']:,.0f}")
row("  caught by victim cache", lambda s: "-" if not s["vchits"] else
    f"{s['vchits']:,.0f} ({100 * s['vchits'] / s['lines']:.0f}%)")
if all_:
    row("  caught by stream buffers", lambda s: "-" if not s["sbhits"] else
        f"{s['sbhits']:,.0f} ({100 * s['sbhits'] / s['lines']:.0f}%)")
row("misses that reach the L2", lambda s: f"{s['l2']:,.0f}",
    lambda s: 100 * (s["l2"] / b["l2"] - 1))
print()
if wname == "conflict":
    print("  * more L1 misses with a victim cache: its hits return so fast that")
    print("    fewer accesses wait on (merge into) an earlier miss to the same line")
else:
    print("  * the victim cache finds no conflicts to catch; the stream buffers")
    print("    hide the miss time by prefetching, so misses stay but cost less")
print()
same = len({S[n]["check"] for n in names}) == 1
print(f"  program output: {b['check']}")
print("  identical in every run: " + ("YES" if same else "NO - CHECK!"))
print()
EOF
