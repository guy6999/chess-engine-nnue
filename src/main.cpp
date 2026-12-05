// Entry point: CLI subcommands. The UCI loop is added in Phase 2.

#include <cstdio>
#include <cstring>
#include <string>

#include "board/bitboard.h"
#include "board/perft.h"
#include "board/position.h"
#include "board/zobrist.h"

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
        "  engine perft-suite [maxdepth]    reference perft suite (+ hash/partition validation)\n");
}

}  // namespace

int main(int argc, char** argv) {
    init_bitboards();
    Zobrist::init();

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

    usage();
    return argc >= 2 ? 1 : 0;
}
