#!/usr/bin/env bash
# Launch from a directory containing the private runner, symbol map and images.
# Use a clean directory for each run to avoid mixing counters and checkpoints.
set -euo pipefail
program=$(realpath "${SE_PROGRAM:?Set SE_PROGRAM for the local FNAF replay}")
unset SE_PROGRAM
d=$(pwd -P)
mkdir -- "$1"
cd -- "$1"
workload() {
    local id=$1
    shift
    mkdir "$id"
    ( cd "$id"
      timeout 240 env WORK_LOG="$id.csv" "$@" >"$id.log" 2>"$id.err"
    )
}
workload game SE_PROGRAM="$program" CYCLES=1 REPLAY=1 STOP_WORK=1 PAN=1 \
    "$d/run" run "$d/game.img" "$d/TI8XEMU.map" 2 180000 last.raw & a=$!
workload cse CYCLES=1 CSE_WORK=1 \
    "$d/run" run "$d/cse.img" "$d/TI8XEMU.map" 2 240000 boot.raw & b=$!
workload os GRAPH_CHECK=1 CHECK=os.bin \
    "$d/run" run "$d/se.img" "$d/TI8XEMU.map" 2 180000 graph.raw & c=$!
rc=0
for pid in "$a" "$b" "$c"; do wait "$pid" || rc=1; done
if ((rc)); then echo 'Replay failed. Inspect the individual stderr logs.' >&2; exit 1; fi
cat game/game.csv os/os.csv cse/cse.csv
