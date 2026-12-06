#!/bin/bash
# End-to-end training pipeline smoke test: datagen -> data-stats -> train -> load the net.
set -u
ENGINE=${1:?usage: pipeline_test.sh <engine>}
DIR=$(mktemp -d)
trap 'rm -rf "$DIR"' EXIT
fail() { echo "FAIL: $*"; exit 1; }

"$ENGINE" datagen 2 60 "$DIR/d.bin" 1000 > "$DIR/dg.log" || fail "datagen"
N=$(( $(stat -c %s "$DIR/d.bin") / 32 ))
[ "$N" -ge 1000 ] || fail "datagen produced only $N records"
"$ENGINE" data-stats "$DIR/d.bin" | grep -q "invalid 0" || fail "data-stats found invalid records"

"$ENGINE" train "$DIR/d.bin" "$DIR/t.nnue" --epochs 2 --buckets 4 --batch 512 --threads 2 > "$DIR/train.log" 2>&1 \
  || { cat "$DIR/train.log"; fail "train"; }
tr '\r' '\n' < "$DIR/train.log" | grep -q "^epoch 2 .*saved" || fail "no epoch 2 export"
QE=$(tr '\r' '\n' < "$DIR/train.log" | grep "^epoch 2" | sed 's/.*quantisation error \([0-9.]*\).*/\1/')
awk -v q="$QE" 'BEGIN { exit !(q >= 0 && q < 25) }' || fail "quantisation error $QE cp"

OUT=$(printf 'setoption name EvalFile value %s\nposition startpos\neval\nquit\n' "$DIR/t.nnue" | "$ENGINE")
echo "$OUT" | grep -q "NNUE eval" || { echo "$OUT"; fail "engine did not load the trained net"; }
echo "pipeline OK: $N records, quantisation error $QE cp"
