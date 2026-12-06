#include "search.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

#include "eval/eval.h"
#include "syzygy.h"
#include "uci/output.h"

namespace eng {

namespace {

int Lmr[64][64];  // base reductions in 1/1024 ply

int value_to_tt(int v, int ply) {
    if (v == VALUE_NONE) return v;
    return v >= VALUE_TB_WIN_IN_MAX_PLY ? v + ply : v <= -VALUE_TB_WIN_IN_MAX_PLY ? v - ply : v;
}

// Mate/TB scores in the TT are relative to the stored node; convert back and
// refuse mates the 50-move rule could prevent.
int value_from_tt(int v, int ply, int r50) {
    if (v == VALUE_NONE) return VALUE_NONE;
    if (v >= VALUE_TB_WIN_IN_MAX_PLY) {
        if (v >= VALUE_MATE_IN_MAX_PLY && VALUE_MATE - v > 99 - r50) return VALUE_TB_WIN_IN_MAX_PLY - 1;
        return v - ply;
    }
    if (v <= -VALUE_TB_WIN_IN_MAX_PLY) {
        if (v <= -VALUE_MATE_IN_MAX_PLY && VALUE_MATE + v > 99 - r50) return -VALUE_TB_WIN_IN_MAX_PLY + 1;
        return v + ply;
    }
    return v;
}

int stat_bonus(int depth) { return std::min(250 * depth - 60, 1700); }
int stat_malus(int depth) { return std::min(280 * depth - 50, 1500); }

int draw_value(std::uint64_t nodes) { return VALUE_DRAW - 1 + int(nodes & 2); }  // avoid 3-fold blindness

}  // namespace

void init_search() {
    for (int d = 1; d < 64; ++d)
        for (int m = 1; m < 64; ++m) Lmr[d][m] = int(1024.0 * (0.77 + std::log(d) * std::log(m) / 2.36));
}

// ---------------------------------------------------------------------------
// Score formatting / WDL model
// ---------------------------------------------------------------------------
std::string format_score(int v) {
    if (std::abs(v) >= VALUE_MATE_IN_MAX_PLY) {
        const int moves = v > 0 ? (VALUE_MATE - v + 1) / 2 : -(VALUE_MATE + v) / 2;
        return "mate " + std::to_string(moves);
    }
    // TB wins are reported as large centipawn scores (no exact mate distance).
    if (std::abs(v) >= VALUE_TB_WIN_IN_MAX_PLY) return "cp " + std::to_string(v > 0 ? 20000 - (VALUE_TB_WIN - v) : -20000 + (VALUE_TB_WIN + v));
    return "cp " + std::to_string(v);
}

std::string format_wdl(int v, int ply) {
    int w, l;
    if (v >= VALUE_TB_WIN_IN_MAX_PLY) w = 1000, l = 0;
    else if (v <= -VALUE_TB_WIN_IN_MAX_PLY) w = 0, l = 1000;
    else {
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
Worker::Worker(int id, SharedState& shared, Engine& engine)
    : id_(id), shared_(shared), engine_(engine), accStack_(std::make_unique<nnue::AccumulatorStack>()),
      finny_(std::make_unique<nnue::FinnyTable>()) {
    clear();
}

int Worker::evaluate() {
    if (eval::insufficient_material(pos_)) return 0;
    int v = nnue::is_loaded() ? accStack_->evaluate(pos_, *finny_) : eval::evaluate(pos_);
    if (nnue::is_loaded()) {
        // Scale by remaining material: simplified positions are judged less decisively.
        const int mat = 450 * popcount(pos_.pieces(KNIGHT, BISHOP)) + 650 * popcount(pos_.pieces(ROOK))
                      + 1250 * popcount(pos_.pieces(QUEEN));
        v = v * (26500 + mat) / 32768;
    }
    v     = v * (200 - pos_.rule50()) / 200;  // drift towards a draw as the 50-move counter rises
    return std::clamp(v, -VALUE_TB_WIN_IN_MAX_PLY + 1, VALUE_TB_WIN_IN_MAX_PLY - 1);
}

void Worker::clear() {
    finny_->reset();
    std::memset(mainHistory_, 0, sizeof(mainHistory_));
    std::memset(captureHistory_, 0, sizeof(captureHistory_));
    std::memset(contHistory_, 0, sizeof(contHistory_));
    std::memset(contSentinel_, 0, sizeof(contSentinel_));
    std::memset(pawnCorr_, 0, sizeof(pawnCorr_));
    std::memset(nonPawnCorr_, 0, sizeof(nonPawnCorr_));
    for (auto& a : counterMoves_)
        for (auto& m : a) m = Move::none();
}

void Worker::prepare(const Position& root, const Limits& limits) {
    pos_       = root;
    rootCount_ = 0;
    for (Move m : MoveList<GEN_ALL>(pos_)) {
        if (limits.searchmovesCount
            && std::find(limits.searchmoves, limits.searchmoves + limits.searchmovesCount, m)
                   == limits.searchmoves + limits.searchmovesCount)
            continue;
        RootMove& rm = rootMoves_[rootCount_++];
        rm.move      = m;
        rm.score = rm.prevScore = -VALUE_INFINITE;
        rm.pv[0]    = m;
        rm.pvLen    = 1;
        rm.seldepth = 0;
        rm.tbRank   = 0;
        rm.effort   = 0;
    }

    // Syzygy root filtering: keep only moves that preserve the best WDL
    // (and, when winning, the fastest DTZ conversions).
    shared_.rootInTB = false;
    if (tb::largest() && rootCount_) {
        tb::RootResult res[MAX_MOVES];
        const int      n = tb::probe_root(pos_, res, MAX_MOVES);
        if (n) {
            int bestWdl = -3;
            for (int i = 0; i < n; ++i) bestWdl = std::max(bestWdl, res[i].wdl);
            int bestDtz = 1 << 30;
            if (bestWdl > 0)
                for (int i = 0; i < n; ++i)
                    if (res[i].wdl == bestWdl) bestDtz = std::min(bestDtz, res[i].dtz);
            int kept = 0;
            for (int i = 0; i < rootCount_; ++i)
                for (int j = 0; j < n; ++j)
                    if (res[j].move == rootMoves_[i].move && res[j].wdl == bestWdl
                        && (bestWdl <= 0 || res[j].dtz == bestDtz))
                        rootMoves_[kept++] = rootMoves_[i];
            if (kept) {
                rootCount_          = kept;
                shared_.rootInTB    = true;
                shared_.rootTBScore = bestWdl > 0 ? VALUE_TB_WIN - 1 : bestWdl < 0 ? -VALUE_TB_WIN + 1 : 0;
                tbHits_.store(1);
            }
        }
    }

    accStack_->reset(pos_);
    finny_->reset();  // the network may have changed since the last search
    nodes_.store(0, std::memory_order_relaxed);
    if (!shared_.rootInTB) tbHits_.store(0);
    completedDepth_ = 0;
    checkCounter_   = 0;
    nmpMinPly_      = 0;

    std::memset(stack_, 0, sizeof(stack_));
    for (int i = 0; i < MAX_PLY + 10; ++i) {
        stack_[i].contHist   = &contSentinel_;
        stack_[i].staticEval = VALUE_NONE;
        stack_[i].ply        = i - 7;
    }
}

RootMove* Worker::find_root_move(Move m) {
    for (int i = 0; i < rootCount_; ++i)
        if (rootMoves_[i].move == m) return &rootMoves_[i];
    return nullptr;
}

void Worker::sort_root_moves(int from) {
    // Stable insertion sort (no allocation), descending by (score, prevScore).
    for (int i = from + 1; i < rootCount_; ++i) {
        RootMove tmp = rootMoves_[i];
        int      j   = i - 1;
        while (j >= from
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

// --- histories ----------------------------------------------------------------
void Worker::update_continuation(Stack* ss, Piece pc, Square to, int bonus) {
    for (int i : {1, 2, 4}) {
        if (ss->inCheck && i > 2) break;
        if ((ss - i)->currentMove.is_ok()) gravity<HIST_MAX>((*(ss - i)->contHist)[pc][to], bonus);
    }
}

void Worker::update_quiet_histories(Stack* ss, Move m, int bonus) {
    const Color us = pos_.side_to_move();
    gravity<HIST_MAX>(mainHistory_[us][from_to(m)], bonus);
    update_continuation(ss, pos_.moved_piece(m), m.to(), bonus);
}

void Worker::update_all_stats(Stack* ss, Move best, int bestScore, int beta, int depth, const Move* quiets,
                              int quietCount, const Move* captures, int captureCount) {
    const int bonus = stat_bonus(depth + (bestScore > beta + 100));
    const int malus = stat_malus(depth);

    if (!pos_.is_noisy(best)) {
        update_quiet_histories(ss, best, bonus);
        for (int i = 0; i < quietCount; ++i) update_quiet_histories(ss, quiets[i], -malus);

        if (ss->killers[0] != best) {
            ss->killers[1] = ss->killers[0];
            ss->killers[0] = best;
        }
        if ((ss - 1)->currentMove.is_ok()) {
            const Square prevSq = (ss - 1)->currentMove.to();
            const Piece  prevPc = pos_.piece_on(prevSq);
            if (prevPc != NO_PIECE) counterMoves_[prevPc][prevSq] = best;
        }
    } else {
        const PieceType victim = best.type() == EN_PASSANT ? PAWN : type_of(pos_.piece_on(best.to()));
        if (victim != NO_PIECE_TYPE)
            gravity<CAPT_HIST_MAX>(captureHistory_[pos_.moved_piece(best)][best.to()][victim], bonus);
    }
    for (int i = 0; i < captureCount; ++i) {
        const Move      m      = captures[i];
        const PieceType victim = m.type() == EN_PASSANT ? PAWN : type_of(pos_.piece_on(m.to()));
        if (victim != NO_PIECE_TYPE)
            gravity<CAPT_HIST_MAX>(captureHistory_[pos_.moved_piece(m)][m.to()][victim], -malus);
    }
}

// --- correction history -------------------------------------------------------
int Worker::corrected_eval(int raw) const {
    const Color us   = pos_.side_to_move();
    const int   pawn = pawnCorr_[us][pos_.pawn_key() % CORR_HIST_SIZE];
    const int   npW  = nonPawnCorr_[us][WHITE][pos_.non_pawn_key(WHITE) % CORR_HIST_SIZE];
    const int   npB  = nonPawnCorr_[us][BLACK][pos_.non_pawn_key(BLACK) % CORR_HIST_SIZE];
    const int   v    = raw + (pawn + (npW + npB) / 2) / CORR_HIST_SCALE;
    return std::clamp(v, -VALUE_TB_WIN_IN_MAX_PLY + 1, VALUE_TB_WIN_IN_MAX_PLY - 1);
}

void Worker::update_correction(int bestScore, int staticEval, int depth) {
    const Color us     = pos_.side_to_move();
    const int   diff   = std::clamp((bestScore - staticEval) * CORR_HIST_SCALE, -CORR_HIST_MAX, CORR_HIST_MAX);
    const int   weight = std::min(depth + 1, 16);
    auto        upd    = [&](std::int16_t& e) {
        const int v = (e * (256 - weight) + diff * weight) / 256;
        e           = std::int16_t(std::clamp(v, -CORR_HIST_MAX, CORR_HIST_MAX));
    };
    upd(pawnCorr_[us][pos_.pawn_key() % CORR_HIST_SIZE]);
    upd(nonPawnCorr_[us][WHITE][pos_.non_pawn_key(WHITE) % CORR_HIST_SIZE]);
    upd(nonPawnCorr_[us][BLACK][pos_.non_pawn_key(BLACK) % CORR_HIST_SIZE]);
}

// ---------------------------------------------------------------------------
// Main search
// ---------------------------------------------------------------------------
template<Worker::NodeType NT>
int Worker::search(Stack* ss, int alpha, int beta, int depth, bool cutNode) {
    constexpr bool PvNode   = NT != NonPV;
    constexpr bool rootNode = NT == Root;

    if (depth <= 0) return qsearch<PvNode ? PV : NonPV>(ss, alpha, beta);
    depth = std::min(depth, MAX_PLY - 1);

    const int ply = ss->ply;
    pvLen_[ply]   = ply;
    if (id_ == 0) check_time();
    if (shared_.stop.load(std::memory_order_relaxed)) return 0;
    if (PvNode && ply + 1 > seldepth_) seldepth_ = ply + 1;

    const Color us       = pos_.side_to_move();
    const bool  inCheck  = pos_.in_check();
    const Move  excluded = ss->excludedMove;
    ss->inCheck          = inCheck;
    ss->moveCount        = 0;
    (ss + 1)->excludedMove = Move::none();
    (ss + 2)->killers[0] = (ss + 2)->killers[1] = Move::none();
    (ss + 2)->cutoffCnt  = 0;

    if constexpr (!rootNode) {
        if (pos_.is_draw(ply)) return draw_value(nodes());
        if (ply >= MAX_PLY - 4) return inCheck ? VALUE_DRAW : corrected_eval(evaluate());
        // Mate distance pruning
        alpha = std::max(mated_in(ply), alpha);
        beta  = std::min(mate_in(ply + 1), beta);
        if (alpha >= beta) return alpha;
    }

    // --- Transposition table -------------------------------------------------
    const Key  key = pos_.key();
    TTData     tte{};
    const bool ttHit   = !excluded && shared_.tt->probe(key, tte);
    const int  ttScore = ttHit ? value_from_tt(tte.score, ply, pos_.rule50()) : VALUE_NONE;
    const Move ttMove  = rootNode ? rootMoves_[0].move : ttHit ? tte.move : Move::none();
    const bool ttNoisy = ttMove && pos_.is_noisy(ttMove);
    ss->ttHit          = ttHit;
    if (!excluded) ss->ttPv = PvNode || (ttHit && tte.pv);

    if (!PvNode && !excluded && ttHit && tte.depth >= depth && ttScore != VALUE_NONE && pos_.rule50() < 90
        && (tte.bound & (ttScore >= beta ? BOUND_LOWER : BOUND_UPPER))) {
        // Reward a quiet TT move that still produces a cutoff.
        if (ttMove && ttScore >= beta && !ttNoisy && pos_.is_legal(ttMove))
            update_quiet_histories(ss, ttMove, stat_bonus(depth));
        return ttScore;
    }

    // --- Syzygy WDL probe ---------------------------------------------------------
    int bestScore = -VALUE_INFINITE, maxValue = VALUE_INFINITE;
    if (!rootNode && !excluded && tb::largest() && !shared_.rootInTB && depth >= shared_.tbProbeDepth
        && pos_.rule50() == 0 && !pos_.castling_rights() && popcount(pos_.pieces()) <= tb::largest()) {
        const int wdl = tb::probe_wdl(pos_);
        if (wdl != tb::FAILED) {
            tbHits_.store(tbHits_.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
            const int   value = wdl < -1 ? -VALUE_TB_WIN + ply : wdl > 1 ? VALUE_TB_WIN - ply : VALUE_DRAW + 2 * wdl;
            const Bound b     = wdl < -1 ? BOUND_UPPER : wdl > 1 ? BOUND_LOWER : BOUND_EXACT;
            if (b == BOUND_EXACT || (b == BOUND_LOWER ? value >= beta : value <= alpha)) {
                shared_.tt->store(key, value_to_tt(value, ply), VALUE_NONE, std::min(MAX_PLY - 1, depth + 6), b,
                                  ss->ttPv, Move::none());
                return value;
            }
            if (PvNode) {
                if (b == BOUND_LOWER) bestScore = value, alpha = std::max(alpha, bestScore);
                else maxValue = value;
            }
        }
    }

    // --- Static evaluation ----------------------------------------------------------
    int rawEval = VALUE_NONE, eval = VALUE_NONE;
    if (inCheck) {
        ss->staticEval = VALUE_NONE;
    } else if (excluded) {
        eval = ss->staticEval;  // computed by the enclosing (non-excluded) call at this ply
    } else {
        rawEval = ttHit && tte.eval != VALUE_NONE ? tte.eval : evaluate();
        if (!ttHit)
            shared_.tt->store(key, VALUE_NONE, rawEval, DEPTH_OFFSET + 1, BOUND_NONE, ss->ttPv, Move::none());
        ss->staticEval = eval = corrected_eval(rawEval);
        if (ttScore != VALUE_NONE && (tte.bound & (ttScore > eval ? BOUND_LOWER : BOUND_UPPER))) eval = ttScore;
    }

    const int  prevEval  = (ss - 2)->staticEval != VALUE_NONE ? (ss - 2)->staticEval : (ss - 4)->staticEval;
    const bool improving = !inCheck && prevEval != VALUE_NONE && ss->staticEval > prevEval;

    // --- Internal iterative reductions ---------------------------------------------
    if (!rootNode && (PvNode || cutNode) && depth >= 4 && !ttMove) --depth;

    // --- Node-level pruning --------------------------------------------------------
    if (!PvNode && !inCheck && !excluded) {
        // Razoring: hopeless positions drop straight into qsearch.
        if (depth <= 3 && eval + 300 + 250 * depth * depth < alpha) {
            const int v = qsearch<NonPV>(ss, alpha - 1, alpha);
            if (v < alpha && !is_decisive(v)) return v;
        }

        // Reverse futility pruning (static null move).
        if (depth <= 8 && eval - 80 * (depth - improving) >= beta && eval < VALUE_TB_WIN_IN_MAX_PLY
            && !is_decisive(beta))
            return (eval + beta) / 2;

        // Null move pruning with verification at high depth.
        if ((ss - 1)->currentMove != Move::null() && eval >= beta && ss->staticEval >= beta - 20 * depth + 160
            && pos_.has_non_pawn_material(us) && ply >= nmpMinPly_ && !is_decisive(beta)) {
            const int R = 4 + depth / 3 + std::min((eval - beta) / 200, 3);
            ss->currentMove = Move::null();
            ss->contHist    = &contSentinel_;
            make_null();
            inc_nodes();
            int nullValue = -search<NonPV>(ss + 1, -beta, -beta + 1, depth - R, !cutNode);
            unmake_null();
            if (shared_.stop.load(std::memory_order_relaxed)) return 0;

            if (nullValue >= beta && !is_decisive(nullValue)) {
                if (nmpMinPly_ || depth < 14) return nullValue;
                nmpMinPly_  = ply + 3 * (depth - R) / 4;  // disable NMP in the verification subtree
                const int v = search<NonPV>(ss, beta - 1, beta, depth - R, false);
                nmpMinPly_  = 0;
                if (v >= beta) return nullValue;
            }
        }

        // ProbCut: a good capture that beats beta by a margin at reduced depth.
        const int probBeta = beta + 200 - 50 * improving;
        if (depth > 4 && !is_decisive(beta)
            && !(ttHit && tte.depth >= depth - 3 && ttScore != VALUE_NONE && ttScore < probBeta)) {
            const HistoryRefs h{&mainHistory_, &captureHistory_,
                                {(ss - 1)->contHist, (ss - 2)->contHist, (ss - 3)->contHist, (ss - 4)->contHist}};
            MovePicker        mp(pos_, ttMove, probBeta - ss->staticEval, h);
            Move              m;
            while ((m = mp.next())) {
                ss->currentMove = m;
                ss->contHist    = &contHistory_[pos_.moved_piece(m)][m.to()];
                make_move(m);
                inc_nodes();
                int v = -qsearch<NonPV>(ss + 1, -probBeta, -probBeta + 1);
                if (v >= probBeta) v = -search<NonPV>(ss + 1, -probBeta, -probBeta + 1, depth - 4, !cutNode);
                unmake_move(m);
                if (shared_.stop.load(std::memory_order_relaxed)) return 0;
                if (v >= probBeta) {
                    shared_.tt->store(key, value_to_tt(v, ply), rawEval, depth - 3, BOUND_LOWER, ss->ttPv, m);
                    return is_decisive(v) ? v : v - (probBeta - beta);
                }
            }
        }
    }

    // --- Move loop ------------------------------------------------------------------
    const HistoryRefs h{&mainHistory_, &captureHistory_,
                        {(ss - 1)->contHist, (ss - 2)->contHist, (ss - 3)->contHist, (ss - 4)->contHist}};
    Move counter = Move::none();
    if ((ss - 1)->currentMove.is_ok()) {
        const Square prevSq = (ss - 1)->currentMove.to();
        const Piece  prevPc = pos_.piece_on(prevSq);
        if (prevPc != NO_PIECE) counter = counterMoves_[prevPc][prevSq];
    }
    MovePicker mp(pos_, ttMove, h, ss->killers, counter);

    Move quiets[64], captures[32];
    int  quietCount = 0, captureCount = 0, moveCount = 0;
    Move bestMove = Move::none();
    Move m;

    while ((m = mp.next())) {
        if (m == excluded) continue;
        if (rootNode && !find_root_move(m)) continue;
        ss->moveCount = ++moveCount;

        const bool  noisy      = pos_.is_noisy(m);
        const Piece movedPiece = pos_.moved_piece(m);
        int         newDepth   = depth - 1;
        int         extension  = 0;

        // --- Move-level pruning -------------------------------------------------
        if (!rootNode && pos_.has_non_pawn_material(us) && bestScore > -VALUE_TB_WIN_IN_MAX_PLY) {
            const int lmrDepth = newDepth - Lmr[std::min(depth, 63)][std::min(moveCount, 63)] / 1024;
            if (!noisy) {
                // Late move pruning
                if (moveCount >= (3 + depth * depth) / (2 - improving)) {
                    mp.skip_quiets();
                    continue;
                }
                const int hist = mainHistory_[us][from_to(m)] + (*h.cont[0])[movedPiece][m.to()]
                               + (*h.cont[1])[movedPiece][m.to()];
                // Continuation-history pruning
                if (lmrDepth < 4 && hist < -3500 * depth) continue;
                // Futility pruning
                if (!inCheck && lmrDepth < 10 && ss->staticEval + 110 + 120 * std::max(lmrDepth, 0) <= alpha)
                    continue;
                // SEE pruning for quiets
                if (!pos_.see_ge(m, -25 * std::max(lmrDepth, 0) * std::max(lmrDepth, 0))) continue;
            } else {
                // SEE pruning for captures
                if (depth <= 8 && !pos_.see_ge(m, -100 * depth)) continue;
            }
        }

        // --- Singular extensions ------------------------------------------------
        if (!rootNode && m == ttMove && !excluded && depth >= 6 && ply < 2 * rootDepth_
            && ttScore != VALUE_NONE && !is_decisive(ttScore) && (tte.bound & BOUND_LOWER)
            && tte.depth >= depth - 3) {
            const int singularBeta  = ttScore - depth * (1 + (ss->ttPv && !PvNode));
            const int singularDepth = (depth - 1) / 2;
            ss->excludedMove        = m;
            const int v             = search<NonPV>(ss, singularBeta - 1, singularBeta, singularDepth, cutNode);
            ss->excludedMove        = Move::none();
            ss->moveCount           = moveCount;  // the nested search reused this frame
            if (shared_.stop.load(std::memory_order_relaxed)) return 0;

            if (v < singularBeta) {
                extension = 1;
                if (!PvNode && v < singularBeta - 25 && ss->doubleExtensions <= 8) extension = 2;
            } else if (v >= beta && !is_decisive(v))
                return v;  // multi-cut: several moves beat beta
            else if (ttScore >= beta)
                extension = -2 + PvNode;
            else if (cutNode)
                extension = -1;
        }
        ss->doubleExtensions = (ss - 1)->doubleExtensions + (extension >= 2);

        ss->currentMove = m;
        ss->contHist    = &contHistory_[movedPiece][m.to()];
        const std::uint64_t nodesBefore = nodes();

        make_move(m);
        inc_nodes();
        const bool givesCheck = pos_.in_check();
        if (givesCheck && extension == 0 && ply < 2 * rootDepth_) extension = 1;  // check extension
        newDepth += extension;

        ss->statScore = noisy ? 0
                              : 2 * mainHistory_[us][from_to(m)] + (*h.cont[0])[movedPiece][m.to()]
                                    + (*h.cont[1])[movedPiece][m.to()] + (*h.cont[3])[movedPiece][m.to()] - 4000;

        int score = -VALUE_INFINITE;

        // --- Late move reductions -----------------------------------------------------
        if (depth >= 2 && moveCount > 1 + rootNode) {
            int r = Lmr[std::min(depth, 63)][std::min(moveCount, 63)];
            r += !improving * 512;
            r += cutNode * 1536;
            r -= ss->ttPv * 1024;
            r -= PvNode * 512;
            r -= givesCheck * 1024;
            r += (ttNoisy && !noisy) * 512;
            r -= noisy * 512;
            r += ((ss + 1)->cutoffCnt > 3) * 1024;
            r -= ss->statScore * 1024 / 9000;

            const int d = std::clamp(newDepth - r / 1024, 1, newDepth + 1);
            score       = -search<NonPV>(ss + 1, -alpha - 1, -alpha, d, true);

            if (score > alpha && d < newDepth) {
                const bool doDeeper    = score > bestScore + 50 + 2 * newDepth;
                const bool doShallower = score < bestScore + 8;
                newDepth += doDeeper - doShallower;
                if (newDepth > d) score = -search<NonPV>(ss + 1, -alpha - 1, -alpha, newDepth, !cutNode);
                if (!noisy) update_continuation(ss, movedPiece, m.to(), score > alpha ? stat_bonus(newDepth) : -stat_malus(newDepth));
            }
        } else if (!PvNode || moveCount > 1)
            score = -search<NonPV>(ss + 1, -alpha - 1, -alpha, newDepth, !cutNode);

        if (PvNode && (moveCount == 1 || (score > alpha && score < beta)))
            score = -search<PV>(ss + 1, -beta, -alpha, newDepth, false);

        unmake_move(m);
        if (shared_.stop.load(std::memory_order_relaxed)) return 0;

        if constexpr (rootNode) {
            RootMove* rm = find_root_move(m);
            rm->effort += nodes() - nodesBefore;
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
                if (score >= beta) {
                    ss->cutoffCnt += 1;
                    break;
                }
                alpha = score;
            }
        }

        if (m != bestMove) {
            if (!noisy && quietCount < 64) quiets[quietCount++] = m;
            else if (noisy && captureCount < 32) captures[captureCount++] = m;
        }
    }

    if (!moveCount) return excluded ? alpha : inCheck ? mated_in(ply) : VALUE_DRAW;

    if (bestMove) {
        if (bestScore >= beta)
            update_all_stats(ss, bestMove, bestScore, beta, depth, quiets, quietCount, captures, captureCount);
    } else if ((ss - 1)->currentMove.is_ok() && pos_.captured_piece() == NO_PIECE) {
        // Fail low: reward the opponent's quiet move that refuted us.
        const Square prevSq = (ss - 1)->currentMove.to();
        const Piece  prevPc = pos_.piece_on(prevSq);
        if (prevPc != NO_PIECE) update_continuation(ss - 1, prevPc, prevSq, stat_bonus(depth));
    }

    if (PvNode) bestScore = std::min(bestScore, maxValue);

    const Bound bound = bestScore >= beta ? BOUND_LOWER : (PvNode && bestMove) ? BOUND_EXACT : BOUND_UPPER;

    // Learn the static-eval error from quiet (non-tactical) results.
    if (!inCheck && !excluded && (!bestMove || !pos_.is_noisy(bestMove))
        && !(bound == BOUND_LOWER && bestScore <= ss->staticEval)
        && !(bound == BOUND_UPPER && bestScore >= ss->staticEval) && !is_decisive(bestScore))
        update_correction(bestScore, ss->staticEval, depth);

    if (!excluded)
        shared_.tt->store(key, value_to_tt(bestScore, ply), rawEval, depth, bound, ss->ttPv, bestMove);
    return bestScore;
}

// ---------------------------------------------------------------------------
// Quiescence search
// ---------------------------------------------------------------------------
template<Worker::NodeType NT>
int Worker::qsearch(Stack* ss, int alpha, int beta) {
    constexpr bool PvNode = NT == PV;

    const int ply = ss->ply;
    pvLen_[ply]   = ply;
    if (id_ == 0) check_time();
    if (shared_.stop.load(std::memory_order_relaxed)) return 0;
    if (PvNode && ply + 1 > seldepth_) seldepth_ = ply + 1;

    if (pos_.is_draw(ply)) return draw_value(nodes());
    const bool inCheck = pos_.in_check();
    ss->inCheck        = inCheck;
    if (ply >= MAX_PLY - 4) return inCheck ? VALUE_DRAW : corrected_eval(evaluate());

    const Key  key = pos_.key();
    TTData     tte{};
    const bool ttHit   = shared_.tt->probe(key, tte);
    const int  ttScore = ttHit ? value_from_tt(tte.score, ply, pos_.rule50()) : VALUE_NONE;
    const bool ttPv    = ttHit && tte.pv;

    if (!PvNode && ttHit && ttScore != VALUE_NONE && (tte.bound & (ttScore >= beta ? BOUND_LOWER : BOUND_UPPER)))
        return ttScore;

    int bestScore, rawEval = VALUE_NONE, futilityBase = -VALUE_INFINITE;
    if (inCheck) {
        bestScore = -VALUE_INFINITE;
        ss->staticEval = VALUE_NONE;
    } else {
        rawEval        = ttHit && tte.eval != VALUE_NONE ? tte.eval : evaluate();
        ss->staticEval = bestScore = corrected_eval(rawEval);
        if (ttScore != VALUE_NONE && (tte.bound & (ttScore > bestScore ? BOUND_LOWER : BOUND_UPPER)))
            bestScore = ttScore;
        if (bestScore >= beta) {  // stand pat
            if (!ttHit)
                shared_.tt->store(key, value_to_tt(bestScore, ply), rawEval, DEPTH_QS, BOUND_LOWER, false,
                                  Move::none());
            return is_decisive(bestScore) ? bestScore : (bestScore + beta) / 2;
        }
        alpha        = std::max(alpha, bestScore);
        futilityBase = ss->staticEval + 180;
    }

    const HistoryRefs h{&mainHistory_, &captureHistory_,
                        {(ss - 1)->contHist, (ss - 2)->contHist, (ss - 3)->contHist, (ss - 4)->contHist}};
    MovePicker mp(pos_, ttHit ? tte.move : Move::none(), h);
    Move       bestMove  = Move::none();
    int        moveCount = 0;
    Move       m;

    while ((m = mp.next())) {
        ++moveCount;
        if (!inCheck && m.type() == PROMOTION && m.promotion_type() != QUEEN) continue;

        if (bestScore > -VALUE_TB_WIN_IN_MAX_PLY && pos_.has_non_pawn_material(pos_.side_to_move())) {
            if (!inCheck && m.type() != PROMOTION) {
                // Delta / futility pruning
                const PieceType victim = m.type() == EN_PASSANT ? PAWN : type_of(pos_.piece_on(m.to()));
                const int futilityValue = futilityBase + (victim == NO_PIECE_TYPE ? 0 : SeeValue[victim]);
                if (futilityValue <= alpha) {
                    bestScore = std::max(bestScore, futilityValue);
                    continue;
                }
                if (futilityBase <= alpha && !pos_.see_ge(m, 1)) {
                    bestScore = std::max(bestScore, futilityBase);
                    continue;
                }
            }
            // Quiet evasions beyond the first couple are rarely useful.
            if (inCheck && moveCount > 2 && !pos_.is_noisy(m)) continue;
            // SEE pruning
            if (!pos_.see_ge(m, -80)) continue;
        }

        ss->currentMove = m;
        ss->contHist    = &contHistory_[pos_.moved_piece(m)][m.to()];
        make_move(m);
        inc_nodes();
        const int score = -qsearch<NT>(ss + 1, -beta, -alpha);
        unmake_move(m);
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

    if (inCheck && bestScore == -VALUE_INFINITE) return mated_in(ply);

    if (!is_decisive(bestScore) && bestScore >= beta) bestScore = (3 * bestScore + beta) / 4;

    shared_.tt->store(key, value_to_tt(bestScore, ply), rawEval, DEPTH_QS,
                      bestScore >= beta ? BOUND_LOWER : BOUND_UPPER, ttPv, bestMove);
    return bestScore;
}

// ---------------------------------------------------------------------------
// Reporting & iterative deepening
// ---------------------------------------------------------------------------
void Worker::report(int depth, int alpha, int beta) const {
    if (shared_.silent) return;
    const RootMove& rm    = rootMoves_[0];
    int             score = rm.score != -VALUE_INFINITE ? rm.score : rm.prevScore;
    if (shared_.rootInTB && !is_decisive(score)) score = shared_.rootTBScore;
    const TimePoint elapsed = std::max<TimePoint>(1, now_ms() - shared_.startTime.load());
    const auto      nodes   = engine_.nodes_searched();

    std::string s = "info depth " + std::to_string(depth) + " seldepth " + std::to_string(rm.seldepth)
                  + " multipv 1 score " + format_score(score);
    if (score >= beta) s += " lowerbound";
    else if (score <= alpha) s += " upperbound";
    if (shared_.showWDL) s += " " + format_wdl(score, pos_.game_ply());
    s += " nodes " + std::to_string(nodes) + " nps " + std::to_string(nodes * 1000 / std::uint64_t(elapsed))
       + " hashfull " + std::to_string(engine_.hashfull()) + " tbhits " + std::to_string(engine_.tb_hits())
       + " time " + std::to_string(elapsed) + " pv";
    for (int i = 0; i < rm.pvLen; ++i) s += " " + pos_.move_to_uci(rm.pv[i]);
    io::println(s);
}

void Worker::iterative_deepening() {
    const bool    mainThread = id_ == 0;
    const Limits& lim        = shared_.limits;
    Stack*        ss         = stack_ + 7;
    Move          lastBest   = Move::none();
    int           stability  = 0;
    int           lastScore  = VALUE_NONE;

    for (rootDepth_ = 1; rootDepth_ < MAX_PLY - 8; ++rootDepth_) {
        if (mainThread && lim.depth && rootDepth_ > lim.depth) break;

        for (int i = 0; i < rootCount_; ++i) {
            rootMoves_[i].prevScore = rootMoves_[i].score != -VALUE_INFINITE ? rootMoves_[i].score
                                                                              : rootMoves_[i].prevScore;
            rootMoves_[i].score = -VALUE_INFINITE;
        }
        seldepth_ = 0;

        // Aspiration windows around the previous iteration's score.
        int       delta = 15, alpha = -VALUE_INFINITE, beta = VALUE_INFINITE;
        const int prev  = rootMoves_[0].prevScore;
        if (rootDepth_ >= 4 && !is_decisive(prev) && prev != -VALUE_INFINITE) {
            delta = 12 + prev * prev / 12000;
            alpha = std::max(prev - delta, -VALUE_INFINITE);
            beta  = std::min(prev + delta, VALUE_INFINITE);
        }

        int failHighCnt = 0;
        for (;;) {
            const int d     = std::max(1, rootDepth_ - failHighCnt);
            const int score = search<Root>(ss, alpha, beta, d, false);
            sort_root_moves(0);
            if (shared_.stop.load(std::memory_order_relaxed)) break;

            if (mainThread && (score <= alpha || score >= beta) && now_ms() - shared_.startTime.load() > 3000)
                report(rootDepth_, alpha, beta);

            if (score <= alpha) {
                beta        = (alpha + beta) / 2;
                alpha       = std::max(score - delta, -VALUE_INFINITE);
                failHighCnt = 0;
            } else if (score >= beta) {
                beta = std::min(score + delta, VALUE_INFINITE);
                ++failHighCnt;
            } else
                break;
            delta += delta / 2;
            if (delta > 1500) alpha = -VALUE_INFINITE, beta = VALUE_INFINITE;
        }

        if (shared_.stop.load(std::memory_order_relaxed)) break;
        completedDepth_ = rootDepth_;

        if (!mainThread) continue;
        report(rootDepth_, -VALUE_INFINITE, VALUE_INFINITE);

        const int best = rootMoves_[0].score;
        if (lim.mate && best >= VALUE_MATE_IN_MAX_PLY && VALUE_MATE - best <= 2 * lim.mate) break;

        // --- Time management: scale the soft limit by stability, score trend, node effort.
        if (rootMoves_[0].move == lastBest) ++stability;
        else stability = 0;
        lastBest = rootMoves_[0].move;

        if (lim.use_time_management() && !shared_.pondering.load()) {
            double scale = 1.0;
            if (rootDepth_ >= 6) {
                const double stab = 1.30 - 0.06 * std::min(stability, 10);
                const double drop =
                    lastScore == VALUE_NONE ? 1.0 : std::clamp(1.0 + (lastScore - best) / 150.0, 0.85, 1.45);
                const double frac = double(rootMoves_[0].effort) / double(std::max<std::uint64_t>(1, nodes()));
                const double eff  = std::clamp((1.6 - frac) * 1.1, 0.6, 1.6);
                scale             = stab * drop * eff;
            }
            const TimePoint elapsed = now_ms() - shared_.startTime.load();
            if (elapsed >= TimePoint(double(shared_.softTime) * scale) || (rootCount_ == 1 && rootDepth_ >= 8))
                break;
        }
        lastScore = best;
    }
}

template int Worker::search<Worker::Root>(Stack*, int, int, int, bool);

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

bool Engine::set_syzygy_path(const std::string& path) {
    wait();
    return tb::init(path);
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

std::uint64_t Engine::tb_hits() const {
    std::uint64_t n = 0;
    for (const auto& w : workers_) n += w->tb_hits();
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
        soft          = avail / (mtg + 1) + inc * 3 / 4;
        hard          = std::min(soft * 4, avail * 7 / 10);
    } else {
        soft = avail / 28 + inc * 3 / 4;
        hard = std::min(soft * 5, avail * 6 / 10);
    }
    soft             = std::min(soft, avail / 2);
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

// Lazy SMP thread voting: weight each thread's best move by depth and score.
const Worker* Engine::pick_best_worker() const {
    const Worker* bestW = workers_[0].get();
    if (workers_.size() == 1 || !bestW->root_count()) return bestW;

    int minScore = VALUE_INFINITE;
    for (const auto& w : workers_)
        if (w->completed_depth()) minScore = std::min(minScore, w->best().score);

    Move          moves[256];
    std::int64_t  votes[256];
    int           n = 0;
    for (const auto& w : workers_) {
        if (!w->completed_depth()) continue;
        int i = 0;
        while (i < n && moves[i] != w->best().move) ++i;
        if (i == n) moves[n] = w->best().move, votes[n++] = 0;
        votes[i] += std::int64_t(w->best().score - minScore + 14) * w->completed_depth();
    }
    auto vote_of = [&](const Worker* w) {
        for (int i = 0; i < n; ++i)
            if (moves[i] == w->best().move) return votes[i];
        return std::int64_t(0);
    };
    for (const auto& w : workers_) {
        if (!w->completed_depth()) continue;
        const int bs = bestW->best().score, ws = w->best().score;
        if (is_decisive(bs)) {
            if (ws > bs) bestW = w.get();  // prefer the shortest mate
        } else if (is_decisive(ws) && ws > 0)
            bestW = w.get();
        else if (vote_of(w.get()) > vote_of(bestW))
            bestW = w.get();
    }
    return bestW;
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

    const Worker* bestW = main.root_count() ? pick_best_worker() : &main;
    if (bestW != &main && !shared_.silent) bestW->report(bestW->completed_depth(), -VALUE_INFINITE, VALUE_INFINITE);

    lastBest_  = main.root_count() ? bestW->best().move : Move::none();
    lastScore_ = main.root_count() ? bestW->best().score : 0;
    if (!shared_.silent) {
        std::string s = "bestmove " + pos.move_to_uci(lastBest_);
        if (main.root_count() && bestW->best().pvLen > 1) {
            Position tmp = pos;
            tmp.do_move(lastBest_);
            s += " ponder " + tmp.move_to_uci(bestW->best().pv[1]);
        }
        io::println(s);
    }
    searching_.store(false);
}

}  // namespace eng
