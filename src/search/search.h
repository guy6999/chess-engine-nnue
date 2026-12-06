#pragma once
// Search: iterative deepening + aspiration windows + fail-soft PVS + qsearch,
// selectivity (RFP, razoring, NMP w/ verification, ProbCut, IIR, LMP, FP,
// SEE pruning, LMR, singular / negative extensions), history heuristics,
// eval correction history, Syzygy probing, and Lazy SMP with thread voting.
// No heap allocation inside search().

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "board/position.h"
#include "history.h"
#include "movepick.h"
#include "nnue/nnue.h"
#include "tt.h"

namespace eng {

constexpr int VALUE_ZERO            = 0;
constexpr int VALUE_DRAW            = 0;
constexpr int VALUE_MATE            = 32000;
constexpr int VALUE_INFINITE        = 32001;
constexpr int VALUE_NONE            = VALUE_NONE_TT;
constexpr int VALUE_MATE_IN_MAX_PLY = VALUE_MATE - MAX_PLY;
constexpr int VALUE_TB_WIN          = VALUE_MATE_IN_MAX_PLY - 1;
constexpr int VALUE_TB_WIN_IN_MAX_PLY = VALUE_TB_WIN - MAX_PLY;  // |v| >= this: decisive (TB or mate)

constexpr int mate_in(int ply) { return VALUE_MATE - ply; }
constexpr int mated_in(int ply) { return -VALUE_MATE + ply; }
constexpr bool is_decisive(int v) { return v >= VALUE_TB_WIN_IN_MAX_PLY || v <= -VALUE_TB_WIN_IN_MAX_PLY; }

using Clock     = std::chrono::steady_clock;
using TimePoint = std::int64_t;  // milliseconds
inline TimePoint now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
}

struct Limits {
    TimePoint     time[COLOR_NB] = {0, 0};
    TimePoint     inc[COLOR_NB]  = {0, 0};
    TimePoint     movetime       = 0;
    int           movestogo      = 0;
    int           depth          = 0;
    int           mate           = 0;
    std::uint64_t nodes          = 0;
    bool          infinite       = false;
    bool          ponder         = false;
    int           perft          = 0;
    Move          searchmoves[MAX_MOVES];
    int           searchmovesCount = 0;

    bool use_time_management() const { return time[WHITE] || time[BLACK]; }
};

struct RootMove {
    Move          move;
    int           score     = -VALUE_INFINITE;
    int           prevScore = -VALUE_INFINITE;
    int           seldepth  = 0;
    int           tbRank    = 0;
    std::uint64_t effort    = 0;  // nodes spent on this move (time management)
    int           pvLen     = 0;
    Move          pv[MAX_PLY + 1];
};

struct Stack {
    PieceToHistory* contHist;
    Move            currentMove;
    Move            excludedMove;
    Move            killers[2];
    int             ply;
    int             staticEval;
    int             moveCount;
    int             statScore;
    int             doubleExtensions;
    int             cutoffCnt;
    bool            inCheck;
    bool            ttPv;
    bool            ttHit;
};

class Engine;

struct SharedState {
    TranspositionTable*    tt = nullptr;
    std::atomic<bool>      stop{false};
    std::atomic<bool>      pondering{false};
    Limits                 limits;
    std::atomic<TimePoint> startTime{0};
    TimePoint              softTime = 0, hardTime = 0;
    int                    moveOverhead = 30;
    bool                   showWDL      = true;
    bool                   silent       = false;
    int                    tbProbeDepth = 1;
    bool                   rootInTB     = false;
    int                    rootTBScore  = 0;
};

class Worker {
public:
    Worker(int id, SharedState& shared, Engine& engine);

    void clear();  // ucinewgame: all histories & killers
    void prepare(const Position& root, const Limits& limits);
    void iterative_deepening();

    std::uint64_t   nodes() const { return nodes_.load(std::memory_order_relaxed); }
    std::uint64_t   tb_hits() const { return tbHits_.load(std::memory_order_relaxed); }
    const RootMove& best() const { return rootMoves_[0]; }
    int             completed_depth() const { return completedDepth_; }
    int             root_count() const { return rootCount_; }
    void            report(int depth, int alpha, int beta) const;

private:
    enum NodeType { NonPV, PV, Root };

    template<NodeType NT>
    int search(Stack* ss, int alpha, int beta, int depth, bool cutNode);
    template<NodeType NT>
    int qsearch(Stack* ss, int alpha, int beta);

    void      check_time();
    void      update_pv(int ply, Move m);
    void      update_continuation(Stack* ss, Piece pc, Square to, int bonus);
    void      update_quiet_histories(Stack* ss, Move m, int bonus);
    void      update_all_stats(Stack* ss, Move best, int bestScore, int beta, int depth, const Move* quiets,
                               int quietCount, const Move* captures, int captureCount);
    int       corrected_eval(int raw) const;
    void      update_correction(int bestScore, int staticEval, int depth);
    RootMove* find_root_move(Move m);
    void      sort_root_moves(int from);
    int       evaluate();  // NNUE if loaded, else classical; side-to-move centipawns
    void      make_move(Move m) {
        pos_.do_move(m);
        accStack_->push(pos_);
    }
    void      unmake_move(Move m) {
        pos_.undo_move(m);
        accStack_->pop();
    }
    void      make_null() {
        pos_.do_null_move();
        accStack_->push(pos_);
    }
    void      unmake_null() {
        pos_.undo_null_move();
        accStack_->pop();
    }
    void      inc_nodes() { nodes_.store(nodes_.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed); }

    int                        id_;
    SharedState&               shared_;
    Engine&                    engine_;
    Position                   pos_;
    RootMove                   rootMoves_[MAX_MOVES];
    int                        rootCount_      = 0;
    int                        rootDepth_      = 0;
    int                        completedDepth_ = 0;
    int                        seldepth_       = 0;
    int                        nmpMinPly_      = 0;
    std::uint64_t              checkCounter_   = 0;
    std::atomic<std::uint64_t> nodes_{0};
    std::atomic<std::uint64_t> tbHits_{0};

    Stack            stack_[MAX_PLY + 10];
    ButterflyHistory mainHistory_;
    CaptureHistory   captureHistory_;
    CounterMoveTable counterMoves_;
    ContinuationHistory contHistory_;
    PieceToHistory   contSentinel_;  // read-only zero table for missing plies
    std::int16_t     pawnCorr_[COLOR_NB][CORR_HIST_SIZE];
    std::int16_t     nonPawnCorr_[COLOR_NB][COLOR_NB][CORR_HIST_SIZE];
    std::unique_ptr<nnue::AccumulatorStack> accStack_;
    std::unique_ptr<nnue::FinnyTable>       finny_;
    Move             pvTable_[MAX_PLY + 2][MAX_PLY + 2];
    int              pvLen_[MAX_PLY + 2];
};

class Engine {
public:
    Engine();
    ~Engine();

    void set_threads(int n);
    void set_hash(std::size_t mb);
    void new_game();
    void set_move_overhead(int ms) { shared_.moveOverhead = ms; }
    void set_show_wdl(bool b) { shared_.showWDL = b; }
    void set_silent(bool b) { shared_.silent = b; }
    bool set_syzygy_path(const std::string& path);

    void go(const Position& pos, const Limits& limits);  // asynchronous
    void stop();
    void ponderhit();
    void wait();  // block until bestmove printed
    bool searching() const { return searching_.load(); }

    std::uint64_t nodes_searched() const;
    std::uint64_t tb_hits() const;
    int           hashfull() const { return tt_.hashfull(); }
    int           threads() const { return int(workers_.size()); }
    Move          last_best_move() const { return lastBest_; }
    int           last_score() const { return lastScore_; }

private:
    void          main_thread(Position pos);
    void          init_time(const Position& pos);
    const Worker* pick_best_worker() const;

    TranspositionTable                   tt_;
    SharedState                          shared_;
    std::vector<std::unique_ptr<Worker>> workers_;
    std::thread                          mainThread_;
    std::atomic<bool>                    searching_{false};
    std::mutex                           waitMutex_;
    std::condition_variable              waitCv_;
    Move                                 lastBest_  = Move::none();
    int                                  lastScore_ = 0;
};

void        init_search();  // LMR tables
std::string format_score(int v);
std::string format_wdl(int v, int ply);

}  // namespace eng
