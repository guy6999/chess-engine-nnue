#pragma once
// Fully legal move generation (check + pin masks; no make/test/unmake filtering).
//   GEN_NOISY : captures, en passant, all promotions
//   GEN_QUIET : everything else (incl. castling)
//   GEN_ALL   : union of the two

#include "position.h"

namespace eng {

enum GenType { GEN_ALL, GEN_NOISY, GEN_QUIET };

template<GenType T>
Move* generate(const Position& pos, Move* list);

template<GenType T>
struct MoveList {
    explicit MoveList(const Position& pos) : last_(generate<T>(pos, moves_)) {}
    const Move* begin() const { return moves_; }
    const Move* end() const { return last_; }
    std::size_t size() const { return std::size_t(last_ - moves_); }
    bool        contains(Move m) const {
        for (Move x : *this)
            if (x == m) return true;
        return false;
    }

private:
    Move  moves_[MAX_MOVES];
    Move* last_;
};

}  // namespace eng
