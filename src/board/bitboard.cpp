#include "bitboard.h"

#include <initializer_list>

namespace eng {

Magic    RookMagics[64];
Magic    BishopMagics[64];
Bitboard PawnAttacks[COLOR_NB][64];
Bitboard KnightAttacks[64];
Bitboard KingAttacks[64];
Bitboard BetweenBB[64][64];
Bitboard LineBB[64][64];

namespace {

alignas(64) Bitboard RookTable[0x19000];
alignas(64) Bitboard BishopTable[0x1480];

Bitboard sliding_attack(PieceType pt, Square sq, Bitboard occ) {
    static constexpr int RookDirs[4][2]   = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    static constexpr int BishopDirs[4][2] = {{1, 1}, {1, -1}, {-1, 1}, {-1, -1}};
    const auto& dirs = pt == ROOK ? RookDirs : BishopDirs;

    Bitboard att = 0;
    for (const auto& d : dirs) {
        int f = file_of(sq) + d[0], r = rank_of(sq) + d[1];
        while (f >= 0 && f < 8 && r >= 0 && r < 8) {
            const Square s = make_square(f, r);
            att |= sq_bb(s);
            if (occ & sq_bb(s)) break;
            f += d[0];
            r += d[1];
        }
    }
    return att;
}

// xorshift64* PRNG used for deterministic magic search.
struct PRNG {
    std::uint64_t s;
    std::uint64_t rand64() {
        s ^= s >> 12, s ^= s << 25, s ^= s >> 27;
        return s * 2685821657736338717ULL;
    }
    std::uint64_t sparse() { return rand64() & rand64() & rand64(); }
};

// Fancy magic bitboards (or PEXT indexing when BMI2 is enabled).
void init_magics(PieceType pt, Bitboard* table, Magic* magics) {
#if !defined(USE_PEXT)
    static constexpr std::uint64_t Seeds[8] = {728, 10316, 55013, 32803, 12281, 15100, 16645, 255};
    static Bitboard occupancy[4096];
    static int      epoch[4096];
    int             cnt = 0;
#endif
    static Bitboard reference[4096];
    int             size = 0;

    for (Square s = 0; s < 64; ++s) {
        const Bitboard edges = ((Rank1BB | Rank8BB) & ~rank_bb(s)) | ((FileABB | FileHBB) & ~file_bb(s));
        Magic&         m     = magics[s];
        m.mask    = sliding_attack(pt, s, 0) & ~edges;
        m.shift   = 64 - unsigned(popcount(m.mask));
        m.attacks = s == SQ_A1 ? table : magics[s - 1].attacks + size;
        m.magic   = 0;

        size       = 0;
        Bitboard b = 0;
        do {  // Carry-Rippler enumeration of all mask subsets
            reference[size] = sliding_attack(pt, s, b);
#if defined(USE_PEXT)
            (void)reference;
            m.attacks[_pext_u64(b, m.mask)] = reference[size];
#else
            occupancy[size] = b;
#endif
            ++size;
            b = (b - m.mask) & m.mask;
        } while (b);

#if !defined(USE_PEXT)
        PRNG rng{Seeds[rank_of(s)]};
        for (int i = 0; i < size;) {
            for (m.magic = 0; popcount((m.magic * m.mask) >> 56) < 6;) m.magic = rng.sparse();
            for (++cnt, i = 0; i < size; ++i) {
                const unsigned idx = m.index(occupancy[i]);
                if (epoch[idx] < cnt) {
                    epoch[idx]     = cnt;
                    m.attacks[idx] = reference[i];
                } else if (m.attacks[idx] != reference[i])
                    break;
            }
        }
#endif
    }
}

Bitboard leaper(Square s, const int (*deltas)[2], int n) {
    Bitboard b = 0;
    for (int i = 0; i < n; ++i) {
        const int f = file_of(s) + deltas[i][0], r = rank_of(s) + deltas[i][1];
        if (f >= 0 && f < 8 && r >= 0 && r < 8) b |= sq_bb(make_square(f, r));
    }
    return b;
}

}  // namespace

void init_bitboards() {
    static constexpr int KnightD[8][2] = {{1, 2}, {2, 1}, {2, -1}, {1, -2}, {-1, -2}, {-2, -1}, {-2, 1}, {-1, 2}};
    static constexpr int KingD[8][2]   = {{1, 0}, {1, 1}, {0, 1}, {-1, 1}, {-1, 0}, {-1, -1}, {0, -1}, {1, -1}};

    for (Square s = 0; s < 64; ++s) {
        PawnAttacks[WHITE][s] = pawn_attacks_bb<WHITE>(sq_bb(s));
        PawnAttacks[BLACK][s] = pawn_attacks_bb<BLACK>(sq_bb(s));
        KnightAttacks[s]      = leaper(s, KnightD, 8);
        KingAttacks[s]        = leaper(s, KingD, 8);
    }

    init_magics(ROOK, RookTable, RookMagics);
    init_magics(BISHOP, BishopTable, BishopMagics);

    for (Square a = 0; a < 64; ++a)
        for (Square b = 0; b < 64; ++b) {
            BetweenBB[a][b] = LineBB[a][b] = 0;
            if (a == b) continue;
            for (PieceType pt : {BISHOP, ROOK}) {
                if (attacks_bb(pt, a, 0) & sq_bb(b)) {
                    LineBB[a][b]    = (attacks_bb(pt, a, 0) & attacks_bb(pt, b, 0)) | sq_bb(a) | sq_bb(b);
                    BetweenBB[a][b] = attacks_bb(pt, a, sq_bb(b)) & attacks_bb(pt, b, sq_bb(a));
                }
            }
        }
}

}  // namespace eng
