#pragma once
// Search: iterative deepening + aspiration windows + fail-soft PVS + qsearch,
// Lazy SMP over a shared lockless TT. No heap allocation inside search().

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "board/position.h"
#include "movepick.h"
#include "tt.h"

namespace eng {

constexpr int VALUE_ZERO            = 0;
constexpr int VALUE_DRAW            = 0;
constexpr int VALUE_MATE            = 32000;
constexpr int VALUE_INFINITE        = 32001;
constexpr int VALUE_NONE            = VALUE_NONE_TT;
constexpr int VALUE_MATE_IN_MAX_PLY = VALUE_MATE - MAX_PLY;

constexpr int mate_in(int ply) { return VALUE_MATE - ply; }
constexpr int mated_in(int ply) { return -VALUE_MATE + ply; }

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
    Move move;
    int  score     = -VALUE_INFINITE;
    int  prevScore = -VALUE_INFINITE;
    int  seldepth  = 0;
    int  pvLen     = 0;
    Move pv[MAX_PLY + 1];
};

class Engine;

struct SharedState {
    TranspositionTable*        tt = nullptr;
    std::atomic<bool>          stop{false};
    std::atomic<bool>          pondering{false};
    Limits                     limits;
    std::atomic<TimePoint>     startTime{0};
    TimePoint                  softTime = 0, hardTime = 0;
    int                        moveOverhead = 10;
    bool                       showWDL      = true;
    bool                       silent       = false;
};

class Worker {
public:
    Worker(int id, SharedState& shared, Engine& engine);

    void clear();                 // ucinewgame: histories & killers
    void prepare(const Position& root, const Limits& limits);
    void iterative_deepening();

    std::uint64_t nodes() const { return nodes_.load(std::memory_order_relaxed); }
    const RootMove& best() const { return rootMoves_[0]; }
    int completed_depth() const { return completedDepth_; }
    int root_count() const { return rootCount_; }

private:
    enum NodeType { NonPV, PV, Root };

    template<NodeType NT>
    int search(int alpha, int beta, int depth, int ply, bool cutNode);
    template<NodeType NT>
    int qsearch(int alpha, int beta, int ply);

    void check_time();
    void update_pv(int ply, Move m);
    void update_quiet_stats(int ply, Move best, int depth, const Move* quiets, int quietCount);
    RootMove* find_root_move(Move m);
    void sort_root_moves();
    void report(int depth, int alpha, int beta) const;

    int            id_;
    SharedState&   shared_;
    Engine&        engine_;
    Position       pos_;
    RootMove       rootMoves_[MAX_MOVES];
    int            rootCount_      = 0;
    int            rootDepth_      = 0;
    int            completedDepth_ = 0;
    int            seldepth_       = 0;
    std::uint64_t  checkCounter_   = 0;
    std::atomic<std::uint64_t> nodes_{0};

    ButterflyHistory history_;
    Move             killers_[MAX_PLY + 2][2];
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

    void go(const Position& pos, const Limits& limits);  // asynchronous
    void stop();
    void ponderhit();
    void wait();                                          // block until bestmove printed
    bool searching() const { return searching_.load(); }

    std::uint64_t nodes_searched() const;
    int           hashfull() const { return tt_.hashfull(); }
    int           threads() const { return int(workers_.size()); }
    Move          last_best_move() const { return lastBest_; }

private:
    void main_thread(Position pos);
    void init_time(const Position& pos);

    TranspositionTable                   tt_;
    SharedState                          shared_;
    std::vector<std::unique_ptr<Worker>> workers_;
    std::thread                          mainThread_;
    std::atomic<bool>                    searching_{false};
    std::mutex                           waitMutex_;
    std::condition_variable              waitCv_;
    Move                                 lastBest_ = Move::none();
};

std::string format_score(int v);
std::string format_wdl(int v, int ply);

}  // namespace eng
