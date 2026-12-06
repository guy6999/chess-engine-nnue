#include "uci.h"

#include <algorithm>
#include <cstdio>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "board/movegen.h"
#include "board/perft.h"
#include "eval/eval.h"
#include "output.h"
#include "search/search.h"
#include "search/syzygy.h"
#include "nnue/nnue.h"

namespace eng {

namespace {

// clang-format off
const char* BenchFens[] = {
    "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1",
    "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 10",
    "8/2p5/3p4/KP5r/1R3p1k/8/4P1P1/8 w - - 0 11",
    "4rrk1/pp1n3p/3q2pQ/2p1pb2/2PP4/2P3N1/P2B2PP/4RRK1 b - - 7 19",
    "rq3rk1/ppp2ppp/1bnpb3/3N2B1/3NP3/7P/PPPQ1PP1/2KR3R w - - 7 14",
    "r1bq1r1k/1pp1n1pp/1p1p4/4p2Q/4Pp2/1BNP4/PPP2PPP/3R1RK1 w - - 2 14",
    "r3r1k1/2p2ppp/p1p1bn2/8/1q2P3/2NPQN2/PPP3PP/R4RK1 b - - 2 15",
    "r1bbk1nr/pp3p1p/2n5/1N4p1/2Np1B2/8/PPP2PPP/2KR1B1R w kq - 0 13",
    "r1bq1rk1/ppp1nppp/4n3/3p3Q/3P4/1BP1B3/PP1N2PP/R4RK1 w - - 1 16",
    "4r1k1/r1q2ppp/ppp2n2/4P3/5Rb1/1N1BQ3/PPP3PP/R5K1 w - - 1 17",
    "2rqkb1r/ppp2p2/2npb1p1/1N1Nn2p/2P1PP2/8/PP2B1PP/R1BQK2R b KQ - 0 11",
    "r1bq1r1k/b1p1npp1/p2p3p/1p6/3PP3/1B2NN2/PP3PPP/R2Q1RK1 w - - 1 16",
    "3r1rk1/p5pp/bpp1pp2/8/q1PP1P2/b3P3/P2NQRPP/1R2B1K1 b - - 6 22",
    "r1q2rk1/2p1bppp/2Pp4/p6b/Q1PNp3/4B3/PP1R1PPP/2K4R w - - 2 18",
    "4k2r/1pb2ppp/1p2p3/1R1p4/3P4/2r1PN2/P4PPP/1R4K1 b - - 3 22",
    "3q2k1/pb3p1p/4pbp1/2r5/PpN2N2/1P2P2P/5PP1/Q2R2K1 b - - 4 26",
    "6k1/6p1/6Pp/ppp5/3pn2P/1P3K2/1PP2P2/3N4 b - - 0 1",
    "3b4/5kp1/1p1p1p1p/pP1PpP1P/P1P1P3/3KN3/8/8 w - - 0 1",
    "2K5/p7/7P/5pR1/8/5k2/r7/8 w - - 0 1",
    "8/6pk/1p6/8/PP3p1p/5P2/4KP1q/3Q4 w - - 0 1",
    "7k/3p2pp/4q3/8/4Q3/5Kp1/P6b/8 w - - 0 1",
    "8/2p5/8/2kPKp1p/2p4P/2P5/3P4/8 w - - 0 1",
    "8/1p3pp1/7p/5P1P/2k3P1/8/2K2P2/8 w - - 0 1",
    "8/pp2r1k1/2p1p3/3pP2p/1P1P1P1P/P5KR/8/8 w - - 0 1",
    "8/3p4/p1bk3p/Pp6/1Kp1PpPp/2P2P1P/2P5/5B2 b - - 0 1",
};
// clang-format on

bool parse_num(const std::string& s, long long& out) {
    if (s.empty()) return false;
    long long   v = 0;
    std::size_t i = 0;
    bool        neg = s[0] == '-';
    if (neg) i = 1;
    if (i >= s.size()) return false;
    for (; i < s.size(); ++i) {
        if (s[i] < '0' || s[i] > '9') return false;
        v = v * 10 + (s[i] - '0');
        if (v > (1LL << 50)) break;
    }
    out = neg ? -v : v;
    return true;
}

std::string lower(std::string s) {
    for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

class UciHandler {
public:
    UciHandler() { pos_.set(StartFEN); }

    int loop() {
        std::string line;
        while (std::getline(std::cin, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (!handle(line)) return 0;
        }
        // EOF: behave like quit.
        engine_.stop();
        engine_.wait();
        return 0;
    }

private:
    bool handle(const std::string& line) {
        std::istringstream is(line);
        std::string        cmd;
        if (!(is >> cmd)) return true;

        if (cmd == "uci") cmd_uci();
        else if (cmd == "isready") io::println("readyok");
        else if (cmd == "setoption") cmd_setoption(is);
        else if (cmd == "ucinewgame") {
            stop_and_wait();
            engine_.new_game();
        } else if (cmd == "position") cmd_position(is);
        else if (cmd == "go") cmd_go(is);
        else if (cmd == "stop") engine_.stop();
        else if (cmd == "ponderhit") engine_.ponderhit();
        else if (cmd == "quit") {
            stop_and_wait();
            return false;
        } else if (cmd == "d") {
            io::println(pos_.fen());
        } else if (cmd == "eval") {
            const int v = nnue::is_loaded() ? nnue::evaluate_full(pos_) : eval::evaluate(pos_);
            io::println("info string " + std::string(nnue::is_loaded() ? "NNUE" : "classical") + " eval "
                        + std::to_string(v) + " cp (side to move), net: " + nnue::description());
        } else if (cmd == "bench") {
            stop_and_wait();
            std::string a, b, c;
            is >> a >> b >> c;
            long long d = 13, t = 1, h = 16;
            parse_num(a, d), parse_num(b, t), parse_num(c, h);
            run_bench(int(d), int(t), int(h));
        } else if (cmd == "debug" || cmd == "register") {
            // accepted, no-op
        } else
            io::println("info string unknown command: " + line);
        return true;
    }

    void stop_and_wait() {
        engine_.stop();
        engine_.wait();
    }

    void cmd_uci() {
        io::println(std::string("id name ") + ENGINE_NAME + " " + ENGINE_VERSION);
        io::println(std::string("id author ") + ENGINE_AUTHOR);
        io::println("option name Hash type spin default 64 min 1 max 65536");
        io::println("option name Threads type spin default 1 min 1 max 256");
        io::println("option name Move Overhead type spin default 10 min 0 max 5000");
        io::println("option name Ponder type check default false");
        io::println("option name SyzygyPath type string default <empty>");
        io::println("option name EvalFile type string default <embedded.nnue>");
        io::println("option name UCI_ShowWDL type check default true");
        io::println("option name UCI_Chess960 type check default false");
        io::println("option name Clear Hash type button");
        io::println("uciok");
    }

    void cmd_setoption(std::istringstream& is) {
        std::string tok, name, value;
        bool        inValue = false;
        is >> tok;  // "name"
        while (is >> tok) {
            if (!inValue && tok == "value") {
                inValue = true;
                continue;
            }
            std::string& dst = inValue ? value : name;
            if (!dst.empty()) dst += ' ';
            dst += tok;
        }
        const std::string key = lower(name);
        if (engine_.searching() && key != "ponder" && key != "uci_showwdl") {
            io::println("info string option '" + name + "' ignored while searching");
            return;
        }
        long long v = 0;
        if (key == "hash" && parse_num(value, v)) engine_.set_hash(std::size_t(std::clamp<long long>(v, 1, 65536)));
        else if (key == "threads" && parse_num(value, v)) engine_.set_threads(int(std::clamp<long long>(v, 1, 256)));
        else if (key == "move overhead" && parse_num(value, v))
            engine_.set_move_overhead(int(std::clamp<long long>(v, 0, 5000)));
        else if (key == "uci_showwdl") engine_.set_show_wdl(lower(value) == "true");
        else if (key == "uci_chess960") chess960_ = lower(value) == "true";
        else if (key == "clear hash") engine_.new_game();
        else if (key == "ponder") { /* GUI-side flag */ }
        else if (key == "syzygypath") {
            syzygyPath_ = value;
            if (!tb::available()) io::println("info string Syzygy support not compiled in (build with -DENGINE_WITH_SYZYGY=ON)");
            else if (engine_.set_syzygy_path(value)) io::println("info string Syzygy tablebases loaded, up to " + std::to_string(tb::largest()) + " pieces");
            else if (!value.empty() && value != "<empty>") io::println("info string no Syzygy tablebases found in " + value);
        }
        else if (key == "evalfile") {
            evalFile_ = value;
            std::string err;
            const bool  ok = (value.empty() || value == "<embedded.nnue>") ? nnue::load_embedded()
                                                                            : nnue::load_from_file(value, &err);
            io::println("info string " + (ok ? "NNUE loaded: " + nnue::description()
                                             : "NNUE load failed (" + (err.empty() ? std::string("no embedded net") : err)
                                                   + "), using " + nnue::description()));
        }
        else io::println("info string unknown option: " + name);
    }

    void cmd_position(std::istringstream& is) {
        std::string tok, fen;
        is >> tok;
        if (tok == "startpos") {
            fen = StartFEN;
            is >> tok;  // maybe "moves"
        } else if (tok == "fen") {
            while (is >> tok && tok != "moves") fen += (fen.empty() ? "" : " ") + tok;
        } else
            return;

        Position p;
        if (!p.set(fen, chess960_)) {
            io::println("info string invalid fen: " + fen);
            return;
        }
        if (tok == "moves")
            while (is >> tok) {
                const Move m = p.parse_uci_move(tok);
                if (!m) {
                    io::println("info string illegal move: " + tok);
                    break;
                }
                p.do_move(m);
                p.compact_history();
            }
        pos_ = p;
    }

    void cmd_go(std::istringstream& is) {
        Limits      lim;
        std::string tok;
        long long   v = 0;
        auto        next_num = [&](long long& out) {
            std::string s;
            return (is >> s) && parse_num(s, out);
        };
        while (is >> tok) {
            if (tok == "wtime" && next_num(v)) lim.time[WHITE] = v;
            else if (tok == "btime" && next_num(v)) lim.time[BLACK] = v;
            else if (tok == "winc" && next_num(v)) lim.inc[WHITE] = v;
            else if (tok == "binc" && next_num(v)) lim.inc[BLACK] = v;
            else if (tok == "movestogo" && next_num(v)) lim.movestogo = int(v);
            else if (tok == "depth" && next_num(v)) lim.depth = int(std::clamp<long long>(v, 1, MAX_PLY - 1));
            else if (tok == "nodes" && next_num(v)) lim.nodes = std::uint64_t(std::max(1LL, v));
            else if (tok == "mate" && next_num(v)) lim.mate = int(v);
            else if (tok == "movetime" && next_num(v)) lim.movetime = std::max(1LL, v);
            else if (tok == "infinite") lim.infinite = true;
            else if (tok == "ponder") lim.ponder = true;
            else if (tok == "perft" && next_num(v)) lim.perft = int(v);
            else if (tok == "searchmoves") {
                std::string mv;
                while (is >> mv) {
                    const Move m = pos_.parse_uci_move(mv);
                    if (m && lim.searchmovesCount < MAX_MOVES) lim.searchmoves[lim.searchmovesCount++] = m;
                }
            }
        }
        if (lim.perft) {
            stop_and_wait();
            Position p = pos_;
            perft_divide(p, lim.perft);
            return;
        }
        engine_.go(pos_, lim);
    }

    Engine      engine_;
    Position    pos_;
    bool        chess960_ = false;
    std::string syzygyPath_, evalFile_;
};

}  // namespace

int uci_loop() {
    UciHandler h;
    return h.loop();
}

int run_bench(int depth, int threads, int hashMb) {
    Engine engine;
    engine.set_silent(true);
    engine.set_threads(threads);
    engine.set_hash(std::size_t(hashMb));

    std::uint64_t total = 0;
    const TimePoint t0  = now_ms();
    int             idx = 0;
    for (const char* fen : BenchFens) {
        ++idx;
        Position pos;
        if (!pos.set(fen)) {
            std::fprintf(stderr, "bench: bad fen %s\n", fen);
            return 1;
        }
        engine.new_game();  // determinism: every position starts from a clean TT/history
        Limits lim;
        lim.depth = depth;
        engine.go(pos, lim);
        engine.wait();
        const std::uint64_t n = engine.nodes_searched();
        total += n;
        std::fprintf(stderr, "Position %2d/%zu: %-6s %10llu nodes\n", idx, std::size(BenchFens),
                     pos.move_to_uci(engine.last_best_move()).c_str(), (unsigned long long)n);
    }
    const TimePoint elapsed = std::max<TimePoint>(1, now_ms() - t0);
    std::printf("===========================\nTotal time (ms) : %lld\nNodes searched  : %llu\nNodes/second    : %llu\n",
                (long long)elapsed, (unsigned long long)total, (unsigned long long)(total * 1000 / elapsed));
    std::fflush(stdout);
    return 0;
}

}  // namespace eng
