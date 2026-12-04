#!/bin/bash
# Re-run the tuning experiments from the report (all at 10 % loss, 5 runs each, plus two full loss sweeps).
# Usage (from the repo root): ./experiments/run_tuning.sh <file>     e.g. ./experiments/run_tuning.sh test12mb.bin
# Builds in experiments/build/ and writes one CSV per configuration to experiments/data/.
set -e
FILE=$(cd "$(dirname "${1:?usage: $0 <file>}")" && pwd)/$(basename "$1")
ROOT=$(cd "$(dirname "$0")/.." && pwd)
B="$ROOT/experiments/build"; OUT="$ROOT/experiments/data"
mkdir -p "$B" "$OUT"
cp "$ROOT"/*.h "$ROOT"/receiver.c "$ROOT"/run_experiments.sh "$B/"
cd "$B"
gcc -O2 -o receiver receiver.c
for t in 50 100 300 1000; do       # sender variants with a different IS_BLAST_OVER timeout
    sed "s/#define BLAST_TIMEOUT_MS  300/#define BLAST_TIMEOUT_MS  $t/" "$ROOT/sender.c" > sender_$t.c
    gcc -O2 -o sender_$t sender_$t.c
done
ln -sf "$FILE" "$(basename "$FILE")"
F=$(basename "$FILE")

for M in 200 500 1000 2000 5000 10000; do
    cp sender_300 sender; ./run_experiments.sh $F 512 $M 5 0.10; mv results.csv "$OUT/M_$M.csv"
done
for RS in 256 512 1024; do
    cp sender_300 sender; ./run_experiments.sh $F $RS 1000 5 0.10; mv results.csv "$OUT/RS_$RS.csv"
done
for T in 50 100 300 1000; do
    cp sender_$T sender; ./run_experiments.sh $F 512 1000 5 0.10; mv results.csv "$OUT/T_$T.csv"
done
for T in 50 300; do
    cp sender_$T sender; ./run_experiments.sh $F 512 1000 5; mv results.csv "$OUT/SWEEP_$T.csv"
done
echo "done -> $OUT (now run: python3 experiments/analyze.py)"
