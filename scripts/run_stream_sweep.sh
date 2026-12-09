#!/usr/bin/env bash
# Stream buffer sweep (paper Section 4): every workload on the
# direct-mapped baseline, with 1-way and 4-way stream buffers of depth 2, 4
# and 8 (adaptive prefetch requests), with every entry compared (4x4all),
# with fixed ReadSharedReq (sh) or ReadCleanReq (cl) prefetches, and with a
# 4-entry victim cache alone and combined with a 4-way stream buffer
# (paper Section 5). The ...f configs add the 16-entry allocation filter
# (an extension beyond the paper).
# usage: scripts/run_stream_sweep.sh [gem5 root, default ~/gem5]
#        JOBS=8 to change parallelism (each run needs ~100 MB)
set -uo pipefail
GEM5=${1:-$HOME/gem5}
REPO=$(cd "$(dirname "$0")/.." && pwd)
OUT="$REPO/results/stream"
JOBS=${JOBS:-8}

CONFIGS=(
  "base|"
  "s1d2|--streams 1 --stream-depth 2"
  "s1d4|--streams 1 --stream-depth 4"
  "s1d8|--streams 1 --stream-depth 8"
  "s4d2|--streams 4 --stream-depth 2"
  "s4d4|--streams 4 --stream-depth 4"
  "s4d8|--streams 4 --stream-depth 8"
  "s4d4all|--streams 4 --stream-depth 4 --stream-all-entries"
  "s4d4sh|--streams 4 --stream-depth 4 --prefetch-policy shared"
  "s4d4cl|--streams 4 --stream-depth 4 --prefetch-policy clean"
  "s1d4f|--streams 1 --stream-depth 4 --stream-filter 16"
  "s4d4f|--streams 4 --stream-depth 4 --stream-filter 16"
  "s4d8f|--streams 4 --stream-depth 8 --stream-filter 16"
  "vc4|--victim 4"
  "vc4s4d4|--victim 4 --streams 4 --stream-depth 4"
  "vc4s4d4f|--victim 4 --streams 4 --stream-depth 4 --stream-filter 16"
)
WORKLOADS=(
  "conflict2|conflict|2 1000 4096 1024"
  "conflict4|conflict|4 1000 4096 512"
  "stream|stream|1048576 2"
  "matmul|matmul|64"
  "ptrchase|ptrchase|16384 500000"
  "qsort|qsort_int|20000 2"
)

run_one() {  # config flags name bin args
  local cfg=$1 flags=$2 name=$3 bin=$4 args=$5 out="$OUT/$1/$3"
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
export GEM5 REPO OUT
mkdir -p "$OUT"

for c in "${CONFIGS[@]}"; do
  IFS='|' read -r cfg flags <<< "$c"
  for w in "${WORKLOADS[@]}"; do
    IFS='|' read -r name bin args <<< "$w"
    printf '%s\0%s\0%s\0%s\0%s\0' "$cfg" "$flags" "$name" "$bin" "$args"
  done
done | xargs -0 -n5 -P"$JOBS" bash -c 'run_one "$@"' _ | tee "$OUT.log"

python3 "$REPO/scripts/parse_stats.py" "$OUT" > "$OUT/summary.csv"
echo "Wrote $OUT/summary.csv"
! grep -q '^FAIL' "$OUT.log"
