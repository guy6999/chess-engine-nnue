#pragma once
// Core chess types: colours, pieces, squares, 16-bit packed moves.

#include <cstddef>
#include <cstdint>

namespace eng {

using Bitboard = std::uint64_t;
using Key      = std::uint64_t;
using Square   = int;  // 0 = a1 ... 63 = h8, 64 = none

constexpr int MAX_MOVES = 256;
constexpr int MAX_PLY   = 246;

enum Color : int { WHITE = 0, BLACK = 1, COLOR_NB = 2 };
constexpr Color operator~(Color c) { return Color(c ^ 1); }

enum PieceType : int { PAWN, KNIGHT, BISHOP, ROOK, QUEEN, KING, NO_PIECE_TYPE, PIECE_TYPE_NB = 6 };

enum Piece : int {
    W_PAWN, W_KNIGHT, W_BISHOP, W_ROOK, W_QUEEN, W_KING,
    B_PAWN, B_KNIGHT, B_BISHOP, B_ROOK, B_QUEEN, B_KING,
    NO_PIECE, PIECE_NB = 12
};

constexpr Piece     make_piece(Color c, PieceType pt) { return Piece(c * 6 + pt); }
constexpr PieceType type_of(Piece p) { return PieceType(p >= 6 ? p - 6 : p); }
constexpr Color     color_of(Piece p) { return Color(p >= 6); }

// clang-format off
enum : int {
    SQ_A1, SQ_B1, SQ_C1, SQ_D1, SQ_E1, SQ_F1, SQ_G1, SQ_H1,
    SQ_A2, SQ_B2, SQ_C2, SQ_D2, SQ_E2, SQ_F2, SQ_G2, SQ_H2,
    SQ_A3, SQ_B3, SQ_C3, SQ_D3, SQ_E3, SQ_F3, SQ_G3, SQ_H3,
    SQ_A4, SQ_B4, SQ_C4, SQ_D4, SQ_E4, SQ_F4, SQ_G4, SQ_H4,
    SQ_A5, SQ_B5, SQ_C5, SQ_D5, SQ_E5, SQ_F5, SQ_G5, SQ_H5,
    SQ_A6, SQ_B6, SQ_C6, SQ_D6, SQ_E6, SQ_F6, SQ_G6, SQ_H6,
    SQ_A7, SQ_B7, SQ_C7, SQ_D7, SQ_E7, SQ_F7, SQ_G7, SQ_H7,
    SQ_A8, SQ_B8, SQ_C8, SQ_D8, SQ_E8, SQ_F8, SQ_G8, SQ_H8,
    SQ_NONE
};
// clang-format on

constexpr int    file_of(Square s) { return s & 7; }
constexpr int    rank_of(Square s) { return s >> 3; }
constexpr Square make_square(int file, int rank) { return rank * 8 + file; }
constexpr Square relative_square(Color c, Square s) { return s ^ (c * 56); }
constexpr int    relative_rank(Color c, int rank) { return rank ^ (c * 7); }
constexpr int    pawn_push(Color c) { return c == WHITE ? 8 : -8; }

enum CastlingRights : int {
    NO_CASTLING = 0,
    WHITE_OO = 1, WHITE_OOO = 2, BLACK_OO = 4, BLACK_OOO = 8,
    KING_SIDE = WHITE_OO | BLACK_OO, QUEEN_SIDE = WHITE_OOO | BLACK_OOO,
    WHITE_CASTLING = WHITE_OO | WHITE_OOO, BLACK_CASTLING = BLACK_OO | BLACK_OOO,
    ANY_CASTLING = 15, CASTLING_RIGHT_NB = 16
};

// ---------------------------------------------------------------------------
// 16-bit move:  bits 0-5 from | bits 6-11 to | bits 12-13 promo piece (N,B,R,Q)
//               bits 14-15 type (normal, promotion, en passant, castling).
// Castling is encoded "king captures own rook" so Chess960 is handled uniformly.
// ---------------------------------------------------------------------------
enum MoveType : std::uint16_t {
    NORMAL     = 0,
    PROMOTION  = 1 << 14,
    EN_PASSANT = 2 << 14,
    CASTLING   = 3 << 14
};

class Move {
public:
    Move() = default;
    constexpr explicit Move(std::uint16_t d) : data_(d) {}
    constexpr Move(Square from, Square to) : data_(std::uint16_t(from | (to << 6))) {}

    template<MoveType T>
    static constexpr Move make(Square from, Square to, PieceType promo = KNIGHT) {
        return Move(std::uint16_t(T | ((promo - KNIGHT) << 12) | (to << 6) | from));
    }

    constexpr Square    from() const { return data_ & 0x3F; }
    constexpr Square    to() const { return (data_ >> 6) & 0x3F; }
    constexpr MoveType  type() const { return MoveType(data_ & (3 << 14)); }
    constexpr PieceType promotion_type() const { return PieceType(((data_ >> 12) & 3) + KNIGHT); }
    constexpr std::uint16_t raw() const { return data_; }
    constexpr bool is_ok() const { return none().data_ != data_ && null().data_ != data_; }

    static constexpr Move none() { return Move(0); }
    static constexpr Move null() { return Move(65); }

    constexpr bool operator==(const Move&) const = default;
    constexpr explicit operator bool() const { return data_ != 0; }

private:
    std::uint16_t data_;
};

}  // namespace eng
