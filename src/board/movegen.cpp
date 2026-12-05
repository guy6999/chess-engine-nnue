#include "movegen.h"

namespace eng {

namespace {

template<int D>
inline Move* add_from_shift(Bitboard targets, Move* list) {
    while (targets) {
        const Square to = pop_lsb(targets);
        *list++         = Move(to - D, to);
    }
    return list;
}

template<GenType T, int D>
inline Move* add_promotions_shift(Bitboard targets, Move* list) {
    while (targets) {
        const Square to = pop_lsb(targets), from = to - D;
        *list++ = Move::make<PROMOTION>(from, to, QUEEN);
        *list++ = Move::make<PROMOTION>(from, to, KNIGHT);
        *list++ = Move::make<PROMOTION>(from, to, ROOK);
        *list++ = Move::make<PROMOTION>(from, to, BISHOP);
    }
    return list;
}

inline Move* add_promotions(Square from, Square to, Move* list) {
    *list++ = Move::make<PROMOTION>(from, to, QUEEN);
    *list++ = Move::make<PROMOTION>(from, to, KNIGHT);
    *list++ = Move::make<PROMOTION>(from, to, ROOK);
    *list++ = Move::make<PROMOTION>(from, to, BISHOP);
    return list;
}

template<Color Us, GenType T>
Move* gen_pawns(const Position& pos, Move* list, Bitboard target, Bitboard pinned, Square ksq) {
    constexpr Color    Them     = ~Us;
    constexpr int      Up       = Us == WHITE ? 8 : -8;
    constexpr int      UpLeft   = Us == WHITE ? 7 : -9;
    constexpr int      UpRight  = Us == WHITE ? 9 : -7;
    constexpr Bitboard Rank7    = Us == WHITE ? Rank7BB : Rank2BB;
    constexpr Bitboard Rank3    = Us == WHITE ? Rank3BB : Rank6BB;
    constexpr Bitboard StartRk  = Us == WHITE ? Rank2BB : Rank7BB;

    const Bitboard occ     = pos.pieces();
    const Bitboard emptyBB = ~occ;
    const Bitboard theirs  = pos.pieces(Them);
    const Bitboard capT    = theirs & target;
    const Bitboard pawns   = pos.pieces(Us, PAWN);
    const Bitboard freeP   = pawns & ~pinned;
    const Bitboard normal  = freeP & ~Rank7;
    const Bitboard promo   = freeP & Rank7;

    if constexpr (T != GEN_NOISY) {
        Bitboard b1 = shift<Up>(normal) & emptyBB;
        Bitboard b2 = shift<Up>(b1 & Rank3) & emptyBB & target;
        b1 &= target;
        list = add_from_shift<Up>(b1, list);
        list = add_from_shift<Up + Up>(b2, list);
    }

    if constexpr (T != GEN_QUIET) {
        list = add_from_shift<UpLeft>(shift<UpLeft>(normal) & capT, list);
        list = add_from_shift<UpRight>(shift<UpRight>(normal) & capT, list);

        if (promo) {
            list = add_promotions_shift<T, Up>(shift<Up>(promo) & emptyBB & target, list);
            list = add_promotions_shift<T, UpLeft>(shift<UpLeft>(promo) & capT, list);
            list = add_promotions_shift<T, UpRight>(shift<UpRight>(promo) & capT, list);
        }

        // En passant: rare, verified with an exact discovered-attack test.
        const Square ep = pos.ep_square();
        if (ep != SQ_NONE) {
            Bitboard b = PawnAttacks[Them][ep] & pawns;
            const Square capsq = ep - Up;
            while (b) {
                const Square   from = pop_lsb(b);
                const Bitboard occ2 = (occ ^ sq_bb(from) ^ sq_bb(capsq)) | sq_bb(ep);
                const Bitboard att  = (attacks_bb<ROOK>(ksq, occ2) & pos.pieces(Them, ROOK, QUEEN))
                                   | (attacks_bb<BISHOP>(ksq, occ2) & pos.pieces(Them, BISHOP, QUEEN))
                                   | (KnightAttacks[ksq] & pos.pieces(Them, KNIGHT))
                                   | (PawnAttacks[Us][ksq] & pos.pieces(Them, PAWN) & ~sq_bb(capsq));
                if (!att) *list++ = Move::make<EN_PASSANT>(from, ep);
            }
        }
    }

    // Pinned pawns: may only move along the pin ray.
    Bitboard pp = pawns & pinned;
    while (pp) {
        const Square   from    = pop_lsb(pp);
        const Bitboard line    = LineBB[ksq][from] & target;
        const bool     isPromo = sq_bb(from) & Rank7;
        const Square   to1     = from + Up;
        if (emptyBB & sq_bb(to1)) {
            if (line & sq_bb(to1)) {
                if (isPromo) {
                    if constexpr (T != GEN_QUIET) list = add_promotions(from, to1, list);
                } else if constexpr (T != GEN_NOISY)
                    *list++ = Move(from, to1);
            }
            if constexpr (T != GEN_NOISY) {
                const Square to2 = to1 + Up;
                if ((sq_bb(from) & StartRk) && (emptyBB & sq_bb(to2)) && (line & sq_bb(to2)))
                    *list++ = Move(from, to2);
            }
        }
        if constexpr (T != GEN_QUIET) {
            Bitboard caps = PawnAttacks[Us][from] & capT & line;
            while (caps) {
                const Square to = pop_lsb(caps);
                if (isPromo) list = add_promotions(from, to, list);
                else *list++ = Move(from, to);
            }
        }
    }
    return list;
}

template<PieceType Pt>
inline Move* gen_piece(const Position& pos, Move* list, Color us, Bitboard moveT, Bitboard pinned, Square ksq) {
    const Bitboard occ = pos.pieces();
    Bitboard       b   = pos.pieces(us, Pt);
    if constexpr (Pt == KNIGHT) b &= ~pinned;  // a pinned knight can never move
    while (b) {
        const Square from = pop_lsb(b);
        Bitboard     att  = attacks_bb<Pt>(from, occ) & moveT;
        if (sq_bb(from) & pinned) att &= LineBB[ksq][from];
        while (att) *list++ = Move(from, pop_lsb(att));
    }
    return list;
}

template<Color Us, GenType T>
Move* gen_all(const Position& pos, Move* list) {
    constexpr Color Them = ~Us;
    const Bitboard  occ      = pos.pieces();
    const Bitboard  ours     = pos.pieces(Us);
    const Bitboard  theirs   = pos.pieces(Them);
    const Square    ksq      = pos.king_sq(Us);
    const Bitboard  checkers = pos.checkers();

    // King moves: test destination with the king removed (x-ray through it).
    {
        Bitboard kt = KingAttacks[ksq] & (T == GEN_ALL ? ~ours : T == GEN_NOISY ? theirs : ~occ);
        const Bitboard occNoK = occ ^ sq_bb(ksq);
        while (kt) {
            const Square to = pop_lsb(kt);
            if (!(pos.attackers_to(to, occNoK) & theirs)) *list++ = Move(ksq, to);
        }
    }
    if (more_than_one(checkers)) return list;

    const Bitboard target = checkers ? (BetweenBB[ksq][lsb(checkers)] | checkers) : ~0ULL;

    Bitboard pinned  = 0;
    Bitboard snipers = (attacks_bb<ROOK>(ksq, 0) & pos.pieces(Them, ROOK, QUEEN))
                     | (attacks_bb<BISHOP>(ksq, 0) & pos.pieces(Them, BISHOP, QUEEN));
    while (snipers) {
        const Bitboard b = BetweenBB[ksq][pop_lsb(snipers)] & occ;
        if (b && !more_than_one(b)) pinned |= b & ours;
    }

    const Bitboard moveT = target & (T == GEN_ALL ? ~ours : T == GEN_NOISY ? theirs : ~occ);

    list = gen_pawns<Us, T>(pos, list, target, pinned, ksq);
    list = gen_piece<KNIGHT>(pos, list, Us, moveT, pinned, ksq);
    list = gen_piece<BISHOP>(pos, list, Us, moveT, pinned, ksq);
    list = gen_piece<ROOK>(pos, list, Us, moveT, pinned, ksq);
    list = gen_piece<QUEEN>(pos, list, Us, moveT, pinned, ksq);

    if constexpr (T != GEN_NOISY) {
        if (!checkers && pos.can_castle(Us == WHITE ? WHITE_CASTLING : BLACK_CASTLING)) {
            for (int cr : {Us == WHITE ? WHITE_OO : BLACK_OO, Us == WHITE ? WHITE_OOO : BLACK_OOO}) {
                if (!pos.can_castle(cr) || (pos.castling_path(cr) & occ)) continue;
                const Square   rsq  = pos.castling_rook_square(cr);
                const Square   kto  = relative_square(Us, (cr & KING_SIDE) ? SQ_G1 : SQ_C1);
                const Bitboard occ2 = occ ^ sq_bb(ksq) ^ sq_bb(rsq);
                Bitboard       path = BetweenBB[ksq][kto] | sq_bb(kto);
                bool           ok   = true;
                while (path && ok)
                    if (pos.attackers_to(pop_lsb(path), occ2) & theirs) ok = false;
                if (ok) *list++ = Move::make<CASTLING>(ksq, rsq);
            }
        }
    }
    return list;
}

}  // namespace

template<GenType T>
Move* generate(const Position& pos, Move* list) {
    return pos.side_to_move() == WHITE ? gen_all<WHITE, T>(pos, list) : gen_all<BLACK, T>(pos, list);
}

template Move* generate<GEN_ALL>(const Position&, Move*);
template Move* generate<GEN_NOISY>(const Position&, Move*);
template Move* generate<GEN_QUIET>(const Position&, Move*);

}  // namespace eng
