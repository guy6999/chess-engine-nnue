#pragma once
// Staged move picker.
//   main search : TT move -> noisy (MVV-LVA) -> killer 1 -> killer 2 -> quiets (history)
//   in check    : TT move -> all evasions (captures first, then history)
//   qsearch     : TT move (if noisy) -> noisy
// Moves from the generator are legal; TT/killer moves are validated with is_legal().

#include "board/movegen.h"

namespace eng {

using ButterflyHistory = std::int16_t[COLOR_NB][64][64];

class MovePicker {
public:
    // Main search.
    MovePicker(const Position& pos, Move ttMove, const Move* killers, const ButterflyHistory* hist);
    // Quiescence search.
    MovePicker(const Position& pos, Move ttMove, const ButterflyHistory* hist);

    Move next();

private:
    enum Stage : int {
        MAIN_TT, NOISY_INIT, NOISY, KILLER1, KILLER2, QUIET_INIT, QUIET,
        EVASION_TT, EVASION_INIT, EVASION,
        QS_TT, QS_INIT, QS_NOISY,
        DONE
    };
    struct Scored {
        Move m;
        int  score;
    };

    void score_noisy(Scored* begin, Scored* end);
    void score_quiet(Scored* begin, Scored* end);
    void score_evasions(Scored* begin, Scored* end);
    Move pick_best();
    bool is_special(Move m) const { return m == ttMove_ || m == killers_[0] || m == killers_[1]; }

    const Position&         pos_;
    const ButterflyHistory* hist_;
    Move                    ttMove_;
    Move                    killers_[2];
    int                     stage_;
    Scored                  moves_[MAX_MOVES];
    Scored*                 cur_;
    Scored*                 end_;
};

}  // namespace eng
