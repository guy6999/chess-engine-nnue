// Entry point: UCI loop by default, plus CLI subcommands.

#include <cstdio>
#include <cstring>
#include <string>

#include "board/bitboard.h"
#include "board/perft.h"
#include "board/position.h"
#include "board/zobrist.h"
#include "eval/eval.h"
#include "nnue/nnue.h"
#include "search/search.h"
#include "uci/uci.h"

namespace eng::nnue {
int run_selftest();
}

using namespace eng;

namespace {

int to_int(const char* s, int def) {
    if (!s || !*s) return def;
    int v = 0;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9') return def;
        v = v * 10 + (*s - '0');
    }
    return v;
}

void usage() {
    std::printf(
        "usage:\n"
        "  engine perft <depth> [fen]       perft divide from startpos or FEN\n"
        "  engine perft-suite [maxdepth]    reference perft suite (+ hash/partition validation)\n"
        "  engine bench [depth] [threads] [hashMB]   deterministic search bench (default 13 1 16)\n"
        "  engine                           UCI mode\n");
}

}  // namespace

int main(int argc, char** argv) {
    init_bitboards();
    Zobrist::init();
    eval::init();
    init_search();
    nnue::load_embedded();  // falls back to the classical evaluation if no net was embedded

    if (argc < 2) return uci_loop();

    if (argc >= 2 && !std::strcmp(argv[1], "perft")) {
        const int   depth = argc >= 3 ? to_int(argv[2], 5) : 5;
        std::string fen   = StartFEN;
        if (argc >= 4) {
            fen.clear();
            for (int i = 3; i < argc; ++i) fen += std::string(argv[i]) + (i + 1 < argc ? " " : "");
        }
        Position pos;
        if (!pos.set(fen)) {
            std::printf("invalid FEN: %s\n", fen.c_str());
            return 1;
        }
        perft_divide(pos, depth);
        return 0;
    }
    if (argc >= 2 && !std::strcmp(argv[1], "perft-suite")) {
        const int cap = argc >= 3 ? to_int(argv[2], 7) : 6;
        return perft_suite(cap, true) ? 1 : 0;
    }

    if (!std::strcmp(argv[1], "bench")) {
        const int depth   = argc >= 3 ? to_int(argv[2], 13) : 13;
        const int threads = argc >= 4 ? to_int(argv[3], 1) : 1;
        const int hash    = argc >= 5 ? to_int(argv[4], 16) : 16;
        return run_bench(depth, threads, hash);
    }
    if (!std::strcmp(argv[1], "uci")) return uci_loop();
    if (!std::strcmp(argv[1], "nnue-test")) return nnue::run_selftest() ? 1 : 0;

    usage();
    return 1;
}
