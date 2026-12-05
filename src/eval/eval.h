#pragma once
// Classical placeholder evaluation (tapered PeSTO piece-square tables).
// Replaced by the SIMD NNUE in Phase 4; the interface stays the same.

#include "board/position.h"

namespace eng::eval {

void init();
int  evaluate(const Position& pos);  // centipawns, side-to-move perspective
bool insufficient_material(const Position& pos);

}  // namespace eng::eval
