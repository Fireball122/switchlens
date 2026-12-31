#!/usr/bin/env bash
# Builds the sysmodule for Linux (or WSL) against a simulated console and runs every scenario.
#   tests/run.sh                    all scenarios
#   tests/run.sh sleepWithPicture   one scenario
#   tests/run.sh sleepWithPicture v one scenario, with the module's log
set -euo pipefail
cd "$(dirname "$0")/.."
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
flags=(-std=c++17 -O1 -g -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined
       '-DSD_ROOT="sd"' -Itests/fake -Icommon -Isysmodule/source)
for src in main console pd_chip power util vpad; do
    extra=()
    [ "$src" = main ] && extra=(-Dmain=moduleMain)
    g++ "${flags[@]}" "${extra[@]}" -c "sysmodule/source/$src.cpp" -o "$out/$src.o"
done
g++ "${flags[@]}" -Wl,--wrap=fopen -pthread "$out"/*.o tests/sim.cpp tests/test_main.cpp -o "$out/tests"
ASAN_OPTIONS=detect_leaks=0 "$out/tests" "$@"
