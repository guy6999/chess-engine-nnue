#!/usr/bin/env bash
# Engine-vs-engine smoke games under a real clock (stand-in until fastchess is available).
# Checks: no illegal moves, no time losses, no crashes, games terminate.
# Usage: tests/selfplay_smoke.sh ENGINE_A [ENGINE_B] [games] [base_ms] [inc_ms]
set -u
A=${1:-./build/engine}; B=${2:-$A}; GAMES=${3:-4}; BASE=${4:-4000}; INC=${5:-50}
now_ms() { echo $(( $(date +%s%N) / 1000000 )); }
declare -A RES=([1-0]=0 [0-1]=0 [1/2-1/2]=0)
FAILS=0

OPENINGS=("e2e4 e7e5" "d2d4 d7d5" "c2c4 e7e5" "e2e4 c7c5" "d2d4 g8f6 c2c4 e7e6" "g1f3 d7d5" "e2e4 e7e6" "e2e4 c7c6")

for ((g = 0; g < GAMES; g++)); do
    coproc E0 { "$A"; }; IN0=${E0[1]}; OUT0=${E0[0]}; P0=$E0_PID
    coproc E1 { "$B"; }; IN1=${E1[1]}; OUT1=${E1[0]}; P1=$E1_PID
    for i in 0 1; do
        eval "echo uci >&\$IN$i; echo ucinewgame >&\$IN$i; echo isready >&\$IN$i"
        while IFS= read -r -t 5 l <&"$(eval echo \$OUT$i)"; do [[ $l == readyok ]] && break; done
    done
    moves=${OPENINGS[$((g / 2 % ${#OPENINGS[@]}))]}
    white=$((g % 2))   # which engine plays white
    t=(BASE BASE); t[0]=$BASE; t[1]=$BASE   # t[0]=white clock, t[1]=black clock
    ply=$(wc -w <<<"$moves"); result=""
    while [[ -z $result ]]; do
        side=$((ply % 2)); eng=$(( side == 0 ? white : 1 - white ))
        in=$(eval echo \$IN$eng); out=$(eval echo \$OUT$eng)
        echo "position startpos moves $moves" >&"$in"
        t0=$(now_ms)
        echo "go wtime ${t[0]} btime ${t[1]} winc $INC binc $INC" >&"$in"
        bm=""; score=""
        while IFS= read -r -t 30 l <&"$out"; do
            [[ $l == *"illegal move"* ]] && { echo "ILLEGAL: $l"; FAILS=$((FAILS+1)); }
            [[ $l =~ score\ (cp|mate)\ (-?[0-9]+) ]] && score="${BASH_REMATCH[1]} ${BASH_REMATCH[2]}"
            [[ $l == bestmove* ]] && { bm=$(awk '{print $2}' <<<"$l"); break; }
        done
        dt=$(( $(now_ms) - t0 ))
        t[$side]=$(( t[side] - dt + INC ))
        if [[ -z $bm ]]; then echo "game $g: engine $eng crashed/hung"; FAILS=$((FAILS+1)); result="*"; break; fi
        if (( t[side] < 0 )); then echo "game $g: TIME LOSS side=$side (${t[side]}ms)"; FAILS=$((FAILS+1)); result=$([[ $side == 0 ]] && echo 0-1 || echo 1-0); break; fi
        if [[ $bm == 0000 ]]; then
            # no legal moves: mate or stalemate
            if [[ $score == "mate 0" ]]; then result=$([[ $side == 0 ]] && echo 0-1 || echo 1-0); else result="1/2-1/2"; fi
            break
        fi
        moves="$moves $bm"; ply=$((ply + 1))
        # adjudication: decisive mate scores or long games
        if [[ $score == mate* ]] && (( ${score#mate } > 0 && ${score#mate } <= 2 )); then :; fi
        (( ply >= 240 )) && result="1/2-1/2"
    done
    echo quit >&"$IN0"; echo quit >&"$IN1"; wait $P0 $P1 2>/dev/null
    [[ $result != "*" ]] && RES[$result]=$(( ${RES[$result]:-0} + 1 ))
    echo "game $((g+1)): $result after $ply plies (white=engine$white, clocks left w=${t[0]} b=${t[1]})"
done
echo "results: +${RES[1-0]} =${RES[1/2-1/2]} -${RES[0-1]} (white-relative), failures: $FAILS"
[[ $FAILS -eq 0 ]]
