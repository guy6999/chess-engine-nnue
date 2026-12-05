#include "zobrist.h"

namespace eng::Zobrist {

Key psq[PIECE_NB][64];
Key enpassant[8];
Key castling[CASTLING_RIGHT_NB];
Key side;

void init() {
    std::uint64_t s    = 1070372ULL;  // fixed seed => reproducible hashes across runs/threads
    auto          next = [&s]() {
        s ^= s >> 12, s ^= s << 25, s ^= s >> 27;
        return s * 2685821657736338717ULL;
    };
    for (auto& p : psq)
        for (auto& k : p) k = next();
    for (auto& k : enpassant) k = next();
    // Castling keys are XOR-composed from the four individual rights so that
    // incremental updates (old ^ new) stay consistent.
    Key single[4];
    for (auto& k : single) k = next();
    for (int cr = 0; cr < CASTLING_RIGHT_NB; ++cr) {
        castling[cr] = 0;
        for (int i = 0; i < 4; ++i)
            if (cr & (1 << i)) castling[cr] ^= single[i];
    }
    side = next();
}

}  // namespace eng::Zobrist
