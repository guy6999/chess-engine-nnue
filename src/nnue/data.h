#pragma once
// Compact 32-byte training record shared by datagen, lichess-ingest and the trainer.
//
//   occupancy : bitboard of occupied squares
//   pieces    : one nibble per occupied square, in ascending square order:
//               (colour << 3) | piece type   (max 32 pieces -> 16 bytes)
//   score     : search / cloud evaluation in centipawns, from WHITE's point of view
//   result    : game result from WHITE's point of view: 0 loss, 1 draw, 2 win,
//               RESULT_UNKNOWN when only an evaluation is available
//   stm       : side to move (0 white, 1 black)

#include <cstdint>
#include <algorithm>
#include <cstring>
#include <string>

#include "board/position.h"

namespace eng::data {

constexpr std::uint8_t RESULT_UNKNOWN = 255;

struct PackedRecord {
    std::uint64_t occupancy;
    std::uint8_t  pieces[16];
    std::int16_t  score;
    std::uint8_t  result;
    std::uint8_t  stm;
    std::uint8_t  reserved[4];
};
static_assert(sizeof(PackedRecord) == 32, "record must be 32 bytes");

inline PackedRecord pack(const Position& pos, int score, std::uint8_t result) {
    PackedRecord r{};
    r.occupancy = pos.pieces();
    int i       = 0;
    for (Bitboard b = r.occupancy; b; ++i) {
        const Piece        pc     = pos.piece_on(pop_lsb(b));
        const std::uint8_t nibble = std::uint8_t((color_of(pc) << 3) | type_of(pc));
        r.pieces[i / 2] |= std::uint8_t(nibble << (4 * (i & 1)));
    }
    r.score  = std::int16_t(std::clamp(score, -32000, 32000));
    r.result = result;
    r.stm    = std::uint8_t(pos.side_to_move());
    return r;
}

// Decoded form used by the trainer.
struct Decoded {
    int    count;
    Piece  pc[32];
    Square sq[32];
    Square king[COLOR_NB];
    Color  stm;
};

inline bool decode(const PackedRecord& r, Decoded& d) {
    d.count = 0;
    d.stm   = r.stm ? BLACK : WHITE;
    d.king[WHITE] = d.king[BLACK] = SQ_NONE;
    int i = 0;
    for (Bitboard b = r.occupancy; b; ++i) {
        if (i >= 32) return false;
        const Square s      = pop_lsb(b);
        const int    nibble = (r.pieces[i / 2] >> (4 * (i & 1))) & 0xF;
        const int    pt     = nibble & 7;
        if (pt > KING) return false;
        const Piece pc = make_piece(Color(nibble >> 3), PieceType(pt));
        d.pc[d.count]  = pc;
        d.sq[d.count]  = s;
        ++d.count;
        if (pt == KING) d.king[color_of(pc)] = s;
    }
    return d.king[WHITE] != SQ_NONE && d.king[BLACK] != SQ_NONE;
}

}  // namespace eng::data

namespace eng::data {

// FEN of the board part plus side to move (castling / ep are not stored).
inline std::string to_fen(const PackedRecord& r) {
    Decoded d;
    if (!decode(r, d)) return "<invalid>";
    Piece board[64];
    for (auto& p : board) p = NO_PIECE;
    for (int i = 0; i < d.count; ++i) board[d.sq[i]] = d.pc[i];
    std::string s;
    for (int rank = 7; rank >= 0; --rank) {
        int empty = 0;
        for (int file = 0; file < 8; ++file) {
            const Piece p = board[rank * 8 + file];
            if (p == NO_PIECE) {
                ++empty;
                continue;
            }
            if (empty) s += char('0' + empty), empty = 0;
            s += "PNBRQKpnbrqk"[p];
        }
        if (empty) s += char('0' + empty);
        if (rank) s += '/';
    }
    s += d.stm == WHITE ? " w - - 0 1" : " b - - 0 1";
    return s;
}

}  // namespace eng::data
