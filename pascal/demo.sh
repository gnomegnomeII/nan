#!/bin/sh
# demo.sh — compile and run Pascal programs with the NaN Pascal compiler.
#
# The compiler itself (pascal/pasc.nan) is a pure-number NaN program:
#
#   demo.pas --(nanvm pasc.nanb)--> compiled .nan --(nanasm)--> .nanb --(nanvm)--> output
#
# usage: ./demo.sh [file.pas] [program args...]
set -eu
cd "$(dirname "$0")/.."
make -s all pascal

PAS="${1:-pascal/demo1.pas}"
shift 2>/dev/null || true
BASE="$(basename "$PAS" .pas)"

./bin/nanvm  pascal/pasc.nanb < "$PAS" > "pascal/$BASE.nan"
./bin/nanasm "pascal/$BASE.nan" -o "pascal/$BASE.nanb"
./bin/nanvm  "pascal/$BASE.nanb" "$@"
