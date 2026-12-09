#!/usr/bin/env bash
# Copy the student SimObjects (victim cache, 3C miss classifier) into a
# gem5 tree. Each lives in its own directory with its own SConscript, so no
# gem5 file is edited.
# usage: scripts/install_into_gem5.sh [gem5 root, default ~/gem5]
#        then: (cd ~/gem5 && scons build/RISCV/gem5.opt -j4)
set -euo pipefail
GEM5=${1:-$HOME/gem5}
REPO=$(cd "$(dirname "$0")/.." && pwd)
[ -f "$GEM5/SConstruct" ] || { echo "not a gem5 tree: $GEM5"; exit 1; }
for d in victim_cache miss_classifier; do
    mkdir -p "$GEM5/src/mem/$d"
    cp "$REPO"/gem5-src/mem/$d/* "$GEM5/src/mem/$d/"
    echo "Installed into $GEM5/src/mem/$d:"
    ls "$GEM5/src/mem/$d"
done
