#include "search.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

#include "eval/eval.h"
#include "uci/output.h"

namespace eng {

namespace {

int value_to_tt(int v, int ply) {
    if (v == VALUE_NONE) return v;
    return v >= VALUE_MATE_IN_MAX_PLY ? v + ply : v <= -VALUE_MATE_IN_MAX_PLY ? v - ply : v;
}

// Mate scores stored in the TT are relative to the stored node; convert back
// and refuse mates the 50-move rule could prevent.
int value_from_tt(int v, int ply, int r50) {
    if (v == VALUE_NONE) return VALUE_NONE;
    if (v >= VALUE_MATE_IN_MAX_PLY) {
        if (VALUE_MATE - v > 99 - r50) return VALUE_MATE_IN_MAX_PLY - 1;
        return v - ply;
    }
    if (v <= -VALUE_MATE_IN_MAX_PLY) {
        if (VALUE_MATE + v > 99 - r50) return -VALUE_MATE_IN_MAX_PLY + 1;
        return v + ply;
    }
    return v;
}

int history_bonus(int depth) { return std::min(16 * depth * depth + 32 * depth, 1200); }

void apply_history(std::int16_t& h, int bonus) {
    h = std::int16_t(h + bonus - h * std::abs(bonus) / 16384);
}

}  // namespace

// ---------------------------------------------------------------------------
// Score formatting / WDL model
// ---------------------------------------------------------------------------
std::string format_score(int v) {
    if (std::abs(v) >= VALUE_MATE_IN_MAX_PLY) {
        const int moves = v > 0 ? (VALUE_MATE - v + 1) / 2 : -(VALUE_MATE + v) / 2;
        return "mate " + std::to_string(moves);
    }
    return "cp " + std::to_string(v);
}

std::string format_wdl(int v, int ply) {
    int w, l;
    if (v >= VALUE_MATE_IN_MAX_PLY) w = 1000, l = 0;
    else if (v <= -VALUE_MATE_IN_MAX_PLY) w = 0, l = 1000;
    else {
        // Logistic model: the decisive-result threshold shrinks a little as the game goes on.
        const double a = 200.0 - std::min(ply, 160) * 0.3;
        const double b = 70.0;
        w = int(std::lround(1000.0 / (1.0 + std::exp((a - v) / b))));
        l = int(std::lround(1000.0 / (1.0 + std::exp((a + v) / b))));
    }
    return "wdl " + std::to_string(w) + " " + std::to_string(1000 - w - l) + " " + std::to_string(l);
}

// ---------------------------------------------------------------------------
// Worker
// ---------------------------------------------------------------------------
Worker::Worker(int id, SharedState& shared, Engine& engine) : id_(id), shared_(shared), engine_(engine) { clear(); }

void Worker::clear() {
    std::memset(history_, 0, sizeof(history_));
    for (auto& k : killers_) k[0] = k[1] = Move::none();
}

void Worker::prepare(const Position& root, const Limits& limits) {
    pos_ = root;
    rootCount_ = 0;
    for (Move m : MoveList<GEN_ALL>(pos_)) {
        if (limits.searchmovesCount
            && std::find(limits.searchmoves, limits.searchmoves + limits.searchmovesCount, m)
                   == limits.searchmoves + limits.searchmovesCount)
            continue;
        RootMove& rm = rootMoves_[rootCount_++];
        rm.move      = m;
        rm.score = rm.prevScore = -VALUE_INFINITE;
        rm.pv[0]  = m;
        rm.pvLen  = 1;
        rm.seldepth = 0;
    }
    nodes_.store(0, std::memory_order_relaxed);
    completedDepth_ = 0;
    checkCounter_   = 0;
    for (auto& k : killers_) k[0] = k[1] = Move::none();
}

RootMove* Worker::find_root_move(Move m) {
    for (int i = 0; i < rootCount_; ++i)
        if (rootMoves_[i].move == m) return &rootMoves_[i];
    return nullptr;
}

void Worker::sort_root_moves() {
    // Stable insertion sort (no allocation), descending by (score, prevScore).
    for (int i = 1; i < rootCount_; ++i) {
        RootMove tmp = rootMoves_[i];
        int      j   = i - 1;
        while (j >= 0
               && (rootMoves_[j].score < tmp.score
                   || (rootMoves_[j].score == tmp.score && rootMoves_[j].prevScore < tmp.prevScore))) {
            rootMoves_[j + 1] = rootMoves_[j];
            --j;
        }
        rootMoves_[j + 1] = tmp;
    }
}

void Worker::check_time() {
    if (++checkCounter_ & 1023) {
        // Exact node limits in single-threaded mode (deterministic datagen / tests).
        if (shared_.limits.nodes && engine_.threads() == 1 && nodes() >= shared_.limits.nodes)
            shared_.stop.store(true, std::memory_order_relaxed);
        return;
    }
    const Limits& lim = shared_.limits;
    if (lim.nodes && engine_.nodes_searched() >= lim.nodes) shared_.stop.store(true, std::memory_order_relaxed);
    if (shared_.pondering.load(std::memory_order_relaxed)) return;
    if ((lim.use_time_management() || lim.movetime)
        && now_ms() - shared_.startTime.load(std::memory_order_relaxed) >= shared_.hardTime)
        shared_.stop.store(true, std::memory_order_relaxed);
}

void Worker::update_pv(int ply, Move m) {
    pvTable_[ply][ply] = m;
    for (int i = ply + 1; i < pvLen_[ply + 1]; ++i) pvTable_[ply][i] = pvTable_[ply + 1][i];
    pvLen_[ply] = std::max(pvLen_[ply + 1], ply + 1);
}

void Worker::update_quiet_stats(int ply, Move best, int depth, const Move* quiets, int quietCount) {
    const Color us    = pos_.side_to_move();
    const int   bonus = history_bonus(depth);
    apply_history(history_[us][best.from()][best.to()], bonus);
    for (int i = 0; i < quietCount; ++i) apply_history(history_[us][quiets[i].from()][quiets[i].to()], -bonus);
    if (killers_[ply][0] != best) {
        killers_[ply][1] = killers_[ply][0];
        killers_[ply][0] = best;
    }
}

template<Worker::NodeType NT>
int Worker::search(int alpha, int beta, int depth, int ply, bool cutNode) {
    constexpr bool PvNode   = NT != NonPV;
    constexpr bool rootNode = NT == Root;

    if (depth <= 0) return qsearch<PvNode ? PV : NonPV>(alpha, beta, ply);

    pvLen_[ply] = ply;
    if (id_ == 0) check_time();
    if (shared_.stop.load(std::memory_order_relaxed)) return 0;
    if (PvNode && ply + 1 > seldepth_) seldepth_ = ply + 1;

    const bool inCheck = pos_.in_check();

    if constexpr (!rootNode) {
        if (pos_.is_draw(ply)) return VALUE_DRAW;
        if (ply >= MAX_PLY) return inCheck ? VALUE_DRAW : eval::evaluate(pos_);
        // Mate distance pruning
        alpha = std::max(mated_in(ply), alpha);
        beta  = std::min(mate_in(ply + 1), beta);
        if (alpha >= beta) return alpha;
    }

    // --- Transposition table -------------------------------------------------
    const Key  key = pos_.key();
    TTData     tte{};
    const bool ttHit   = shared_.tt->probe(key, tte);
    const int  ttScore = ttHit ? value_from_tt(tte.score, ply, pos_.rule50()) : VALUE_NONE;
    const Move ttMove  = rootNode ? rootMoves_[0].move : ttHit ? tte.move : Move::none();

    if (!PvNode && ttHit && tte.depth >= depth && ttScore != VALUE_NONE
        && (tte.bound & (ttScore >= beta ? BOUND_LOWER : BOUND_UPPER)))
        return ttScore;

    // --- Static evaluation (used by Phase 3 pruning) ----------------------------
    int staticEval = VALUE_NONE;
    if (!inCheck) staticEval = ttHit && tte.eval != VALUE_NONE ? tte.eval : eval::evaluate(pos_);

    // --- Move loop --------------------------------------------------------------
    MovePicker mp(pos_, ttMove, killers_[ply], &history_);
    Move       quiets[64];
    int        quietCount = 0, moveCount = 0;
    int        bestScore  = -VALUE_INFINITE;
    Move       bestMove   = Move::none();
    Move       m;

    while ((m = mp.next())) {
        if (rootNode && !find_root_move(m)) continue;
        ++moveCount;
        const bool quiet = !pos_.is_noisy(m);

        pos_.do_move(m);
        nodes_.store(nodes_.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);

        int newDepth = depth - 1;
        if (pos_.in_check() && ply < 2 * rootDepth_) ++newDepth;  // check extension

        int score = -VALUE_INFINITE;
        if (!PvNode || moveCount > 1) score = -search<NonPV>(-alpha - 1, -alpha, newDepth, ply + 1, !cutNode);
        if (PvNode && (moveCount == 1 || (score > alpha && score < beta)))
            score = -search<PV>(-beta, -alpha, newDepth, ply + 1, false);

        pos_.undo_move(m);
        if (shared_.stop.load(std::memory_order_relaxed)) return 0;

        if constexpr (rootNode) {
            RootMove* rm = find_root_move(m);
            if (moveCount == 1 || score > alpha) {
                rm->score    = score;
                rm->seldepth = seldepth_;
                rm->pv[0]    = m;
                rm->pvLen    = 1;
                for (int i = ply + 1; i < pvLen_[ply + 1]; ++i) rm->pv[rm->pvLen++] = pvTable_[ply + 1][i];
            } else
                rm->score = -VALUE_INFINITE;
        }

        if (score > bestScore) {
            bestScore = score;
            if (score > alpha) {
                bestMove = m;
                if (PvNode) update_pv(ply, m);
                if (score >= beta) break;
                alpha = score;
            }
        }
        if (quiet && m != bestMove && quietCount < 64) quiets[quietCount++] = m;
    }

    if (!moveCount) return inCheck ? mated_in(ply) : VALUE_DRAW;

    if (bestScore >= beta && !pos_.is_noisy(bestMove)) update_quiet_stats(ply, bestMove, depth, quiets, quietCount);

    const Bound bound = bestScore >= beta ? BOUND_LOWER : (PvNode && bestMove) ? BOUND_EXACT : BOUND_UPPER;
    shared_.tt->store(key, value_to_tt(bestScore, ply), staticEval, depth, bound, PvNode, bestMove);
    return bestScore;
}

template<Worker::NodeType NT>
int Worker::qsearch(int alpha, int beta, int ply) {
    constexpr bool PvNode = NT == PV;

    pvLen_[ply] = ply;
    if (id_ == 0) check_time();
    if (shared_.stop.load(std::memory_order_relaxed)) return 0;
    if (PvNode && ply + 1 > seldepth_) seldepth_ = ply + 1;

    if (pos_.is_draw(ply)) return VALUE_DRAW;
    const bool inCheck = pos_.in_check();
    if (ply >= MAX_PLY) return inCheck ? VALUE_DRAW : eval::evaluate(pos_);

    const Key  key = pos_.key();
    TTData     tte{};
    const bool ttHit   = shared_.tt->probe(key, tte);
    const int  ttScore = ttHit ? value_from_tt(tte.score, ply, pos_.rule50()) : VALUE_NONE;

    if (!PvNode && ttHit && ttScore != VALUE_NONE && (tte.bound & (ttScore >= beta ? BOUND_LOWER : BOUND_UPPER)))
        return ttScore;

    int bestScore, staticEval = VALUE_NONE;
    if (inCheck)
        bestScore = -VALUE_INFINITE;
    else {
        staticEval = ttHit && tte.eval != VALUE_NONE ? tte.eval : eval::evaluate(pos_);
        bestScore  = staticEval;
        if (ttScore != VALUE_NONE && (tte.bound & (ttScore > bestScore ? BOUND_LOWER : BOUND_UPPER)))
            bestScore = ttScore;
        if (bestScore >= beta) {  // stand pat
            if (!ttHit)
                shared_.tt->store(key, value_to_tt(bestScore, ply), staticEval, DEPTH_QS, BOUND_LOWER, false,
                                  Move::none());
            return bestScore;
        }
        alpha = std::max(alpha, bestScore);
    }

    MovePicker mp(pos_, ttHit ? tte.move : Move::none(), &history_);
    Move       bestMove  = Move::none();
    int        moveCount = 0;
    Move       m;

    while ((m = mp.next())) {
        ++moveCount;
        if (!inCheck && m.type() == PROMOTION && m.promotion_type() != QUEEN) continue;

        pos_.do_move(m);
        nodes_.store(nodes_.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
        const int score = -qsearch<NT>(-beta, -alpha, ply + 1);
        pos_.undo_move(m);
        if (shared_.stop.load(std::memory_order_relaxed)) return 0;

        if (score > bestScore) {
            bestScore = score;
            if (score > alpha) {
                bestMove = m;
                if (PvNode) update_pv(ply, m);
                if (score >= beta) break;
                alpha = score;
            }
        }
    }

    if (inCheck && !moveCount) return mated_in(ply);

    shared_.tt->store(key, value_to_tt(bestScore, ply), staticEval, DEPTH_QS,
                      bestScore >= beta ? BOUND_LOWER : BOUND_UPPER, PvNode, bestMove);
    return bestScore;
}

void Worker::report(int depth, int alpha, int beta) const {
    if (shared_.silent) return;
    const RootMove& rm      = rootMoves_[0];
    const int       score   = rm.score != -VALUE_INFINITE ? rm.score : rm.prevScore;
    const TimePoint elapsed = std::max<TimePoint>(1, now_ms() - shared_.startTime.load());
    const auto      nodes   = engine_.nodes_searched();

    std::string s = "info depth " + std::to_string(depth) + " seldepth " + std::to_string(rm.seldepth)
                  + " multipv 1 score " + format_score(score);
    if (score >= beta) s += " lowerbound";
    else if (score <= alpha) s += " upperbound";
    if (shared_.showWDL) s += " " + format_wdl(score, pos_.game_ply());
    s += " nodes " + std::to_string(nodes) + " nps " + std::to_string(nodes * 1000 / std::uint64_t(elapsed))
       + " hashfull " + std::to_string(engine_.hashfull()) + " tbhits 0 time " + std::to_string(elapsed) + " pv";
    for (int i = 0; i < rm.pvLen; ++i) s += " " + pos_.move_to_uci(rm.pv[i]);
    io::println(s);
}

void Worker::iterative_deepening() {
    const bool    mainThread = id_ == 0;
    const Limits& lim        = shared_.limits;

    for (rootDepth_ = 1; rootDepth_ < MAX_PLY; ++rootDepth_) {
        if (mainThread && lim.depth && rootDepth_ > lim.depth) break;

        for (int i = 0; i < rootCount_; ++i) {
            rootMoves_[i].prevScore = rootMoves_[i].score != -VALUE_INFINITE ? rootMoves_[i].score
                                                                              : rootMoves_[i].prevScore;
            rootMoves_[i].score = -VALUE_INFINITE;
        }
        seldepth_ = 0;

        // Aspiration windows around the previous iteration's score.
        int       delta = 20, alpha = -VALUE_INFINITE, beta = VALUE_INFINITE;
        const int prev  = rootMoves_[0].prevScore;
        if (rootDepth_ >= 4 && std::abs(prev) < VALUE_MATE_IN_MAX_PLY) {
            alpha = std::max(prev - delta, -VALUE_INFINITE);
            beta  = std::min(prev + delta, VALUE_INFINITE);
        }

        for (;;) {
            const int score = search<Root>(alpha, beta, rootDepth_, 0, false);
            sort_root_moves();
            if (shared_.stop.load(std::memory_order_relaxed)) break;

            if (mainThread && (score <= alpha || score >= beta)
                && now_ms() - shared_.startTime.load() > 3000)
                report(rootDepth_, alpha, beta);

            if (score <= alpha) {
                beta  = (alpha + beta) / 2;
                alpha = std::max(score - delta, -VALUE_INFINITE);
            } else if (score >= beta)
                beta = std::min(score + delta, VALUE_INFINITE);
            else
                break;
            delta += delta / 2;
            if (delta > 1000) alpha = -VALUE_INFINITE, beta = VALUE_INFINITE;
        }

        if (shared_.stop.load(std::memory_order_relaxed)) break;
        completedDepth_ = rootDepth_;

        if (!mainThread) continue;
        report(rootDepth_, -VALUE_INFINITE, VALUE_INFINITE);

        const int best = rootMoves_[0].score;
        if (lim.mate && best >= VALUE_MATE_IN_MAX_PLY && VALUE_MATE - best <= 2 * lim.mate) break;
        if (lim.use_time_management() && !shared_.pondering.load()) {
            const TimePoint elapsed = now_ms() - shared_.startTime.load();
            if (elapsed >= shared_.softTime || (rootCount_ == 1 && rootDepth_ >= 8)) break;
        }
    }
    // Main thread finishing its loop ends the search for everyone (unless
    // pondering/infinite, which Engine::main_thread handles).
}

template int Worker::search<Worker::Root>(int, int, int, int, bool);

// ---------------------------------------------------------------------------
// Engine (thread management, time allocation, bestmove output)
// ---------------------------------------------------------------------------
Engine::Engine() {
    shared_.tt = &tt_;
    tt_.resize(64, 1);
    set_threads(1);
}

Engine::~Engine() {
    stop();
    wait();
}

void Engine::set_threads(int n) {
    wait();
    n = std::clamp(n, 1, 256);
    workers_.clear();
    for (int i = 0; i < n; ++i) workers_.push_back(std::make_unique<Worker>(i, shared_, *this));
}

void Engine::set_hash(std::size_t mb) {
    wait();
    tt_.resize(std::clamp<std::size_t>(mb, 1, 65536), threads());
}

void Engine::new_game() {
    wait();
    tt_.clear(threads());
    for (auto& w : workers_) w->clear();
}

std::uint64_t Engine::nodes_searched() const {
    std::uint64_t n = 0;
    for (const auto& w : workers_) n += w->nodes();
    return n;
}

void Engine::init_time(const Position& pos) {
    const Limits&   lim      = shared_.limits;
    const TimePoint overhead = shared_.moveOverhead;
    shared_.softTime = shared_.hardTime = 0;

    if (lim.movetime) {
        shared_.softTime = shared_.hardTime = std::max<TimePoint>(1, lim.movetime - overhead);
        return;
    }
    if (!lim.use_time_management()) return;

    const Color     us    = pos.side_to_move();
    const TimePoint time  = lim.time[us], inc = lim.inc[us];
    const TimePoint avail = std::max<TimePoint>(1, time - overhead);
    TimePoint       soft, hard;
    if (lim.movestogo == 1) {
        soft = avail / 2;
        hard = avail * 8 / 10;
    } else if (lim.movestogo > 1) {
        const int mtg = std::min(lim.movestogo, 50);
        soft          = avail / mtg + inc * 3 / 4;
        hard          = std::min(soft * 4, avail * 7 / 10);
    } else {
        soft = avail / 25 + inc * 3 / 4;
        hard = std::min(soft * 5, avail * 6 / 10);
    }
    soft = std::min(soft, avail / 2);
    shared_.hardTime = std::max<TimePoint>(1, hard);
    shared_.softTime = std::max<TimePoint>(1, std::min(soft, shared_.hardTime));
}

void Engine::go(const Position& pos, const Limits& limits) {
    wait();
    shared_.limits = limits;
    shared_.startTime.store(now_ms());
    shared_.stop.store(false);
    shared_.pondering.store(limits.ponder);
    init_time(pos);
    tt_.new_search();
    searching_.store(true);
    mainThread_ = std::thread(&Engine::main_thread, this, pos);
}

void Engine::stop() {
    {
        std::lock_guard lock(waitMutex_);
        shared_.stop.store(true);
    }
    waitCv_.notify_all();
}

void Engine::ponderhit() {
    {
        std::lock_guard lock(waitMutex_);
        shared_.startTime.store(now_ms());  // our clock starts now
        shared_.pondering.store(false);
    }
    waitCv_.notify_all();
}

void Engine::wait() {
    if (mainThread_.joinable()) mainThread_.join();
}

void Engine::main_thread(Position pos) {
    for (auto& w : workers_) w->prepare(pos, shared_.limits);
    Worker& main = *workers_[0];

    if (main.root_count() == 0) {
        if (!shared_.silent)
            io::println(std::string("info depth 0 score ") + (pos.in_check() ? "mate 0" : "cp 0"));
    } else {
        std::vector<std::thread> helpers;
        for (std::size_t i = 1; i < workers_.size(); ++i)
            helpers.emplace_back([w = workers_[i].get()] { w->iterative_deepening(); });
        main.iterative_deepening();

        // UCI: never send bestmove while pondering / in infinite mode before stop/ponderhit.
        {
            std::unique_lock lock(waitMutex_);
            waitCv_.wait(lock, [&] {
                return shared_.stop.load() || (!shared_.pondering.load() && !shared_.limits.infinite);
            });
        }
        shared_.stop.store(true);
        for (auto& t : helpers) t.join();
    }

    // Best thread: deepest completed iteration, ties to the main thread (voting comes in Phase 3).
    const Worker* bestW = &main;
    for (const auto& w : workers_)
        if (w->root_count() && w->completed_depth() > bestW->completed_depth()
            && w->best().score > bestW->best().score)
            bestW = w.get();

    lastBest_ = main.root_count() ? bestW->best().move : Move::none();
    if (!shared_.silent) {
        std::string s = "bestmove " + pos.move_to_uci(lastBest_);
        if (main.root_count() && bestW->best().pvLen > 1) {
            s += " ponder ";
            Position tmp = pos;
            tmp.do_move(lastBest_);
            s += tmp.move_to_uci(bestW->best().pv[1]);
        }
        io::println(s);
    }
    searching_.store(false);
}

}  // namespace eng
