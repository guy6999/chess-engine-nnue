#pragma once
// Board representation: bitboards + mailbox, incremental Zobrist (full, pawn,
// non-pawn per colour), fixed-size state stack (no heap use in make/unmake).

#include <string>
#include <string_view>

#include "bitboard.h"
#include "zobrist.h"

namespace eng {

// Pieces changed by the last move, for incremental NNUE updates.
// Entry i moves pc[i] from `from[i]` to `to[i]`; SQ_NONE means added / removed.
struct DirtyPiece {
    int    count;
    Piece  pc[3];
    Square from[3];
    Square to[3];
};

struct StateInfo {
    Key      key;
    Key      pawnKey;
    Key      nonPawnKey[COLOR_NB];
    int      castling;
    Square   ep;
    int      rule50;
    int      pliesFromNull;
    Piece    captured;
    Bitboard checkers;
    DirtyPiece dirty;
};

class Position {
public:
    static constexpr int MAX_STATES = 1024 + MAX_PLY + 16;

    Position() = default;
    Position(const Position& o) { *this = o; }
    Position& operator=(const Position& o);  // rebases st_ into our own state stack

    // Returns false on malformed FEN (position is then left unspecified).
    bool        set(std::string_view fen, bool chess960 = false);
    std::string fen() const;

    // --- accessors -------------------------------------------------------
    Bitboard pieces() const { return byColor_[WHITE] | byColor_[BLACK]; }
    Bitboard pieces(Color c) const { return byColor_[c]; }
    Bitboard pieces(PieceType pt) const { return byType_[pt]; }
    Bitboard pieces(PieceType a, PieceType b) const { return byType_[a] | byType_[b]; }
    Bitboard pieces(Color c, PieceType pt) const { return byColor_[c] & byType_[pt]; }
    Bitboard pieces(Color c, PieceType a, PieceType b) const { return byColor_[c] & (byType_[a] | byType_[b]); }
    Piece    piece_on(Square s) const { return board_[s]; }
    bool     empty(Square s) const { return board_[s] == NO_PIECE; }
    Square   king_sq(Color c) const { return lsb(pieces(c, KING)); }
    Color    side_to_move() const { return stm_; }
    bool     is_chess960() const { return chess960_; }
    int      game_ply() const { return gamePly_; }

    const StateInfo& state() const { return *st_; }
    Key      key() const { return st_->key; }
    Key      pawn_key() const { return st_->pawnKey; }
    Key      non_pawn_key(Color c) const { return st_->nonPawnKey[c]; }
    Bitboard checkers() const { return st_->checkers; }
    bool     in_check() const { return st_->checkers != 0; }
    Square   ep_square() const { return st_->ep; }
    int      castling_rights() const { return st_->castling; }
    int      rule50() const { return st_->rule50; }
    Piece    captured_piece() const { return st_->captured; }

    bool     can_castle(int cr) const { return st_->castling & cr; }
    Square   castling_rook_square(int cr) const { return castlingRookSq_[cr]; }
    Bitboard castling_path(int cr) const { return castlingPath_[cr]; }

    Bitboard attackers_to(Square s, Bitboard occ) const;
    Bitboard attackers_to(Square s) const { return attackers_to(s, pieces()); }
    // Pieces of colour `c` that block a slider attack on king of colour `c`'s king (any colour).
    Bitboard blockers_for_king(Color c) const;

    // --- make / unmake -----------------------------------------------------
    void do_move(Move m);
    void undo_move(Move m);
    void do_null_move();
    void undo_null_move();

    // Drops old history so very long games never overflow the state stack.
    void compact_history();

    // Full legality test for an arbitrary 16-bit move (TT / killer validation).
    bool is_legal(Move m) const;
    bool is_capture(Move m) const {
        return (board_[m.to()] != NO_PIECE && m.type() != CASTLING) || m.type() == EN_PASSANT;
    }
    bool is_noisy(Move m) const { return m.type() == PROMOTION || is_capture(m); }
    Piece moved_piece(Move m) const { return board_[m.from()]; }

    // Static exchange evaluation: true if the exchange sequence started by m
    // nets at least `threshold` (centipawns) for the side to move.
    bool see_ge(Move m, int threshold) const;

    // Draw by 50-move rule or repetition. `ply` = distance from search root:
    // a single repetition inside the search tree counts, otherwise threefold.
    bool is_draw(int ply) const;
    bool is_repetition(int ply) const;
    bool has_non_pawn_material(Color c) const { return pieces(c) & ~pieces(PAWN, KING); }

    std::string move_to_uci(Move m) const;
    Move        parse_uci_move(std::string_view s) const;  // returns Move::none() if illegal

    bool is_consistent() const;  // debug: recompute keys/bitboards from scratch

private:
    void put_piece(Piece pc, Square s);
    void remove_piece(Square s);
    void move_piece(Square from, Square to);
    void set_castling_right(Color c, Square rfrom);
    void compute_keys(StateInfo& si) const;
    void do_castling(Color us, Square kfrom, Square rfrom, bool undo, Key& k);

    Piece     board_[64];
    Bitboard  byType_[PIECE_TYPE_NB];
    Bitboard  byColor_[COLOR_NB];
    Color     stm_;
    int       gamePly_;
    bool      chess960_;
    int       castlingRightsMask_[64];
    Square    castlingRookSq_[CASTLING_RIGHT_NB];
    Bitboard  castlingPath_[CASTLING_RIGHT_NB];
    StateInfo states_[MAX_STATES];
    StateInfo* st_ = states_;
};

constexpr int SeeValue[PIECE_NB + 1] = {100, 300, 300, 500, 900, 0, 100, 300, 300, 500, 900, 0, 0};

constexpr const char* StartFEN = "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1";

std::string square_to_string(Square s);

}  // namespace eng
