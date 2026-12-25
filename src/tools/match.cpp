#include "tools/match.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <mutex>
#include <random>
#include <sstream>
#include <thread>
#include <vector>

#include "board/movegen.h"
#include "board/position.h"
#include "tools/proc.h"

namespace eng::match {

namespace {

using Clock = std::chrono::steady_clock;

bool starts_with(const std::string& s, const char* p) { return s.rfind(p, 0) == 0; }

// One engine process spoken to over UCI.
struct UciEngine {
    proc::Process p;
    bool          ok = false;

    bool wait_for(const char* token, int ms) {
        std::string line;
        const auto  end = Clock::now() + std::chrono::milliseconds(ms);
        while (Clock::now() < end) {
            const int left = int(std::chrono::duration_cast<std::chrono::milliseconds>(end - Clock::now()).count());
            if (!p.read_line(line, std::max(1, left))) {
                if (p.eof()) return false;
                continue;
            }
            if (starts_with(line, token)) return true;
        }
        return false;
    }

    bool start(const Config& cfg, const std::string& evalFile) {
        ok = p.start({cfg.engine}) && p.write_line("uci") && wait_for("uciok", 10000);
        if (!ok) return false;
        p.write_line("setoption name Hash value " + std::to_string(cfg.hash));
        p.write_line("setoption name Threads value 1");
        if (!evalFile.empty()) p.write_line("setoption name EvalFile value " + evalFile);
        ok = p.write_line("isready") && wait_for("readyok", 60000);
        return ok;
    }

    bool new_game() { return p.write_line("ucinewgame") && p.write_line("isready") && wait_for("readyok", 30000); }
};

struct GameResult {
    double white   = 0.5;  // score for White
    bool   aborted = false;
    bool   timeLoss = false;
    int    crashed  = -1;  // colour of an engine that died or sent an illegal move, else -1
};

bool insufficient_material(const Position& pos) {
    if (pos.pieces(PAWN) | pos.pieces(ROOK) | pos.pieces(QUEEN)) return false;
    return popcount(pos.pieces()) <= 3;  // K vs K, or K + one minor vs K
}

GameResult play_game(UciEngine* side[2], const std::string& fen, const Config& cfg, const std::atomic<bool>& stop) {
    GameResult r;
    auto       pos = std::make_unique<Position>();
    if (!pos->set(fen)) {
        r.aborted = true;
        return r;
    }
    for (int c = 0; c < 2; ++c)
        if (!side[c]->new_game()) {
            r.crashed = c;
            r.white   = c == WHITE ? 0.0 : 1.0;
            return r;
        }

    long long   clock[2] = {(long long)(cfg.tcBase * 1000), (long long)(cfg.tcBase * 1000)};
    const long long inc  = (long long)(cfg.tcInc * 1000);
    std::string moves;
    int         lastScore[2] = {0, 0};  // from White's point of view
    int         winStreak = 0, drawStreak = 0;

    for (int ply = 0;; ++ply) {
        if (stop.load()) {
            r.aborted = true;
            return r;
        }
        const Color us = pos->side_to_move();
        if (MoveList<GEN_ALL>(*pos).size() == 0) {
            r.white = pos->in_check() ? (us == WHITE ? 0.0 : 1.0) : 0.5;
            return r;
        }
        if (pos->is_draw(0) || insufficient_material(*pos) || ply >= 600) {
            r.white = 0.5;
            return r;
        }

        UciEngine& e = *side[us];
        e.p.write_line("position fen " + fen + (moves.empty() ? "" : " moves" + moves));
        std::string go;
        if (cfg.nodes > 0) go = "go nodes " + std::to_string(cfg.nodes);
        else
            go = "go wtime " + std::to_string(std::max(1LL, clock[WHITE])) + " btime " +
                 std::to_string(std::max(1LL, clock[BLACK])) + " winc " + std::to_string(inc) + " binc " + std::to_string(inc);
        const auto t0 = Clock::now();
        e.p.write_line(go);

        const long long limit = cfg.nodes > 0 ? 120000 : clock[us] + 5000;
        std::string     line, best;
        int             score = 0;
        while (best.empty()) {
            const long long left = limit - std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
            if (left <= 0 || stop.load()) break;
            if (!e.p.read_line(line, int(std::min<long long>(left, 200)))) {
                if (e.p.eof()) break;
                continue;
            }
            if (starts_with(line, "bestmove ")) {
                std::istringstream is(line.substr(9));
                is >> best;
            } else if (starts_with(line, "info ")) {
                const auto at = line.find(" score ");
                if (at != std::string::npos) {
                    std::istringstream is(line.substr(at + 7));
                    std::string        kind;
                    long               v = 0;
                    if (is >> kind >> v) score = kind == "mate" ? (v > 0 ? 30000 - int(v) : -30000 - int(v)) : int(v);
                }
            }
        }
        if (stop.load()) {
            e.p.write_line("stop");
            r.aborted = true;
            return r;
        }
        const long long used = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
        if (best.empty()) {  // no answer: crashed or hung far past its clock
            r.crashed  = e.p.eof() ? int(us) : -1;
            r.timeLoss = !e.p.eof();
            r.white    = us == WHITE ? 0.0 : 1.0;
            return r;
        }
        if (cfg.nodes <= 0) {
            clock[us] -= used;
            if (clock[us] < 0) {
                r.timeLoss = true;
                r.white    = us == WHITE ? 0.0 : 1.0;
                return r;
            }
            clock[us] += inc;
        }
        const Move m = pos->parse_uci_move(best);
        if (!m) {
            r.crashed = int(us);
            r.white   = us == WHITE ? 0.0 : 1.0;
            return r;
        }

        // Adjudication: both engines agree the game is decided (8 plies) or dead drawn (8 plies after ply 80).
        lastScore[us] = us == WHITE ? score : -score;
        const int a = lastScore[WHITE], b = lastScore[BLACK];
        winStreak   = (std::abs(a) >= 1000 && std::abs(b) >= 1000 && (a > 0) == (b > 0)) ? winStreak + 1 : 0;
        drawStreak  = (ply >= 80 && std::abs(a) <= 10 && std::abs(b) <= 10) ? drawStreak + 1 : 0;
        if (winStreak >= 8) {
            r.white = a > 0 ? 1.0 : 0.0;
            return r;
        }
        if (drawStreak >= 8) {
            r.white = 0.5;
            return r;
        }

        moves += " " + best;
        pos->do_move(m);
        pos->compact_history();
    }
}

std::vector<std::string> load_openings(const Config& cfg) {
    std::vector<std::string> out;
    if (!cfg.book.empty()) {
        std::ifstream in(cfg.book);
        std::string   line;
        while (std::getline(in, line)) {
            std::istringstream is(line);
            std::string        f[4];
            if (!(is >> f[0] >> f[1] >> f[2] >> f[3])) continue;
            out.push_back(f[0] + " " + f[1] + " " + f[2] + " " + f[3] + " 0 1");
        }
    }
    std::mt19937 rng(cfg.seed);
    if (out.empty()) {  // random 8-ply openings from the start position
        for (int n = 0; n < 2000; ++n) {
            auto pos = std::make_unique<Position>();
            pos->set(StartFEN);
            bool ok = true;
            for (int i = 0; i < 8 && ok; ++i) {
                MoveList<GEN_ALL> ml(*pos);
                if (!ml.size()) ok = false;
                else {
                    pos->do_move(ml.begin()[rng() % ml.size()]);
                }
            }
            if (ok && MoveList<GEN_ALL>(*pos).size()) out.push_back(pos->fen());
        }
    }
    std::shuffle(out.begin(), out.end(), rng);
    return out;
}

}  // namespace

void update_statistics(Stats& s, const Config& cfg) {
    s.lower = std::log(cfg.beta / (1 - cfg.alpha));
    s.upper = std::log((1 - cfg.beta) / cfg.alpha);
    s.score = s.games ? (s.wins + 0.5 * s.draws) / s.games : 0.5;
    double n = 0, sum = 0;
    for (int k = 0; k < 5; ++k) n += s.penta[k], sum += s.penta[k] * (k * 0.25);
    if (n < 1) {
        s.llr = s.elo = s.eloError = 0;
        return;
    }
    // Per-pair variance, regularised with a tenth of a pair in each bucket so a
    // run of identical results does not give a zero variance.
    const double mean = sum / n;
    double       rn = 0, rsum = 0, var = 0;
    for (int k = 0; k < 5; ++k) rn += s.penta[k] + 0.1, rsum += (s.penta[k] + 0.1) * (k * 0.25);
    const double rmean = rsum / rn;
    for (int k = 0; k < 5; ++k) var += (s.penta[k] + 0.1) * (k * 0.25 - rmean) * (k * 0.25 - rmean);
    var /= rn;
    auto expected = [](double elo) { return 1.0 / (1.0 + std::pow(10.0, -elo / 400.0)); };
    const double s0 = expected(cfg.elo0), s1 = expected(cfg.elo1);
    s.llr           = (s1 - s0) * (2 * sum - n * (s0 + s1)) / (2 * var);

    auto to_elo = [](double x) {
        x = std::clamp(x, 0.001, 0.999);
        return -400.0 * std::log10(1.0 / x - 1.0);
    };
    const double se = std::sqrt(var / n);
    s.elo           = to_elo(mean);
    s.eloError      = (to_elo(mean + 1.96 * se) - to_elo(mean - 1.96 * se)) / 2;  // bounded near 0% and 100%
}

Stats run(const Config& cfgIn, const std::atomic<bool>& stop, const Callback& cb) {
    Config cfg = cfgIn;
    if (cfg.engine.empty()) cfg.engine = proc::self_path();
    cfg.concurrency = std::max(1, cfg.concurrency);
    cfg.maxGames    = std::max(2, cfg.maxGames);

    Stats st;
    update_statistics(st, cfg);
    const auto openings = load_openings(cfg);
    if (openings.empty()) {
        st.verdict = "error", st.error = "no openings";
        return st;
    }

    std::mutex        m;
    std::atomic<int>  nextPair{0};
    std::atomic<bool> done{false};
    const int         maxPairs = (cfg.maxGames + 1) / 2;

    auto worker = [&]() {
        UciEngine A, B;
        if (!A.start(cfg, cfg.netA) || !B.start(cfg, cfg.netB)) {
            std::lock_guard lk(m);
            st.verdict = "error";
            st.error   = "could not start the engine or load a net (" + (A.ok ? cfg.netB : cfg.netA) + ")";
            done       = true;
            return;
        }
        while (!done && !stop) {
            const int i = nextPair++;
            if (i >= maxPairs) break;
            const std::string& fen = openings[std::size_t(i) % openings.size()];
            double             a = 0, sc[2] = {0, 0};
            int                tl = 0, cr = 0;
            bool               aborted = false;
            for (int g = 0; g < 2 && !aborted; ++g) {
                UciEngine* side[2] = {g == 0 ? &A : &B, g == 0 ? &B : &A};  // [WHITE], [BLACK]
                const GameResult r = play_game(side, fen, cfg, stop);
                if (r.aborted) {
                    aborted = true;
                    break;
                }
                sc[g] = g == 0 ? r.white : 1.0 - r.white;
                a += sc[g];
                tl += r.timeLoss;
                if (r.crashed >= 0) {
                    ++cr;
                    UciEngine& dead = *side[r.crashed];
                    if (!dead.start(cfg, &dead == &A ? cfg.netA : cfg.netB)) {
                        std::lock_guard lk(m);
                        st.verdict = "error", st.error = "engine crashed and could not be restarted";
                        done       = true;
                        return;
                    }
                }
            }
            if (aborted) break;
            std::lock_guard lk(m);
            if (done) break;
            st.games += 2;
            st.penta[int(std::lround(a * 2))]++;
            st.timeLosses += tl;
            st.crashes += cr;
            for (double x : sc) x > 0.75 ? st.wins++ : x < 0.25 ? st.losses++ : st.draws++;
            update_statistics(st, cfg);
            if (st.llr >= st.upper) st.verdict = "H1", done = true;
            else if (st.llr <= st.lower) st.verdict = "H0", done = true;
            else if (st.games >= cfg.maxGames) st.verdict = "undecided", done = true;
            if (cb) cb(st);
        }
        A.p.write_line("quit");
        B.p.write_line("quit");
    };

    std::vector<std::thread> pool;
    for (int t = 0; t < cfg.concurrency; ++t) pool.emplace_back(worker);
    for (auto& t : pool) t.join();
    if (st.verdict == "running") st.verdict = stop ? "stopped" : "undecided";
    if (cb) cb(st);
    return st;
}

int run_cli(int argc, char** argv) {
    Config cfg;
    cfg.concurrency = std::max(1, int(std::thread::hardware_concurrency()) - 1);
    for (int i = 0; i < argc; ++i) {
        const std::string a    = argv[i];
        auto              next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--a") cfg.netA = next();
        else if (a == "--b") cfg.netB = next();
        else if (a == "--games") cfg.maxGames = std::atoi(next().c_str());
        else if (a == "--concurrency") cfg.concurrency = std::atoi(next().c_str());
        else if (a == "--nodes") cfg.nodes = std::atoll(next().c_str());
        else if (a == "--hash") cfg.hash = std::atoi(next().c_str());
        else if (a == "--book") cfg.book = next();
        else if (a == "--elo0") cfg.elo0 = std::atof(next().c_str());
        else if (a == "--elo1") cfg.elo1 = std::atof(next().c_str());
        else if (a == "--tc") {
            const std::string tc = next();
            cfg.tcBase           = std::atof(tc.c_str());
            const auto plus      = tc.find('+');
            cfg.tcInc            = plus == std::string::npos ? 0.0 : std::atof(tc.c_str() + plus + 1);
        } else {
            std::fprintf(stderr,
                         "usage: engine match [--a net.nnue] [--b net.nnue] [--games N] [--tc 8+0.08 | --nodes N]\n"
                         "                    [--concurrency N] [--book file.epd] [--hash MB] [--elo0 0] [--elo1 5]\n"
                         "       (a missing --a/--b means the embedded net)\n");
            return 3;
        }
    }
    std::printf("match: %s vs %s, %s, up to %d games, concurrency %d, SPRT [%g, %g]\n",
                cfg.netA.empty() ? "embedded" : cfg.netA.c_str(), cfg.netB.empty() ? "embedded" : cfg.netB.c_str(),
                cfg.nodes > 0 ? (std::to_string(cfg.nodes) + " nodes/move").c_str()
                              : (std::to_string(cfg.tcBase) + "+" + std::to_string(cfg.tcInc)).c_str(),
                cfg.maxGames, cfg.concurrency, cfg.elo0, cfg.elo1);
    std::fflush(stdout);
    std::atomic<bool> stop{false};
    const Stats       s = run(cfg, stop, [](const Stats& x) {
        std::printf("games %d  W/D/L %d/%d/%d  elo %+.1f +- %.1f  LLR %.2f [%.2f, %.2f]  %s\n", x.games, x.wins, x.draws,
                    x.losses, x.elo, x.eloError, x.llr, x.lower, x.upper, x.verdict.c_str());
        std::fflush(stdout);
    });
    if (!s.error.empty()) std::fprintf(stderr, "match: %s\n", s.error.c_str());
    return s.verdict == "H1" ? 0 : s.verdict == "H0" ? 1 : s.verdict == "error" ? 3 : 2;
}

}  // namespace eng::match
