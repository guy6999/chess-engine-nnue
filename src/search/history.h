#pragma once
// History tables used for move ordering and LMR. All entries are int16 with
// "gravity" updates: e += bonus - e*|bonus|/Max, which keeps |e| <= Max.

#include <algorithm>
#include <cstdint>
#include <cstdlib>

#include "board/types.h"

namespace eng {

using ButterflyHistory    = std::int16_t[COLOR_NB][64 * 64];
using CaptureHistory      = std::int16_t[PIECE_NB][64][PIECE_TYPE_NB];
using PieceToHistory      = std::int16_t[PIECE_NB][64];
using ContinuationHistory = PieceToHistory[PIECE_NB][64];
using CounterMoveTable    = Move[PIECE_NB][64];

constexpr int HIST_MAX         = 16384;
constexpr int CAPT_HIST_MAX    = 10692;
constexpr int CORR_HIST_SIZE   = 16384;
constexpr int CORR_HIST_SCALE  = 256;
constexpr int CORR_HIST_MAX    = CORR_HIST_SCALE * 64;  // ±64 cp

template<int Max>
inline void gravity(std::int16_t& e, int bonus) {
    bonus = std::clamp(bonus, -Max, Max);
    e     = std::int16_t(e + bonus - e * std::abs(bonus) / Max);
}

inline int from_to(Move m) { return m.from() * 64 + m.to(); }

}  // namespace eng
