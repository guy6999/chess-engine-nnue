#pragma once
#include "types.h"

namespace eng::Zobrist {

extern Key psq[PIECE_NB][64];
extern Key enpassant[8];
extern Key castling[CASTLING_RIGHT_NB];
extern Key side;

void init();

}  // namespace eng::Zobrist
