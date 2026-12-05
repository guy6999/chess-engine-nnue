#!/usr/bin/env bash
# Scripted UCI compliance tests. Usage: tests/uci_test.sh path/to/engine
set -u
ENGINE=${1:-./build/engine}
PASS=0
FAIL=0

ok()   { echo "  ok   $1"; PASS=$((PASS + 1)); }
bad()  { echo "  FAIL $1"; FAIL=$((FAIL + 1)); }
now_ms() { echo $(( $(date +%s%N) / 1000000 )); }

start_engine() {
    coproc ENG { "$ENGINE" 2>&1; }
}
send() { echo "$1" >&"${ENG[1]}"; }
# expect <regex> <timeout_s> : read lines until one matches; sets LAST and SEEN (all lines)
expect() {
    local re=$1 to=${2:-10} line
    SEEN=""
    while IFS= read -r -t "$to" line <&"${ENG[0]}"; do
        SEEN+="$line"$'\n'
        if [[ $line =~ $re ]]; then LAST=$line; return 0; fi
    done
    LAST=""
    return 1
}
stop_engine() {
    send "quit"
    local pid=$ENG_PID
    wait "$pid" 2>/dev/null
    RC=$?
}

echo "== handshake"
start_engine
send "uci"
if expect '^uciok$' 5; then ok "uciok"; else bad "uciok"; fi
for opt in "Hash type spin default 64 min 1 max 65536" "Threads type spin default 1 min 1 max 256" \
           "Move Overhead type spin default 10 min 0 max 5000" "SyzygyPath type string" \
           "EvalFile type string default <embedded.nnue>" "UCI_ShowWDL type check default true"; do
    if grep -q "option name $opt" <<<"$SEEN"; then ok "option: ${opt%% type*}"; else bad "option: $opt"; fi
done
grep -q '^id name ' <<<"$SEEN" && ok "id name" || bad "id name"
grep -q '^id author ' <<<"$SEEN" && ok "id author" || bad "id author"
send "isready"
expect '^readyok$' 5 && ok "readyok" || bad "readyok"

echo "== setoption / ucinewgame"
send "setoption name Hash value 32"
send "setoption name Threads value 2"
send "setoption name Move Overhead value 20"
send "ucinewgame"
send "isready"
expect '^readyok$' 10 && ok "readyok after options" || bad "readyok after options"
grep -q 'unknown' <<<"$SEEN" && bad "options accepted silently" || ok "options accepted silently"

echo "== go depth"
send "position startpos moves e2e4 e7e5 g1f3"
send "go depth 6"
if expect '^bestmove ' 30; then ok "bestmove after go depth"; else bad "bestmove after go depth"; fi
grep -qE '^info depth 6 seldepth [0-9]+ multipv 1 score (cp|mate) -?[0-9]+ wdl [0-9]+ [0-9]+ [0-9]+ nodes [0-9]+ nps [0-9]+ hashfull [0-9]+ tbhits [0-9]+ time [0-9]+ pv ' <<<"$SEEN" \
    && ok "info line format" || bad "info line format"

echo "== go infinite / isready mid-search / stop latency"
send "position startpos"
send "go infinite"
sleep 0.5
send "isready"
expect '^readyok$' 2 && ok "readyok during search" || bad "readyok during search"
grep -q '^bestmove' <<<"$SEEN" && bad "no bestmove before stop (infinite)" || ok "no bestmove before stop (infinite)"
sleep 0.3
t0=$(now_ms); send "stop"
if expect '^bestmove ' 5; then
    dt=$(( $(now_ms) - t0 ))
    ok "bestmove after stop"
    if (( dt <= 20 )); then ok "stop latency ${dt}ms (includes shell pipe overhead)"; else bad "stop latency ${dt}ms"; fi
else bad "bestmove after stop"; fi

echo "== go movetime"
send "setoption name Threads value 1"
send "position startpos"
t0=$(now_ms); send "go movetime 300"
if expect '^bestmove ' 5; then
    dt=$(( $(now_ms) - t0 ))
    (( dt >= 250 && dt <= 450 )) && ok "movetime 300 -> ${dt}ms" || bad "movetime 300 -> ${dt}ms"
else bad "movetime"; fi

echo "== go wtime/btime"
send "position startpos moves d2d4"
t0=$(now_ms); send "go wtime 2000 btime 2000 winc 0 binc 0"
if expect '^bestmove ' 5; then
    dt=$(( $(now_ms) - t0 )); (( dt < 1000 )) && ok "time management ${dt}ms of 2000ms" || bad "time management ${dt}ms"
else bad "wtime/btime"; fi
send "go wtime 50 btime 50 movestogo 1"
expect '^bestmove ' 2 && ok "tiny clock does not flag" || bad "tiny clock"

echo "== nodes / searchmoves / mate"
send "position startpos"
send "go nodes 20000"
expect '^bestmove ' 10 && ok "go nodes" || bad "go nodes"
send "go depth 5 searchmoves a2a3 h2h4"
expect '^bestmove (a2a3|h2h4)' 10 && ok "searchmoves respected ($LAST)" || bad "searchmoves ($LAST)"
send "position fen r1bqkb1r/pppp1ppp/2n2n2/4p2Q/2B1P3/8/PPPP1PPP/RNB1K1NR w KQkq - 4 4"
send "go mate 1"
if expect '^bestmove ' 10; then
    [[ $LAST == "bestmove h5f7"* ]] && ok "mate in 1 found (h5f7)" || bad "mate in 1: $LAST"
    grep -q 'score mate 1 ' <<<"$SEEN" && ok "score mate 1 reported" || bad "score mate 1"
else bad "go mate"; fi

echo "== terminal positions"
send "position fen 7k/5Q2/6K1/8/8/8/8/8 b - - 0 1"
send "go depth 3"
expect '^bestmove ' 5 && [[ $LAST == "bestmove 0000" ]] && ok "stalemate -> bestmove 0000" || bad "stalemate: $LAST"
send "position fen 7k/6Q1/6K1/8/8/8/8/8 b - - 0 1"
send "go depth 3"
expect '^bestmove ' 5 && grep -q 'score mate 0' <<<"$SEEN" && ok "checkmated -> mate 0" || bad "mated: $LAST"

echo "== ponder"
send "position startpos moves e2e4"
send "go ponder wtime 1000 btime 1000"
sleep 0.8
send "isready"
expect '^readyok$' 2 && ! grep -q '^bestmove' <<<"$SEEN" && ok "no bestmove while pondering" || bad "ponder held bestmove"
send "ponderhit"
expect '^bestmove ' 3 && ok "bestmove after ponderhit" || bad "ponderhit"
send "go ponder wtime 1000 btime 1000"
sleep 0.2
send "stop"
expect '^bestmove ' 3 && ok "ponder + stop" || bad "ponder + stop"

echo "== Chess960"
send "setoption name UCI_Chess960 value true"
send "position fen r3k2r/8/8/8/8/8/8/1R2K1R1 w GBha - 0 1 moves e1g1 e8a8"
send "d"
expect "^2kr" 3 && [[ $LAST == "2kr3r/8/8/8/8/8/8/1R3RK1 w - - 2 2" ]] && ok "960 castling as king-takes-rook: $LAST" || bad "960 castling: $LAST"
send "position fen 1r2k1r1/8/8/8/8/8/8/1R2K1R1 w GBgb - 0 1 moves e1g1"
expect 'illegal move' 3 && ok "960 castle into attacked square rejected" || bad "960 illegal castle accepted"
send "setoption name UCI_Chess960 value false"
send "position startpos moves e2e4 e7e5 g1f3 b8c6 f1c4 g8f6 e1g1"
send "d"
expect 'RNBQ1RK1' 3 && ok "standard castling e1g1" || bad "standard castling: $LAST"

echo "== illegal input robustness"
send "position startpos moves e2e5"
send "go depth 2"
expect '^bestmove ' 5 && ok "illegal move ignored, still searches" || bad "illegal move handling"
send "position fen garbage"
send "foo bar"
send "isready"
expect '^readyok$' 3 && ok "survives garbage" || bad "garbage"

echo "== quit during search"
send "go infinite"
sleep 0.2
t0=$(now_ms)
stop_engine
dt=$(( $(now_ms) - t0 ))
[[ $RC -eq 0 ]] && ok "quit exit code 0 (${dt}ms)" || bad "quit exit code $RC"

echo
echo "UCI tests: $PASS passed, $FAIL failed"
[[ $FAIL -eq 0 ]]
