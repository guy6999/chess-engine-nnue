// Self-play training-data generator:  engine datagen <threads> <games> <output.bin> [nodes]
//
// Each thread owns an independent single-threaded Engine and plays complete games:
//   * opening: 8-9 uniformly random legal plies from the start position, rejected
//     when a short verification search finds the position already lopsided;
//   * moves:   fixed-node searches (default 5000 nodes, +/- jitter to diversify play);
//   * filter:  positions in check, with a noisy best move or with a mate score
//              are not recorded;
//   * adjudication: decisive when |score| >= 2500 for 4 consecutive plies, drawn when
//              |score| <= 8 for 12 consecutive plies after ply 80, by repetition,
//              the 50-move rule, insufficient material, or after 400 plies.
// Records (32 bytes, see nnue/data.h) are written per completed game with the result.

#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <random>
#include <thread>
#include <vector>

#include "board/movegen.h"
#include "board/position.h"
#include "eval/eval.h"
#include "nnue/data.h"
#include "nnue/nnue.h"
#include "search/search.h"

namespace eng {

namespace {

struct Shared {
    std::FILE*                 out = nullptr;
    std::mutex                 outMutex;
    std::atomic<int>           nextGame{0};
    std::atomic<int>           gamesDone{0};
    std::atomic<std::uint64_t> positions{0};
    std::atomic<int>           whiteWins{0}, blackWins{0}, draws{0};
    std::atomic<int>           finished{0};
    int                        totalGames = 0;
    std::uint64_t              nodes      = 5000;
};

constexpr int WIN_ADJ_SCORE  = 2500;
constexpr int WIN_ADJ_PLIES  = 4;
constexpr int DRAW_ADJ_SCORE = 8;
constexpr int DRAW_ADJ_PLIES = 12;
constexpr int DRAW_ADJ_START = 80;
constexpr int MAX_GAME_PLIES = 400;
constexpr int MATE_FILTER    = 20000;

// Returns a score from the side to move's perspective.
int search_position(Engine& eng, const Position& pos, std::uint64_t nodes, Move& best) {
    Limits l;
    l.nodes = nodes;
    eng.go(pos, l);
    eng.wait();
    best = eng.last_best_move();
    return eng.last_score();
}

bool random_opening(Engine& eng, std::mt19937_64& rng, Position& pos, int minPlies = 8, int maxPlies = 9,
                    int maxScore = 400, std::uint64_t verifyNodes = 2000) {
    for (int attempt = 0; attempt < 100; ++attempt) {
        pos.set(StartFEN);
        const int plies = minPlies + int(rng() % std::uint64_t(maxPlies - minPlies + 1));
        bool      ok    = true;
        for (int i = 0; i < plies && ok; ++i) {
            MoveList<GEN_ALL> ml(pos);
            if (!ml.size()) ok = false;
            else {
                pos.do_move(ml.begin()[rng() % ml.size()]);
                pos.compact_history();
            }
        }
        if (!ok || !MoveList<GEN_ALL>(pos).size()) continue;
        Move      bm;
        const int s = search_position(eng, pos, verifyNodes, bm);
        if (std::abs(s) <= maxScore) return true;
    }
    return false;
}

void worker(Shared& sh, int tid) {
    Engine eng;
    eng.set_silent(true);
    eng.set_hash(16);
    std::mt19937_64 rng(0x9E3779B97F4A7C15ULL * std::uint64_t(tid + 1) ^
                        std::uint64_t(std::chrono::steady_clock::now().time_since_epoch().count()));

    std::vector<data::PackedRecord> game;
    std::vector<int>                scores;
    game.reserve(MAX_GAME_PLIES);
    scores.reserve(MAX_GAME_PLIES);

    while (sh.nextGame.fetch_add(1) < sh.totalGames) {
        eng.new_game();
        Position pos;
        if (!random_opening(eng, rng, pos)) continue;

        game.clear();
        scores.clear();
        int result = -1;  // 0 black wins, 1 draw, 2 white wins
        int winRun = 0, drawRun = 0, winSign = 0;

        for (int ply = 0; result < 0; ++ply) {
            if (!MoveList<GEN_ALL>(pos).size()) {
                result = pos.in_check() ? (pos.side_to_move() == WHITE ? 0 : 2) : 1;
                break;
            }
            if (pos.is_draw(0) || eval::insufficient_material(pos) || ply >= MAX_GAME_PLIES) {
                result = 1;
                break;
            }

            const std::uint64_t n = sh.nodes - sh.nodes / 8 + rng() % (sh.nodes / 4 + 1);
            Move                bm;
            const int           s     = search_position(eng, pos, n, bm);
            const int           white = pos.side_to_move() == WHITE ? s : -s;
            if (!bm.is_ok()) {
                result = 1;
                break;
            }

            if (!pos.in_check() && !pos.is_noisy(bm) && std::abs(s) < MATE_FILTER)
                game.push_back(data::pack(pos, white, data::RESULT_UNKNOWN));

            // adjudication
            const int sign = white >= WIN_ADJ_SCORE ? 1 : white <= -WIN_ADJ_SCORE ? -1 : 0;
            if (sign && sign == winSign) ++winRun;
            else winRun = sign ? 1 : 0;
            winSign = sign;
            if (winRun >= WIN_ADJ_PLIES) {
                result = sign > 0 ? 2 : 0;
                break;
            }
            drawRun = (ply >= DRAW_ADJ_START && std::abs(white) <= DRAW_ADJ_SCORE) ? drawRun + 1 : 0;
            if (drawRun >= DRAW_ADJ_PLIES) {
                result = 1;
                break;
            }

            pos.do_move(bm);
            pos.compact_history();
        }

        for (auto& r : game) r.result = std::uint8_t(result);
        (result == 2 ? sh.whiteWins : result == 0 ? sh.blackWins : sh.draws).fetch_add(1);
        {
            std::lock_guard<std::mutex> lk(sh.outMutex);
            std::fwrite(game.data(), sizeof(data::PackedRecord), game.size(), sh.out);
            std::fflush(sh.out);
        }
        sh.positions.fetch_add(game.size());
        sh.gamesDone.fetch_add(1);
    }
    sh.finished.fetch_add(1);
}

}  // namespace

int run_datagen(int threads, int games, const char* path, std::uint64_t nodes) {
    Shared sh;
    sh.totalGames = games;
    sh.nodes      = nodes ? nodes : 5000;
    sh.out        = std::fopen(path, "ab");
    if (!sh.out) {
        std::fprintf(stderr, "datagen: cannot open %s\n", path);
        return 1;
    }
    std::printf("datagen: %d threads, %d games, %llu nodes/move -> %s (%s eval)\n", threads, games,
                (unsigned long long)sh.nodes, path, nnue::is_loaded() ? "NNUE" : "classical");
    std::fflush(stdout);

    const auto              t0 = std::chrono::steady_clock::now();
    std::vector<std::thread> pool;
    for (int i = 0; i < threads; ++i) pool.emplace_back(worker, std::ref(sh), i);

    auto lastReport = t0;
    while (sh.finished.load() < threads) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        const auto now = std::chrono::steady_clock::now();
        if (now - lastReport < std::chrono::seconds(10)) continue;
        lastReport        = now;
        const double secs = std::chrono::duration<double>(now - t0).count();
        std::printf("  games %d/%d  positions %llu  (%.0f pos/s)  W/D/L(white) %d/%d/%d\n", sh.gamesDone.load(),
                    games, (unsigned long long)sh.positions.load(), sh.positions.load() / secs,
                    sh.whiteWins.load(), sh.draws.load(), sh.blackWins.load());
        std::fflush(stdout);
    }
    for (auto& t : pool) t.join();
    std::fclose(sh.out);

    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::printf("datagen done: %d games, %llu positions in %.1fs (%.0f pos/s)  W/D/L(white) %d/%d/%d\n",
                sh.gamesDone.load(), (unsigned long long)sh.positions.load(), secs,
                sh.positions.load() / std::max(secs, 1e-9), sh.whiteWins.load(), sh.draws.load(),
                sh.blackWins.load());
    return 0;
}

}  // namespace eng

// ---- opening book generator ---------------------------------------------------------
// engine genbook <count> <out.epd> [plies] [maxcp] [threads]
// Random openings of `plies` (+0/+1) plies whose 20k-node evaluation is within maxcp,
// de-duplicated by Zobrist key, written as 4-field EPD lines.

#include <fstream>
#include <unordered_set>

namespace eng {

int run_genbook(int count, const char* path, int plies, int maxcp, int threads) {
    std::mutex                 mu;
    std::unordered_set<Key>    seen;
    std::vector<std::string>   lines;
    std::atomic<bool>          full{false};
    std::vector<std::thread>   pool;
    for (int t = 0; t < threads; ++t)
        pool.emplace_back([&, t] {
            Engine eng;
            eng.set_silent(true);
            eng.set_hash(16);
            std::mt19937_64 rng(0xB00C ^ (0x9E3779B97F4A7C15ULL * std::uint64_t(t + 1)) ^
                                std::uint64_t(std::chrono::steady_clock::now().time_since_epoch().count()));
            while (!full) {
                Position pos;
                eng.new_game();
                if (!random_opening(eng, rng, pos, plies, plies + 1, maxcp, 20000)) continue;
                std::string fen = pos.fen();
                // keep piece placement, side, castling, ep (drop the move counters)
                std::size_t cut = 0;
                for (int sp = 0; sp < 4 && cut != std::string::npos; ++sp) cut = fen.find(' ', cut + 1);
                if (cut != std::string::npos) fen.resize(cut);
                std::lock_guard<std::mutex> lk(mu);
                if (full || !seen.insert(pos.key()).second) continue;
                lines.push_back(fen);
                if (int(lines.size()) >= count) full = true;
                if (lines.size() % 500 == 0) {
                    std::printf("  %zu/%d openings\n", lines.size(), count);
                    std::fflush(stdout);
                }
            }
        });
    for (auto& th : pool) th.join();
    std::ofstream out(path);
    if (!out) {
        std::fprintf(stderr, "genbook: cannot open %s\n", path);
        return 1;
    }
    for (const auto& l : lines) out << l << '\n';
    std::printf("genbook: wrote %zu openings (%d plies, |eval| <= %d cp) to %s\n", lines.size(), plies, maxcp, path);
    return 0;
}

}  // namespace eng
