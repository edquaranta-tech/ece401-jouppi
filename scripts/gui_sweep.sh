#!/usr/bin/env bash
# Runs a set of gem5 configurations in parallel for the gem5 parameter window
# (demo_launchers/gem5_gui.ps1) and prints one result line per run as it ends:
#
#   @R <label> <ok|fail> <ipc> <cycles> <l1d_line_misses> <victim_hits>
#      <stream_hits> <l2_requests> <seconds> <program output...>
#
# usage: scripts/gui_sweep.sh <workload> "<workload args>" <label> "<flags>"
#            [<label> "<flags>" ...]
#   workload  a binary in workloads/bin (conflict, stream, matmul, qsort_int,
#             ptrchase); flags are passed to configs/rv64_jouppi.py
#   env: GEM5 (default ~/gem5), JOBS (default: number of cores), OUT
#        (default /tmp/jouppi-gui)
set -uo pipefail
REPO=$(cd "$(dirname "$0")/.." && pwd)
GEM5=${GEM5:-$HOME/gem5}
BIN="$GEM5/build/RISCV/gem5.opt"
JOBS=${JOBS:-$(nproc)}
OUT=${OUT:-${TMPDIR:-/tmp}/jouppi-gui}
WL="$REPO/workloads/bin/$1"; ARGS=$2; shift 2
[ -x "$BIN" ] || { echo "@E gem5 not found at $BIN"; exit 1; }
[ -x "$WL" ] || { echo "@E workload not built: $WL (run: cd workloads && make)"; exit 1; }
rm -rf "$OUT"; mkdir -p "$OUT"

run_one() {   # label, flags
  local d="$OUT/$1" t0=$SECONDS
  mkdir -p "$d"
  # shellcheck disable=SC2086
  "$BIN" --outdir="$d" "$REPO/configs/rv64_jouppi.py" $2 "$WL" --args "$ARGS" \
      > "$d/sim.log" 2>&1
  local rc=$?
  python3 - "$d" "$1" "$rc" $(( SECONDS - t0 )) <<'EOF'
import re, sys
from pathlib import Path
d, label, rc, secs = Path(sys.argv[1]), sys.argv[2], sys.argv[3], sys.argv[4]
st = d / "stats.txt"
t = st.read_text().split("---------- End Simulation Statistics")[0] if st.exists() else ""
def g(k):
    m = re.search(rf"^{re.escape(k)}\s+([-\d.eE+]+)", t, re.M)
    return float(m.group(1)) if m else 0.0
log = (d / "sim.log").read_text(errors="replace") if (d / "sim.log").exists() else ""
out = [l for l in log.splitlines() if re.search(r"\b(sum|trace|check)=", l)]
ok = rc == "0" and t != "" and bool(out)
vals = [g("system.cpu.ipc"), g("system.cpu.numCycles"),
        g("system.cpu.dcache.demandMshrMisses::total"), g("system.cpu.dvictim.hits"),
        g("system.cpu.dvictim.streamHits") + g("system.cpu.dvictim.streamLateHits"),
        g("system.l2cache.demandAccesses::total")]
prog = out[-1].strip() if out else (log.strip().splitlines() or ["(no output)"])[-1][:120]
print("@R", label, "ok" if ok else "fail", f"{vals[0]:.4f}",
      " ".join(f"{v:.0f}" for v in vals[1:]), secs, prog, flush=True)
EOF
}

echo "@S $(( $# / 2 )) runs, $JOBS at a time"
while [ $# -ge 2 ]; do
  while [ "$(jobs -rp | wc -l)" -ge "$JOBS" ]; do wait -n; done
  run_one "$1" "$2" &
  shift 2
done
wait
echo "@D"
