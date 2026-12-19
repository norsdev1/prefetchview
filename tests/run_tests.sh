#!/bin/sh
# Usage: tests/run_tests.sh <folder with .pf files>
# Builds the parser with AddressSanitizer/UBSan, parses every file, fuzzes them and runs the helper checks.
set -e
cd "$(dirname "$0")/.."
PF_DIR="${1:?give a folder with .pf files}"
OUT=$(mktemp -d)
FLAGS="-std=c++17 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall"
g++ $FLAGS -o "$OUT/dump" tests/dump.cpp src/prefetch.cpp
g++ $FLAGS -o "$OUT/fuzz" tests/fuzz.cpp src/prefetch.cpp
g++ $FLAGS -o "$OUT/tcore" tests/test_core.cpp src/prefetch.cpp

ok=0; bad=0
for f in $(find "$PF_DIR" -iname '*.pf'); do
  if "$OUT/dump" "$f" > /dev/null; then ok=$((ok+1)); else bad=$((bad+1)); echo "not parsed: $f"; fi
done
echo "parsed: $ok, rejected: $bad"
"$OUT/fuzz" 1000 $(find "$PF_DIR" -iname '*.pf')
"$OUT/tcore"
