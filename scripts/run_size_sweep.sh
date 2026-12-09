#!/usr/bin/env bash
# Cache-size and line-size sweeps (paper Figs. 3-6 / 3-7 style): every
# workload on the direct-mapped baseline, with a 4-entry victim cache, with
# a filtered 4x4 stream buffer, and with both, while varying
#   size: L1D 1, 2, 4, 8, 16, 32 KiB (64 B lines)      -> results/size
#   line: line size 16, 32, 64, 128, 256 B (4 KiB L1D)  -> results/line
# usage: scripts/run_size_sweep.sh [gem5 root] [size|line|both]
#        JOBS=8 to change parallelism (each run needs ~100-200 MB)
set -uo pipefail
GEM5=${1:-$HOME/gem5}
WHICH=${2:-both}
REPO=$(cd "$(dirname "$0")/.." && pwd)
JOBS=${JOBS:-8}

MECHS=(
  "base|"
  "vc4|--victim 4"
  "sbf|--streams 4 --stream-depth 4 --stream-filter 16"
  "vc4sbf|--victim 4 --streams 4 --stream-depth 4 --stream-filter 16"
)
WORKLOADS=(
  "conflict2|conflict|2 1000 4096 1024"
  "conflict4|conflict|4 1000 4096 512"
  "stream|stream|1048576 2"
  "matmul|matmul|64"
  "ptrchase|ptrchase|16384 500000"
  "qsort|qsort_int|20000 2"
)

run_one() {  # outroot config flags name bin args
  local root=$1 cfg=$2 flags=$3 name=$4 bin=$5 args=$6 out="$1/$2/$4"
  mkdir -p "$out"
  if "$GEM5/build/RISCV/gem5.opt" --outdir="$out" \
        "$REPO/configs/rv64_jouppi.py" $flags --classify \
        "$REPO/workloads/bin/$bin" --args "$args" > "$out/sim.log" 2>&1 &&
     grep -q "^$bin" "$out/sim.log"; then
    echo "ok   $cfg/$name: $(grep "^$bin" "$out/sim.log")"
  else
    echo "FAIL $cfg/$name -- see $out/sim.log"
  fi
}
export -f run_one
export GEM5 REPO

emit() {  # outroot point-name point-flags
  for m in "${MECHS[@]}"; do
    IFS='|' read -r mname mflags <<< "$m"
    for w in "${WORKLOADS[@]}"; do
      IFS='|' read -r name bin args <<< "$w"
      printf '%s\0%s\0%s\0%s\0%s\0%s\0' "$1" "$2_$mname" "$3 $mflags" \
          "$name" "$bin" "$args"
    done
  done
}

status=0
if [ "$WHICH" = size ] || [ "$WHICH" = both ]; then
  OUT="$REPO/results/size"; mkdir -p "$OUT"
  for kib in 1 2 4 8 16 32; do
    emit "$OUT" "l1d${kib}k" "--l1d-size ${kib}KiB"
  done | xargs -0 -n6 -P"$JOBS" bash -c 'run_one "$@"' _ | tee "$OUT.log"
  python3 "$REPO/scripts/parse_stats.py" "$OUT" > "$OUT/summary.csv"
  grep -q '^FAIL' "$OUT.log" && status=1
fi
if [ "$WHICH" = line ] || [ "$WHICH" = both ]; then
  OUT="$REPO/results/line"; mkdir -p "$OUT"
  for b in 16 32 64 128 256; do
    emit "$OUT" "line${b}" "--line $b"
  done | xargs -0 -n6 -P"$JOBS" bash -c 'run_one "$@"' _ | tee "$OUT.log"
  python3 "$REPO/scripts/parse_stats.py" "$OUT" > "$OUT/summary.csv"
  grep -q '^FAIL' "$OUT.log" && status=1
fi
exit $status
