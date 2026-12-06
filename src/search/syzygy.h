#pragma once
// Syzygy tablebase probing (WDL in search, DTZ at the root) via Fathom.
// Compiled only with -DENGINE_WITH_SYZYGY=ON; otherwise every call is a no-op.

#include <string>

#include "board/position.h"

namespace eng::tb {

enum WDL : int { LOSS = -2, BLESSED_LOSS = -1, DRAW = 0, CURSED_WIN = 1, WIN = 2, FAILED = 99 };

bool        available();             // compiled in?
bool        init(const std::string& path);  // returns true if any table was found
int         largest();               // max pieces covered (0 = none)
int         probe_wdl(const Position& pos);  // FAILED if not probe-able

struct RootResult {
    Move move;
    int  wdl;  // WDL enum
    int  dtz;
};
// Probe all root moves. Returns number of results (0 = failed / not a TB position).
int probe_root(const Position& pos, RootResult* out, int maxOut);

}  // namespace eng::tb
