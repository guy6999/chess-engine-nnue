#pragma once
// Bitboard utilities, leaper attack tables and magic / PEXT slider attacks.

#include <bit>

#include "types.h"

#if defined(USE_PEXT)
#include <immintrin.h>
#endif

namespace eng {

constexpr Bitboard FileABB = 0x0101010101010101ULL;
constexpr Bitboard FileHBB = FileABB << 7;
constexpr Bitboard Rank1BB = 0xFFULL;
constexpr Bitboard Rank2BB = Rank1BB << 8;
constexpr Bitboard Rank3BB = Rank1BB << 16;
constexpr Bitboard Rank4BB = Rank1BB << 24;
constexpr Bitboard Rank5BB = Rank1BB << 32;
constexpr Bitboard Rank6BB = Rank1BB << 40;
constexpr Bitboard Rank7BB = Rank1BB << 48;
constexpr Bitboard Rank8BB = Rank1BB << 56;

constexpr Bitboard sq_bb(Square s) { return 1ULL << s; }
constexpr Bitboard file_bb(Square s) { return FileABB << file_of(s); }
constexpr Bitboard rank_bb(Square s) { return Rank1BB << (8 * rank_of(s)); }

inline int    popcount(Bitboard b) { return std::popcount(b); }
inline Square lsb(Bitboard b) { return std::countr_zero(b); }
inline Square msb(Bitboard b) { return 63 - std::countl_zero(b); }
inline bool   more_than_one(Bitboard b) { return b & (b - 1); }
inline Square pop_lsb(Bitboard& b) {
    const Square s = lsb(b);
    b &= b - 1;
    return s;
}

template<int D>
constexpr Bitboard shift(Bitboard b) {
    if constexpr (D == 8) return b << 8;
    else if constexpr (D == -8) return b >> 8;
    else if constexpr (D == 16) return b << 16;
    else if constexpr (D == -16) return b >> 16;
    else if constexpr (D == 1) return (b & ~FileHBB) << 1;
    else if constexpr (D == -1) return (b & ~FileABB) >> 1;
    else if constexpr (D == 9) return (b & ~FileHBB) << 9;
    else if constexpr (D == 7) return (b & ~FileABB) << 7;
    else if constexpr (D == -7) return (b & ~FileHBB) >> 7;
    else if constexpr (D == -9) return (b & ~FileABB) >> 9;
    else return 0;
}

template<Color C>
constexpr Bitboard pawn_attacks_bb(Bitboard b) {
    return C == WHITE ? shift<7>(b) | shift<9>(b) : shift<-7>(b) | shift<-9>(b);
}

struct Magic {
    Bitboard  mask;
    Bitboard  magic;
    Bitboard* attacks;
    unsigned  shift;

    unsigned index(Bitboard occ) const {
#if defined(USE_PEXT)
        return unsigned(_pext_u64(occ, mask));
#else
        return unsigned(((occ & mask) * magic) >> shift);
#endif
    }
};

extern Magic    RookMagics[64];
extern Magic    BishopMagics[64];
extern Bitboard PawnAttacks[COLOR_NB][64];
extern Bitboard KnightAttacks[64];
extern Bitboard KingAttacks[64];
extern Bitboard BetweenBB[64][64];  // squares strictly between, 0 if not aligned
extern Bitboard LineBB[64][64];     // full line through both squares, 0 if not aligned

void init_bitboards();

template<PieceType Pt>
inline Bitboard attacks_bb(Square s, Bitboard occ) {
    if constexpr (Pt == BISHOP) return BishopMagics[s].attacks[BishopMagics[s].index(occ)];
    else if constexpr (Pt == ROOK) return RookMagics[s].attacks[RookMagics[s].index(occ)];
    else if constexpr (Pt == QUEEN) return attacks_bb<BISHOP>(s, occ) | attacks_bb<ROOK>(s, occ);
    else if constexpr (Pt == KNIGHT) return KnightAttacks[s];
    else if constexpr (Pt == KING) return KingAttacks[s];
    else return 0;
}

inline Bitboard attacks_bb(PieceType pt, Square s, Bitboard occ) {
    switch (pt) {
    case BISHOP: return attacks_bb<BISHOP>(s, occ);
    case ROOK:   return attacks_bb<ROOK>(s, occ);
    case QUEEN:  return attacks_bb<QUEEN>(s, occ);
    case KNIGHT: return KnightAttacks[s];
    case KING:   return KingAttacks[s];
    default:     return 0;
    }
}

}  // namespace eng
