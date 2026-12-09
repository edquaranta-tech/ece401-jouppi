#!/usr/bin/env bash
# Baseline sweep: every workload on a direct-mapped L1 (the paper's baseline)
# and on a 4-way L1 of the same size (how many misses are conflict misses
# that associativity -- and so a victim cache -- could remove).
# usage: scripts/run_baseline.sh [gem5 root, default ~/gem5]
set -uo pipefail
GEM5=${1:-$HOME/gem5}
REPO=$(cd "$(dirname "$0")/.." && pwd)
CFG="$REPO/configs/rv64_jouppi.py"
BIN="$REPO/workloads/bin"
OUT="$REPO/results/baseline"

WORKLOADS=(
  "conflict2|conflict|2 1000 4096 1024"
  "conflict4|conflict|4 1000 4096 512"
  "stream|stream|1048576 2"
  "matmul|matmul|64"
  "ptrchase|ptrchase|16384 500000"
  "qsort|qsort_int|20000 2"
)
CONFIGS=(
  "dm|--l1d-assoc 1 --l1i-assoc 1"
  "4way|--l1d-assoc 4 --l1i-assoc 4"
)

pids=()
for c in "${CONFIGS[@]}"; do
  IFS='|' read -r cname cargs <<< "$c"
  for w in "${WORKLOADS[@]}"; do
    IFS='|' read -r name bin args <<< "$w"
    out="$OUT/$cname/$name"
    mkdir -p "$out"
    # shellcheck disable=SC2086
    "$GEM5/build/RISCV/gem5.opt" --outdir="$out" "$CFG" $cargs \
        "$BIN/$bin" --args "$args" > "$out/sim.log" 2>&1 &
    pids+=("$!:$cname/$name:$bin")
  done
done

fail=0
for p in "${pids[@]}"; do
  IFS=':' read -r pid run bin <<< "$p"
  if wait "$pid" && grep -q "^$bin" "$OUT/$run/sim.log"; then
    echo "ok   $run: $(grep "^$bin" "$OUT/$run/sim.log")"
  else
    echo "FAIL $run -- see $OUT/$run/sim.log"; fail=1
  fi
done
python3 "$REPO/scripts/parse_stats.py" "$OUT" > "$OUT/summary.csv"
echo "Wrote $OUT/summary.csv"
exit $fail
