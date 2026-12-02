#!/usr/bin/env bash
# Build firmware/src/main.cpp (unmodified) for the PC, run the breadboard simulation, then send the
# simulated uploads to the real server/server.py and check them there.
# Needs g++ and python3 (Linux, macOS, or WSL on Windows: wsl bash tools/firmware_sim/run.sh).
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
OUT="$HERE/out"
mkdir -p "$OUT"
echo "Compiling firmware/src/main.cpp against the simulated board..."
g++ -std=gnu++17 -Wall -Wextra -Wformat=2 -Wno-unused-parameter -I "$HERE/mock" \
    "$ROOT/firmware/src/main.cpp" "$HERE/sim.cpp" -o "$OUT/sim"
status=0
"$OUT/sim" 1 "$OUT" || status=$?
"$OUT/sim" 2 "$OUT" || status=$((status + $?))
python3 "$HERE/replay_to_server.py" "$OUT/posts.tsv" || status=$((status + 1))
echo
if [ "$status" -eq 0 ]; then echo "ALL CHECKS PASSED"; else echo "SOME CHECKS FAILED"; fi
exit "$status"
