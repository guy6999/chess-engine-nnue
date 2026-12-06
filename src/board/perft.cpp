#include "perft.h"

#include <chrono>
#include <cstdio>
#include <vector>

#include "movegen.h"

namespace eng {

namespace {

using Clock = std::chrono::steady_clock;

double seconds_since(Clock::time_point t0) {
    return std::chrono::duration<double>(Clock::now() - t0).count();
}

// Slow perft that also cross-checks: incremental hashes vs recomputed,
// NOISY ∪ QUIET == ALL (disjoint), and make/unmake restoring the key.
bool g_validationFailed = false;

std::uint64_t perft_validate(Position& pos, int depth) {
    if (!pos.is_consistent()) g_validationFailed = true;
    Move all[MAX_MOVES], noisy[MAX_MOVES], quiet[MAX_MOVES];
    const auto nAll   = generate<GEN_ALL>(pos, all) - all;
    const auto nNoisy = generate<GEN_NOISY>(pos, noisy) - noisy;
    const auto nQuiet = generate<GEN_QUIET>(pos, quiet) - quiet;
    if (nAll != nNoisy + nQuiet) g_validationFailed = true;
    for (int i = 0; i < nNoisy; ++i) {
        bool found = false;
        for (int j = 0; j < nAll && !found; ++j) found = all[j] == noisy[i];
        for (int j = 0; j < nQuiet; ++j)
            if (quiet[j] == noisy[i]) g_validationFailed = true;
        if (!found) g_validationFailed = true;
    }
    if (depth == 0) return 1;
    std::uint64_t n   = 0;
    const Key     key = pos.key();
    for (int i = 0; i < nAll; ++i) {
        pos.do_move(all[i]);
        n += perft_validate(pos, depth - 1);
        pos.undo_move(all[i]);
        if (pos.key() != key) g_validationFailed = true;
    }
    return n;
}

// Exhaustive: every 16-bit encoding must agree with the legal move list.
bool check_is_legal_exhaustive(const Position& pos) {
    MoveList<GEN_ALL> list(pos);
    for (unsigned raw = 0; raw < 65536; ++raw) {
        const Move m(static_cast<std::uint16_t>(raw));
        if (pos.is_legal(m) != list.contains(m)) {
            std::printf("is_legal mismatch: %s move %s raw=%u (gen=%d)\n", pos.fen().c_str(),
                        pos.move_to_uci(m).c_str(), raw, int(list.contains(m)));
            return false;
        }
    }
    return true;
}

bool validate_is_legal(Position& pos, int depth) {
    bool ok = check_is_legal_exhaustive(pos);
    if (depth > 0)
        for (Move m : MoveList<GEN_ALL>(pos)) {
            pos.do_move(m);
            ok &= validate_is_legal(pos, depth - 1);
            pos.undo_move(m);
        }
    return ok;
}

struct PerftCase {
    const char*   fen;
    bool          chess960;
    std::uint64_t counts[7];  // counts[d-1] for depth d; 0 = unknown/skip
};

// clang-format off
const PerftCase Suite[] = {
    // Standard CPW positions
    {"rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1", false, {20, 400, 8902, 197281, 4865609, 119060324, 0}},
    {"r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1", false, {48, 2039, 97862, 4085603, 193690690, 0, 0}},
    {"8/2p5/3p4/KP5r/1R3p1k/8/4P1P1/8 w - - 0 1", false, {14, 191, 2812, 43238, 674624, 11030083, 178633661}},
    {"r3k2r/Pppp1ppp/1b3nbN/nP6/BBP1P3/q4N2/Pp1P2PP/R2Q1RK1 w kq - 0 1", false, {6, 264, 9467, 422333, 15833292, 706045033, 0}},
    {"r2q1rk1/pP1p2pp/Q4n2/bbp1p3/Np6/1B3NBn/pPPP1PPP/R3K2R b KQ - 0 1", false, {6, 264, 9467, 422333, 15833292, 706045033, 0}},
    {"rnbq1k1r/pp1Pbppp/2p5/8/2B5/8/PPP1NnPP/RNBQK2R w KQ - 1 8", false, {44, 1486, 62379, 2103487, 89941194, 0, 0}},
    {"r4rk1/1pp1qppp/p1np1n2/2b1p1B1/2B1P1b1/P1NP1N2/1PP1QPPP/R4RK1 w - - 0 10", false, {46, 2079, 89890, 3894594, 164075551, 0, 0}},
    // Edge cases: en-passant discovered checks, castling through/into check, promotions, stalemate
    {"3k4/3p4/8/K1P4r/8/8/8/8 b - - 0 1", false, {0, 0, 0, 0, 0, 1134888, 0}},
    {"8/8/4k3/8/2p5/8/B2P2K1/8 w - - 0 1", false, {0, 0, 0, 0, 0, 1015133, 0}},
    {"8/8/1k6/2b5/2pP4/8/5K2/8 b - d3 0 1", false, {0, 0, 0, 0, 0, 1440467, 0}},
    {"5k2/8/8/8/8/8/8/4K2R w K - 0 1", false, {0, 0, 0, 0, 0, 661072, 0}},
    {"3k4/8/8/8/8/8/8/R3K3 w Q - 0 1", false, {0, 0, 0, 0, 0, 803711, 0}},
    {"r3k2r/1b4bq/8/8/8/8/7B/R3K2R w KQkq - 0 1", false, {0, 0, 0, 1274206, 0, 0, 0}},
    {"r3k2r/8/3Q4/8/8/5q2/8/R3K2R b KQkq - 0 1", false, {0, 0, 0, 1720476, 0, 0, 0}},
    {"2K2r2/4P3/8/8/8/8/8/3k4 w - - 0 1", false, {0, 0, 0, 0, 0, 3821001, 0}},
    {"8/8/1P2K3/8/2n5/1q6/8/5k2 b - - 0 1", false, {0, 0, 0, 0, 1004658, 0, 0}},
    {"4k3/1P6/8/8/8/8/K7/8 w - - 0 1", false, {0, 0, 0, 0, 0, 217342, 0}},
    {"8/P1k5/K7/8/8/8/8/8 w - - 0 1", false, {0, 0, 0, 0, 0, 92683, 0}},
    {"K1k5/8/P7/8/8/8/8/8 w - - 0 1", false, {0, 0, 0, 0, 0, 2217, 0}},
    {"8/k1P5/8/1K6/8/8/8/8 w - - 0 1", false, {0, 0, 0, 0, 0, 0, 567584}},
    {"8/8/2k5/5q2/5n2/8/5K2/8 b - - 0 1", false, {0, 0, 0, 23527, 0, 0, 0}},
    // Chess960 (Shredder-FEN castling)
    {"bqnb1rkr/pp3ppp/3ppn2/2p5/5P2/P2P4/NPP1P1PP/BQ1BNRKR w HFhf - 2 9", true, {21, 528, 12189, 326672, 8146062, 227689589, 0}},
    {"2nnrbkr/p1qppppp/8/1ppb4/6PP/3PP3/PPP2P2/BQNNRBKR w HEhe - 1 9", true, {21, 807, 18002, 667366, 16253601, 590751109, 0}},
    {"b1q1rrkb/pppppppp/3nn3/8/P7/1PPP4/4PPPP/BQNNRKRB w GE - 1 9", true, {20, 479, 10471, 273318, 6417013, 177654692, 0}},
    {"qbbnnrkr/2pp2pp/p7/1p2pp2/8/P3PP2/1PPP1KPP/QBBNNR1R w hf - 0 9", true, {22, 593, 13440, 382958, 9183776, 274103539, 0}},
    {"1nbbnrkr/p1p1ppp1/3p4/1p3P1p/3Pq2P/8/PPP1P1P1/QNBBNRKR w HFhf - 0 9", true, {28, 1120, 31058, 1171749, 34030312, 0, 0}},
};
// clang-format on

}  // namespace

std::uint64_t perft(Position& pos, int depth) {
    Move        moves[MAX_MOVES];
    Move* const end = generate<GEN_ALL>(pos, moves);
    if (depth <= 1) return depth == 1 ? std::uint64_t(end - moves) : 1;
    std::uint64_t nodes = 0;
    for (Move* m = moves; m != end; ++m) {
        pos.do_move(*m);
        nodes += perft(pos, depth - 1);
        pos.undo_move(*m);
    }
    return nodes;
}

std::uint64_t perft_divide(Position& pos, int depth) {
    const auto    t0    = Clock::now();
    std::uint64_t total = 0;
    if (depth <= 0) {
        total = 1;
    } else {
        for (Move m : MoveList<GEN_ALL>(pos)) {
            pos.do_move(m);
            const std::uint64_t n = perft(pos, depth - 1);
            pos.undo_move(m);
            total += n;
            std::printf("%s: %llu\n", pos.move_to_uci(m).c_str(), (unsigned long long)n);
        }
    }
    const double s = seconds_since(t0);
    std::printf("\nNodes searched: %llu\nTime: %.3f s\nNPS: %.0f\n", (unsigned long long)total, s,
                s > 0 ? double(total) / s : 0.0);
    std::fflush(stdout);
    return total;
}

namespace {
struct SeeCase {
    const char* fen;
    const char* move;
    int         value;  // exact SEE result: see_ge(value) && !see_ge(value + 1)
};
const SeeCase SeeSuite[] = {
    {"1k1r4/1pp4p/p7/4p3/8/P5P1/1PP4P/2K1R3 w - - 0 1", "e1e5", 100},
    {"1k1r3q/1ppn3p/p4b2/4p3/8/P2N2P1/1PP1R1BP/2K1Q3 w - - 0 1", "d3e5", -200},
    {"4k3/8/8/3p4/4P3/8/8/4K3 w - - 0 1", "e4d5", 100},
    {"4k3/8/8/3p4/8/8/8/2Q1K3 w - - 0 1", "c1c4", -900},
    {"4k3/8/2p5/3p4/4P3/8/8/4K3 w - - 0 1", "e4d5", 0},
    {"4k3/8/8/8/8/8/3q4/3RK3 w - - 0 1", "d1d2", 900},
    {"4k3/3r4/8/8/8/8/3q4/3R3K w - - 0 1", "d1d2", 400},
};
}  // namespace

int see_suite() {
    int      failures = 0;
    Position pos;
    for (const auto& c : SeeSuite) {
        pos.set(c.fen);
        const Move m  = pos.parse_uci_move(c.move);
        const bool ok = m && pos.see_ge(m, c.value) && !pos.see_ge(m, c.value + 1);
        failures += !ok;
        std::printf("%s  SEE %s = %d  %s\n", ok ? "ok  " : "FAIL", c.move, c.value, c.fen);
    }
    return failures;
}

int perft_suite(int maxDepthCap, bool fullValidation) {
    int           failures = see_suite();
    std::uint64_t nodes    = 0;
    double        time     = 0;
    Position      pos;

    for (const auto& c : Suite) {
        if (!pos.set(c.fen, c.chess960)) {
            std::printf("FAIL  could not parse FEN: %s\n", c.fen);
            ++failures;
            continue;
        }
        if (pos.fen() != std::string_view(c.fen))
            std::printf("WARN  FEN round-trip mismatch:\n      in : %s\n      out: %s\n", c.fen, pos.fen().c_str());

        for (int d = 1; d <= 7 && d <= maxDepthCap; ++d) {
            if (!c.counts[d - 1]) continue;
            const auto          t0 = Clock::now();
            const std::uint64_t n  = perft(pos, d);
            const double        s  = seconds_since(t0);
            nodes += n, time += s;
            const bool ok = n == c.counts[d - 1];
            failures += !ok;
            std::printf("%s  d=%d %12llu (expected %12llu) %7.3fs  %s\n", ok ? "ok  " : "FAIL", d,
                        (unsigned long long)n, (unsigned long long)c.counts[d - 1], s, c.fen);
            std::fflush(stdout);
        }

        if (fullValidation) {
            g_validationFailed = false;
            perft_validate(pos, 3);
            if (!validate_is_legal(pos, 1)) g_validationFailed = true;
            if (g_validationFailed) {
                ++failures;
                std::printf("FAIL  hash/partition validation: %s\n", c.fen);
            }
        }
    }
    std::printf("\n%s: %d failure(s). %llu nodes in %.2fs (%.1f Mnps)\n", failures ? "FAILED" : "PASSED",
                failures, (unsigned long long)nodes, time, time > 0 ? double(nodes) / time / 1e6 : 0.0);
    std::fflush(stdout);
    return failures;
}

}  // namespace eng
