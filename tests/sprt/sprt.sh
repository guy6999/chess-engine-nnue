#!/usr/bin/env bash
# SPRT a candidate change against a base version with fastchess (run inside the results
# directory, which also holds fastchess's config.json autosave for -config file=... resume).
#
#   tests/sprt/sprt.sh <base-ref> <dev-ref | WORKTREE> [options]
#
#   base-ref / dev-ref  any git revision (branch, tag, sha); WORKTREE = the current
#                       working tree, uncommitted changes included
# Options (defaults in brackets):
#   --tc TC             time control [8+0.08]  (LTC confirmation: 40+0.4)
#   --concurrency N     parallel games [cores - 1]
#   --elo0 E --elo1 E   SPRT bounds in normalized Elo [0 5]
#   --alpha A --beta B  error rates [0.05 0.05]
#   --hash MB           [16]      --threads N  per engine [1]
#   --book FILE         EPD openings [tests/books/random8_10k.epd]
#   --max-games N       stop after N games if still undecided [100000]
#   --out DIR           results directory [sprt-results/<base>-vs-<dev>-<tc>]
#   --fastchess PATH    fastchess binary [$FASTCHESS, then PATH, then tests/sprt/fastchess]
#   --cmake-args "..."  extra CMake arguments for both builds (e.g. -DENGINE_ARCH=avx2)
#
# Exit status: 0 = H1 accepted (dev is better by ~elo1), 1 = H0 accepted,
#              2 = undecided at --max-games, 3 = setup error.
set -euo pipefail

usage() { sed -n '2,24p' "$0" | sed 's/^# \{0,1\}//'; exit 3; }
[ $# -ge 2 ] || usage

ROOT=$(git -C "$(dirname "$0")" rev-parse --show-toplevel)
BASE_REF=$1; DEV_REF=$2; shift 2
TC=8+0.08; ELO0=0; ELO1=5; ALPHA=0.05; BETA=0.05; HASH=16; THREADS=1
CORES=$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 2)
CONC=$(( CORES > 1 ? CORES - 1 : 1 ))
BOOK=$ROOT/tests/books/random8_10k.epd; MAX_GAMES=100000; OUT=""; FC="${FASTCHESS:-}"; CMAKE_ARGS=""
while [ $# -gt 0 ]; do
  case $1 in
    --tc) TC=$2; shift ;;
    --concurrency) CONC=$2; shift ;;
    --elo0) ELO0=$2; shift ;;
    --elo1) ELO1=$2; shift ;;
    --alpha) ALPHA=$2; shift ;;
    --beta) BETA=$2; shift ;;
    --hash) HASH=$2; shift ;;
    --threads) THREADS=$2; shift ;;
    --book) BOOK=$(realpath "$2"); shift ;;
    --max-games) MAX_GAMES=$2; shift ;;
    --out) OUT=$2; shift ;;
    --fastchess) FC=$2; shift ;;
    --cmake-args) CMAKE_ARGS=$2; shift ;;
    -h|--help) usage ;;
    *) echo "unknown option $1"; usage ;;
  esac
  shift
done

if [ -z "$FC" ]; then
  if command -v fastchess >/dev/null; then FC=$(command -v fastchess)
  elif [ -x "$ROOT/tests/sprt/fastchess" ]; then FC=$ROOT/tests/sprt/fastchess
  else echo "fastchess not found: run tests/sprt/get_fastchess.sh or pass --fastchess"; exit 3; fi
fi
[ -f "$BOOK" ] || { echo "opening book $BOOK not found"; exit 3; }

safe() { echo "$1" | tr '/: ' '___'; }
[ -n "$OUT" ] || OUT=$ROOT/sprt-results/$(safe "$BASE_REF")-vs-$(safe "$DEV_REF")-$(safe "$TC")
mkdir -p "$OUT"
OUT=$(realpath "$OUT")
LOG=$OUT/sprt.log

# ---- builds ------------------------------------------------------------------------
build() {  # <ref> <name>  -> prints binary path
  local ref=$1 name=$2 src
  if [ "$ref" = WORKTREE ]; then
    src=$ROOT
  else
    src=$OUT/src-$name
    rm -rf "$src"
    git -C "$ROOT" worktree prune
    git -C "$ROOT" worktree add --detach -f "$src" "$ref" >/dev/null 2>&1 \
      || { echo "cannot check out $ref" >&2; exit 3; }
  fi
  # shellcheck disable=SC2086
  cmake -S "$src" -B "$OUT/build-$name" -DCMAKE_BUILD_TYPE=Release $CMAKE_ARGS >"$OUT/build-$name.log" 2>&1
  cmake --build "$OUT/build-$name" -j"$CORES" >>"$OUT/build-$name.log" 2>&1 \
    || { echo "build of $ref failed, see $OUT/build-$name.log" >&2; exit 3; }
  cp "$OUT/build-$name/engine" "$OUT/engine-$name"
  if [ "$ref" != WORKTREE ]; then git -C "$ROOT" worktree remove --force "$src"; fi
  echo "$OUT/engine-$name"
}

signature() { "$1" bench 2>/dev/null | awk '/Nodes searched/ { print $4 }'; }

echo "building base ($BASE_REF) and dev ($DEV_REF) ..."
BASE_BIN=$(build "$BASE_REF" base)
DEV_BIN=$(build "$DEV_REF" dev)
BASE_SIG=$(signature "$BASE_BIN"); DEV_SIG=$(signature "$DEV_BIN")
echo "bench signatures: base $BASE_SIG, dev $DEV_SIG"
[ -n "$BASE_SIG" ] && [ -n "$DEV_SIG" ] || { echo "bench failed"; exit 3; }
[ "$BASE_SIG" != "$DEV_SIG" ] || echo "warning: identical bench signatures (non-functional change?)"

# ---- SPRT --------------------------------------------------------------------------
echo "SPRT [$ELO0, $ELO1] alpha=$ALPHA beta=$BETA  tc=$TC  concurrency=$CONC  book=$(basename "$BOOK")"
echo "log: $LOG"
(cd "$OUT" && "$FC" \
  -engine cmd="$DEV_BIN" name=dev \
  -engine cmd="$BASE_BIN" name=base \
  -each tc="$TC" option.Hash="$HASH" option.Threads="$THREADS" \
  -openings file="$BOOK" format=epd order=random \
  -games 2 -repeat -rounds $(( MAX_GAMES / 2 )) -concurrency "$CONC" -recover \
  -sprt elo0="$ELO0" elo1="$ELO1" alpha="$ALPHA" beta="$BETA" model=normalized \
  -ratinginterval 100 -pgnout file="$OUT/games.pgn" \
  > "$LOG" 2>&1) || true

# ---- verdict -----------------------------------------------------------------------
RESULT=$(grep -E "^(Elo|Games|LLR|Ptnml)" "$LOG" | tail -4)
TIMELOSS=$(grep -c "loses on time" "$LOG" || true)
if grep -q "H1 was accepted" "$LOG"; then VERDICT="H1 accepted (PASS)"; CODE=0
elif grep -q "H0 was accepted" "$LOG"; then VERDICT="H0 accepted (FAIL)"; CODE=1
else VERDICT="undecided"; CODE=2; fi
{
  echo "base $BASE_REF (bench $BASE_SIG) vs dev $DEV_REF (bench $DEV_SIG)"
  echo "tc $TC, SPRT [$ELO0, $ELO1], concurrency $CONC"
  echo "$RESULT"
  echo "time losses: $TIMELOSS"
  echo "verdict: $VERDICT"
} | tee "$OUT/summary.txt"
exit $CODE
