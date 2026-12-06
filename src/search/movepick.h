#pragma once
// Staged move picker.
//   main     : TT -> good noisy (SEE) -> killer1 -> killer2 -> countermove -> quiets -> bad noisy
//   evasion  : TT -> all evasions (noisy first, then quiet history)
//   probcut  : TT -> noisy with SEE >= threshold
//   qsearch  : TT (noisy) -> noisy
// Generated moves are legal; TT/killer/counter moves are validated with is_legal().

#include "board/movegen.h"
#include "history.h"

namespace eng {

struct HistoryRefs {
    const ButterflyHistory* main;
    const CaptureHistory*   capture;
    const PieceToHistory*   cont[4];  // continuation histories of plies -1, -2, -3, -4
};

class MovePicker {
public:
    MovePicker(const Position& pos, Move ttMove, const HistoryRefs& h, const Move* killers, Move counter);
    MovePicker(const Position& pos, Move ttMove, const HistoryRefs& h);            // qsearch
    MovePicker(const Position& pos, Move ttMove, int threshold, const HistoryRefs& h);  // probcut

    Move next();
    void skip_quiets() { skipQuiets_ = true; }

private:
    enum Stage : int {
        MAIN_TT, CAPTURE_INIT, GOOD_CAPTURE, KILLER1, KILLER2, COUNTER, QUIET_INIT, QUIET, BAD_CAPTURE,
        EVASION_TT, EVASION_INIT, EVASION,
        PROBCUT_TT, PROBCUT_INIT, PROBCUT,
        QS_TT, QS_INIT, QS_CAPTURE,
        DONE
    };
    struct Scored {
        Move m;
        int  score;
    };

    void   score_noisy(Scored* b, Scored* e) const;
    void   score_quiet(Scored* b, Scored* e) const;
    void   score_evasions(Scored* b, Scored* e) const;
    Scored pick_best();
    bool   is_special(Move m) const {
        return m == ttMove_ || m == refutations_[0] || m == refutations_[1] || m == refutations_[2];
    }

    const Position& pos_;
    HistoryRefs     h_;
    Move            ttMove_;
    Move            refutations_[3];  // killer1, killer2, countermove
    int             stage_;
    int             threshold_  = 0;
    bool            skipQuiets_ = false;
    Scored          moves_[MAX_MOVES];
    Scored *        cur_ = moves_, *end_ = moves_, *endBad_ = moves_;
};

}  // namespace eng
