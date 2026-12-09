#!/usr/bin/env bash
# Victim cache sweep (paper Fig. 3-5 style): every workload on the
# direct-mapped baseline (vc0) and with 1, 2, 4, 8 and 15 victim entries.
# usage: scripts/run_victim_sweep.sh [gem5 root, default ~/gem5]
#        JOBS=8 to change parallelism (each run needs ~100 MB)
#        CLASSIFY=0 to run without the 3C MissClassifier (it observes only;
#        timing is identical with or without it)
set -uo pipefail
GEM5=${1:-$HOME/gem5}
REPO=$(cd "$(dirname "$0")/.." && pwd)
OUT="$REPO/results/victim"
JOBS=${JOBS:-8}
ENTRIES=(${ENTRIES:-0 1 2 4 8 15})
if [ "${CLASSIFY:-1}" = 1 ]; then CLASSIFY_ARG=--classify; else CLASSIFY_ARG=; fi

WORKLOADS=(
  "conflict2|conflict|2 1000 4096 1024"
  "conflict4|conflict|4 1000 4096 512"
  "stream|stream|1048576 2"
  "matmul|matmul|64"
  "ptrchase|ptrchase|16384 500000"
  "qsort|qsort_int|20000 2"
)

run_one() {  # entries name bin args
  local e=$1 name=$2 bin=$3 args=$4 out="$OUT/vc$1/$2"
  mkdir -p "$out"
  if "$GEM5/build/RISCV/gem5.opt" --outdir="$out" \
        "$REPO/configs/rv64_jouppi.py" --victim "$e" $CLASSIFY_ARG \
        "$REPO/workloads/bin/$bin" --args "$args" > "$out/sim.log" 2>&1 &&
     grep -q "^$bin" "$out/sim.log"; then
    echo "ok   vc$e/$name: $(grep "^$bin" "$out/sim.log")"
  else
    echo "FAIL vc$e/$name -- see $out/sim.log"
  fi
}
export -f run_one
export GEM5 REPO OUT CLASSIFY_ARG
mkdir -p "$OUT"

for e in "${ENTRIES[@]}"; do
  for w in "${WORKLOADS[@]}"; do
    IFS='|' read -r name bin args <<< "$w"
    printf '%s\0%s\0%s\0%s\0' "$e" "$name" "$bin" "$args"
  done
done | xargs -0 -n4 -P"$JOBS" bash -c 'run_one "$@"' _ | tee "$OUT.log"

python3 "$REPO/scripts/parse_stats.py" "$OUT" > "$OUT/summary.csv"
echo "Wrote $OUT/summary.csv"
! grep -q '^FAIL' "$OUT.log"
