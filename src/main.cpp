// Entry point: UCI loop by default, plus CLI subcommands.

#include <algorithm>
#include <cstdint>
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
namespace eng {
int run_datagen(int threads, int games, const char* path, std::uint64_t nodes);
int run_genbook(int count, const char* path, int plies, int maxcp, int threads);
int run_data_stats(const char* path, int show);
int run_train(int argc, char** argv);
int run_lichess_ingest(int argc, char** argv);
int run_lichess_bot(int argc, char** argv);
}
namespace eng::match {
int run_cli(int argc, char** argv);
}
namespace eng::studio {
int run(int argc, char** argv);
}
namespace eng::proc {
void set_self_path(const char* argv0);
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
        "  engine datagen <threads> <games> <out.bin> [nodes] [net.nnue]   self-play data\n"
        "  engine genbook <count> <out.epd> [plies 8] [maxcp 100] [threads 4]   balanced opening book\n"
        "  engine data-stats <file.bin> [n] statistics (+ first n records as FEN)\n"
        "  engine train <data.bin> <out.nnue> [--epochs N --lr F --wd F --wdl F --batch N\n"
        "               --buckets 1|4|16 --no-factoriser --threads N --max-positions N]\n"
        "  engine lichess-ingest <in.jsonl[.zst]|URL|-> <out.bin> [--min-depth N --max N]\n"
        "  engine lichess-bot [token]       play on lichess (BOT account; or LICHESS_TOKEN env)\n"
        "  engine match [--a net] [--b net] [--games N] [--tc 8+0.08]   match two nets with an SPRT\n"
        "  engine studio [--port 8080] [--dir runs]   web dashboard that runs the training loop\n"
        "  engine                           UCI mode\n");
}

}  // namespace

int main(int argc, char** argv) {
    init_bitboards();
    Zobrist::init();
    eval::init();
    init_search();
    nnue::load_embedded();  // falls back to the classical evaluation if no net was embedded
    proc::set_self_path(argv[0]);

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
    if (!std::strcmp(argv[1], "data-stats") && argc >= 3) return run_data_stats(argv[2], argc >= 4 ? to_int(argv[3], 0) : 0);
    if (!std::strcmp(argv[1], "lichess-ingest")) return run_lichess_ingest(argc - 2, argv + 2);
    if (!std::strcmp(argv[1], "lichess-bot")) return run_lichess_bot(argc - 2, argv + 2);
    if (!std::strcmp(argv[1], "genbook") && argc >= 4)
        return run_genbook(std::max(1, to_int(argv[2], 1000)), argv[3], argc >= 5 ? to_int(argv[4], 8) : 8,
                           argc >= 6 ? to_int(argv[5], 100) : 100, argc >= 7 ? std::max(1, to_int(argv[6], 1)) : 4);
    if (!std::strcmp(argv[1], "train")) return run_train(argc - 2, argv + 2);
    if (!std::strcmp(argv[1], "match")) return match::run_cli(argc - 2, argv + 2);
    if (!std::strcmp(argv[1], "studio")) return studio::run(argc - 2, argv + 2);
    if (!std::strcmp(argv[1], "datagen")) {
        if (argc < 5) {
            usage();
            return 1;
        }
        if (argc >= 7) {
            std::string err;
            if (!nnue::load_from_file(argv[6], &err)) {
                std::printf("datagen: %s\n", err.c_str());
                return 1;
            }
        }
        return run_datagen(std::max(1, to_int(argv[2], 1)), to_int(argv[3], 100), argv[4],
                           argc >= 6 ? std::uint64_t(to_int(argv[5], 5000)) : 5000);
    }

    usage();
    return 1;
}
