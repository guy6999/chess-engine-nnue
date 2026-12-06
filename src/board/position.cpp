#include "position.h"

#include <algorithm>
#include <cstring>
#include <sstream>

#include "movegen.h"

namespace eng {

namespace {
constexpr std::string_view PieceChars = "PNBRQKpnbrqk";

int parse_int(std::string_view s, int def) {
    if (s.empty()) return def;
    int  v = 0;
    bool neg = false;
    std::size_t i = 0;
    if (s[0] == '-') neg = true, i = 1;
    for (; i < s.size(); ++i) {
        if (s[i] < '0' || s[i] > '9') return def;
        v = v * 10 + (s[i] - '0');
    }
    return neg ? -v : v;
}
}  // namespace

std::string square_to_string(Square s) {
    return {char('a' + file_of(s)), char('1' + rank_of(s))};
}

Position& Position::operator=(const Position& o) {
    if (this == &o) return *this;
    std::memcpy(board_, o.board_, sizeof(board_));
    std::memcpy(byType_, o.byType_, sizeof(byType_));
    std::memcpy(byColor_, o.byColor_, sizeof(byColor_));
    stm_      = o.stm_;
    gamePly_  = o.gamePly_;
    chess960_ = o.chess960_;
    std::memcpy(castlingRightsMask_, o.castlingRightsMask_, sizeof(castlingRightsMask_));
    std::memcpy(castlingRookSq_, o.castlingRookSq_, sizeof(castlingRookSq_));
    std::memcpy(castlingPath_, o.castlingPath_, sizeof(castlingPath_));
    const std::ptrdiff_t n = o.st_ - o.states_;
    std::memcpy(states_, o.states_, sizeof(StateInfo) * std::size_t(n + 1));
    st_ = states_ + n;
    return *this;
}

void Position::put_piece(Piece pc, Square s) {
    board_[s] = pc;
    byType_[type_of(pc)] |= sq_bb(s);
    byColor_[color_of(pc)] |= sq_bb(s);
}

void Position::remove_piece(Square s) {
    const Piece pc = board_[s];
    byType_[type_of(pc)] ^= sq_bb(s);
    byColor_[color_of(pc)] ^= sq_bb(s);
    board_[s] = NO_PIECE;
}

void Position::move_piece(Square from, Square to) {
    const Piece    pc = board_[from];
    const Bitboard ft = sq_bb(from) | sq_bb(to);
    byType_[type_of(pc)] ^= ft;
    byColor_[color_of(pc)] ^= ft;
    board_[from] = NO_PIECE;
    board_[to]   = pc;
}

Bitboard Position::attackers_to(Square s, Bitboard occ) const {
    return (PawnAttacks[BLACK][s] & pieces(WHITE, PAWN)) | (PawnAttacks[WHITE][s] & pieces(BLACK, PAWN))
         | (KnightAttacks[s] & byType_[KNIGHT]) | (KingAttacks[s] & byType_[KING])
         | (attacks_bb<ROOK>(s, occ) & pieces(ROOK, QUEEN)) | (attacks_bb<BISHOP>(s, occ) & pieces(BISHOP, QUEEN));
}

Bitboard Position::blockers_for_king(Color c) const {
    const Square ksq     = king_sq(c);
    Bitboard     snipers = ((attacks_bb<ROOK>(ksq, 0) & pieces(~c, ROOK, QUEEN))
                        | (attacks_bb<BISHOP>(ksq, 0) & pieces(~c, BISHOP, QUEEN)));
    const Bitboard occ    = pieces();
    Bitboard       result = 0;
    while (snipers) {
        const Bitboard b = BetweenBB[ksq][pop_lsb(snipers)] & occ;
        if (b && !more_than_one(b)) result |= b;
    }
    return result;
}

void Position::set_castling_right(Color c, Square rfrom) {
    const Square ksq = king_sq(c);
    const bool   ks  = rfrom > ksq;
    const int    cr  = c == WHITE ? (ks ? WHITE_OO : WHITE_OOO) : (ks ? BLACK_OO : BLACK_OOO);

    st_->castling |= cr;
    castlingRightsMask_[ksq] |= cr;
    castlingRightsMask_[rfrom] |= cr;
    castlingRookSq_[cr] = rfrom;

    const Square kto = relative_square(c, ks ? SQ_G1 : SQ_C1);
    const Square rto = relative_square(c, ks ? SQ_F1 : SQ_D1);
    castlingPath_[cr] = (BetweenBB[rfrom][rto] | sq_bb(rto) | BetweenBB[ksq][kto] | sq_bb(kto))
                      & ~(sq_bb(ksq) | sq_bb(rfrom));
}

void Position::compute_keys(StateInfo& si) const {
    si.key = si.pawnKey = si.nonPawnKey[WHITE] = si.nonPawnKey[BLACK] = 0;
    for (Bitboard b = pieces(); b;) {
        const Square s  = pop_lsb(b);
        const Piece  pc = board_[s];
        si.key ^= Zobrist::psq[pc][s];
        if (type_of(pc) == PAWN) si.pawnKey ^= Zobrist::psq[pc][s];
        else si.nonPawnKey[color_of(pc)] ^= Zobrist::psq[pc][s];
    }
    if (si.ep != SQ_NONE) si.key ^= Zobrist::enpassant[file_of(si.ep)];
    if (stm_ == BLACK) si.key ^= Zobrist::side;
    si.key ^= Zobrist::castling[si.castling];
}

bool Position::set(std::string_view fen, bool chess960) {
    for (auto& p : board_) p = NO_PIECE;
    std::memset(byType_, 0, sizeof(byType_));
    std::memset(byColor_, 0, sizeof(byColor_));
    std::memset(castlingRightsMask_, 0, sizeof(castlingRightsMask_));
    std::memset(castlingPath_, 0, sizeof(castlingPath_));
    for (auto& s : castlingRookSq_) s = SQ_NONE;
    st_ = states_;
    std::memset(st_, 0, sizeof(StateInfo));
    st_->ep       = SQ_NONE;
    st_->captured = NO_PIECE;
    chess960_     = chess960;

    // Tokenise on whitespace.
    std::string_view tok[6];
    int              nt = 0;
    for (std::size_t i = 0; i < fen.size() && nt < 6;) {
        while (i < fen.size() && (fen[i] == ' ' || fen[i] == '\t')) ++i;
        const std::size_t j = i;
        while (i < fen.size() && fen[i] != ' ' && fen[i] != '\t') ++i;
        if (i > j) tok[nt++] = fen.substr(j, i - j);
    }
    if (nt < 2) return false;

    // 1. Placement
    int file = 0, rank = 7;
    for (char c : tok[0]) {
        if (c == '/') {
            if (file != 8) return false;
            file = 0, --rank;
        } else if (c >= '1' && c <= '8') {
            file += c - '0';
        } else {
            const auto idx = PieceChars.find(c);
            if (idx == std::string_view::npos || file > 7 || rank < 0) return false;
            put_piece(Piece(idx), make_square(file++, rank));
        }
        if (file > 8) return false;
    }
    if (rank != 0 || file != 8) return false;
    if (popcount(pieces(WHITE, KING)) != 1 || popcount(pieces(BLACK, KING)) != 1) return false;

    // 2. Side to move
    if (tok[1] == "w") stm_ = WHITE;
    else if (tok[1] == "b") stm_ = BLACK;
    else return false;

    // 3. Castling (KQkq, Shredder-FEN and X-FEN)
    if (nt > 2 && tok[2] != "-") {
        for (char c : tok[2]) {
            const Color  col  = (c >= 'a' && c <= 'z') ? BLACK : WHITE;
            const char   up   = char(c & ~0x20);
            const Piece  rook = make_piece(col, ROOK);
            const Square ksq  = king_sq(col);
            const int    br   = relative_rank(col, 0);
            if (rank_of(ksq) != br) continue;
            Square rsq = SQ_NONE;
            if (up == 'K') {
                for (int f = 7; f > file_of(ksq); --f)
                    if (board_[make_square(f, br)] == rook) { rsq = make_square(f, br); break; }
            } else if (up == 'Q') {
                for (int f = 0; f < file_of(ksq); ++f)
                    if (board_[make_square(f, br)] == rook) { rsq = make_square(f, br); break; }
            } else if (up >= 'A' && up <= 'H') {
                rsq = make_square(up - 'A', br);
                chess960_ = true;
            } else
                return false;
            if (rsq != SQ_NONE && board_[rsq] == rook) set_castling_right(col, rsq);
        }
        // Auto-detect non-standard castling setups.
        for (int cr : {WHITE_OO, WHITE_OOO, BLACK_OO, BLACK_OOO}) {
            if (!(st_->castling & cr)) continue;
            const Color  c   = cr & WHITE_CASTLING ? WHITE : BLACK;
            const Square std = relative_square(c, cr & KING_SIDE ? SQ_H1 : SQ_A1);
            if (castlingRookSq_[cr] != std || king_sq(c) != relative_square(c, SQ_E1)) chess960_ = true;
        }
    }

    // 4. En passant: only kept if a pawn of the side to move can capture (pseudo-legally).
    if (nt > 3 && tok[3] != "-" && tok[3].size() == 2) {
        const int f = tok[3][0] - 'a', r = tok[3][1] - '1';
        if (f >= 0 && f < 8 && (r == (stm_ == WHITE ? 5 : 2))) {
            const Square ep = make_square(f, r);
            if ((PawnAttacks[~stm_][ep] & pieces(stm_, PAWN))
                && (pieces(~stm_, PAWN) & sq_bb(ep - pawn_push(stm_))) && empty(ep)
                && empty(ep + pawn_push(stm_)))
                st_->ep = ep;
        }
    }

    // 5/6. Clocks
    st_->rule50 = nt > 4 ? std::max(0, parse_int(tok[4], 0)) : 0;
    const int fm = nt > 5 ? std::max(1, parse_int(tok[5], 1)) : 1;
    gamePly_     = 2 * (fm - 1) + (stm_ == BLACK);

    compute_keys(*st_);
    st_->checkers = attackers_to(king_sq(stm_)) & pieces(~stm_);
    // Side not to move must not be in check.
    if (attackers_to(king_sq(~stm_)) & pieces(stm_)) return false;
    return true;
}

std::string Position::fen() const {
    std::ostringstream ss;
    for (int r = 7; r >= 0; --r) {
        int emptyCnt = 0;
        for (int f = 0; f < 8; ++f) {
            const Piece pc = board_[make_square(f, r)];
            if (pc == NO_PIECE) { ++emptyCnt; continue; }
            if (emptyCnt) ss << emptyCnt, emptyCnt = 0;
            ss << PieceChars[pc];
        }
        if (emptyCnt) ss << emptyCnt;
        if (r) ss << '/';
    }
    ss << (stm_ == WHITE ? " w " : " b ");
    if (!st_->castling) ss << '-';
    else {
        auto add = [&](int cr, char stdc) {
            if (!(st_->castling & cr)) return;
            if (chess960_) {
                const char f = char('A' + file_of(castlingRookSq_[cr]));
                ss << (cr & BLACK_CASTLING ? char(f | 0x20) : f);
            } else
                ss << stdc;
        };
        add(WHITE_OO, 'K'), add(WHITE_OOO, 'Q'), add(BLACK_OO, 'k'), add(BLACK_OOO, 'q');
    }
    ss << ' ' << (st_->ep == SQ_NONE ? "-" : square_to_string(st_->ep));
    ss << ' ' << st_->rule50 << ' ' << 1 + (gamePly_ - (stm_ == BLACK)) / 2;
    return ss.str();
}

void Position::do_castling(Color us, Square kfrom, Square rfrom, bool undo, Key& k) {
    const bool   ks   = rfrom > kfrom;
    const Square kto  = relative_square(us, ks ? SQ_G1 : SQ_C1);
    const Square rto  = relative_square(us, ks ? SQ_F1 : SQ_D1);
    const Piece  king = make_piece(us, KING), rook = make_piece(us, ROOK);

    if (!undo) {
        DirtyPiece& dp = st_->dirty;
        dp.count = 2;
        dp.pc[0] = king, dp.from[0] = kfrom, dp.to[0] = kto;
        dp.pc[1] = rook, dp.from[1] = rfrom, dp.to[1] = rto;
        remove_piece(kfrom);
        remove_piece(rfrom);
        put_piece(king, kto);
        put_piece(rook, rto);
        const Key d = Zobrist::psq[king][kfrom] ^ Zobrist::psq[king][kto] ^ Zobrist::psq[rook][rfrom]
                    ^ Zobrist::psq[rook][rto];
        k ^= d;
        st_->nonPawnKey[us] ^= d;
    } else {
        remove_piece(kto);
        remove_piece(rto);
        put_piece(king, kfrom);
        put_piece(rook, rfrom);
    }
}

void Position::do_move(Move m) {
    const StateInfo* prev = st_;
    StateInfo*       st   = ++st_;

    st->pawnKey           = prev->pawnKey;
    st->nonPawnKey[WHITE] = prev->nonPawnKey[WHITE];
    st->nonPawnKey[BLACK] = prev->nonPawnKey[BLACK];
    st->castling          = prev->castling;
    st->rule50            = prev->rule50 + 1;
    st->pliesFromNull     = prev->pliesFromNull + 1;
    st->ep                = SQ_NONE;

    Key k = prev->key ^ Zobrist::side;
    if (prev->ep != SQ_NONE) k ^= Zobrist::enpassant[file_of(prev->ep)];

    const Color  us = stm_, them = ~us;
    const Square from = m.from(), to = m.to();
    const Piece  pc   = board_[from];
    Piece        captured = NO_PIECE;
    DirtyPiece&  dp   = st->dirty;
    dp.count          = 1;
    dp.pc[0] = pc, dp.from[0] = from, dp.to[0] = to;

    if (m.type() == CASTLING) {
        do_castling(us, from, to, false, k);
    } else {
        captured = m.type() == EN_PASSANT ? make_piece(them, PAWN) : board_[to];
        if (captured != NO_PIECE) {
            const Square capsq = m.type() == EN_PASSANT ? to - pawn_push(us) : to;
            remove_piece(capsq);
            dp.pc[dp.count] = captured, dp.from[dp.count] = capsq, dp.to[dp.count] = SQ_NONE, ++dp.count;
            k ^= Zobrist::psq[captured][capsq];
            if (type_of(captured) == PAWN) st->pawnKey ^= Zobrist::psq[captured][capsq];
            else st->nonPawnKey[them] ^= Zobrist::psq[captured][capsq];
            st->rule50 = 0;
        }

        move_piece(from, to);
        const Key d = Zobrist::psq[pc][from] ^ Zobrist::psq[pc][to];
        k ^= d;

        if (type_of(pc) == PAWN) {
            st->rule50 = 0;
            st->pawnKey ^= d;
            if ((from ^ to) == 16 && (PawnAttacks[us][to - pawn_push(us)] & pieces(them, PAWN))) {
                st->ep = to - pawn_push(us);
                k ^= Zobrist::enpassant[file_of(st->ep)];
            } else if (m.type() == PROMOTION) {
                const Piece promo = make_piece(us, m.promotion_type());
                remove_piece(to);
                put_piece(promo, to);
                dp.to[0] = SQ_NONE;  // pawn disappears, promoted piece appears
                dp.pc[dp.count] = promo, dp.from[dp.count] = SQ_NONE, dp.to[dp.count] = to, ++dp.count;
                k ^= Zobrist::psq[pc][to] ^ Zobrist::psq[promo][to];
                st->pawnKey ^= Zobrist::psq[pc][to];
                st->nonPawnKey[us] ^= Zobrist::psq[promo][to];
            }
        } else
            st->nonPawnKey[us] ^= d;
    }

    if (st->castling && (castlingRightsMask_[from] | castlingRightsMask_[to])) {
        k ^= Zobrist::castling[st->castling];
        st->castling &= ~(castlingRightsMask_[from] | castlingRightsMask_[to]);
        k ^= Zobrist::castling[st->castling];
    }

    st->key      = k;
    st->captured = captured;
    stm_         = them;
    ++gamePly_;
    st->checkers = attackers_to(king_sq(them)) & pieces(us);
}

void Position::undo_move(Move m) {
    stm_ = ~stm_;
    const Color  us   = stm_;
    const Square from = m.from(), to = m.to();

    if (m.type() == CASTLING) {
        Key dummy = 0;
        do_castling(us, from, to, true, dummy);
    } else {
        if (m.type() == PROMOTION) {
            remove_piece(to);
            put_piece(make_piece(us, PAWN), to);
        }
        move_piece(to, from);
        if (st_->captured != NO_PIECE) {
            const Square capsq = m.type() == EN_PASSANT ? to - pawn_push(us) : to;
            put_piece(st_->captured, capsq);
        }
    }
    --st_;
    --gamePly_;
}

void Position::do_null_move() {
    const StateInfo* prev = st_;
    StateInfo*       st   = ++st_;
    *st                   = *prev;
    st->key ^= Zobrist::side;
    if (prev->ep != SQ_NONE) st->key ^= Zobrist::enpassant[file_of(prev->ep)];
    st->ep            = SQ_NONE;
    st->rule50        = prev->rule50 + 1;
    st->pliesFromNull = 0;
    st->captured      = NO_PIECE;
    st->dirty.count   = 0;
    stm_              = ~stm_;
    st->checkers      = 0;  // null move is never made while in check
    ++gamePly_;
}

void Position::undo_null_move() {
    --st_;
    stm_ = ~stm_;
    --gamePly_;
}

void Position::compact_history() {
    constexpr std::ptrdiff_t Keep = 128;  // > 100 plies needed for the 50-move rule window
    const std::ptrdiff_t     n    = st_ - states_;
    if (n < MAX_STATES - MAX_PLY - 64) return;
    std::memmove(states_, st_ - Keep, sizeof(StateInfo) * (Keep + 1));
    st_ = states_ + Keep;
}

std::string Position::move_to_uci(Move m) const {
    if (m == Move::none()) return "0000";
    if (m == Move::null()) return "0000";
    Square to = m.to();
    if (m.type() == CASTLING && !chess960_)
        to = make_square(to > m.from() ? 6 : 2, rank_of(m.from()));
    std::string s = square_to_string(m.from()) + square_to_string(to);
    if (m.type() == PROMOTION) s += "nbrq"[m.promotion_type() - KNIGHT];
    return s;
}

Move Position::parse_uci_move(std::string_view str) const {
    std::string s(str);
    if (s.size() == 5) s[4] = char(s[4] | 0x20);  // accept "e7e8Q"
    MoveList<GEN_ALL> list(*this);
    for (Move m : list) {
        if (move_to_uci(m) == s) return m;
        // Also accept king-takes-rook castling notation in standard chess,
        // and king-to-target notation in Chess960 GUIs that send it.
        if (m.type() == CASTLING) {
            const std::string kxr = square_to_string(m.from()) + square_to_string(m.to());
            const std::string k2  = square_to_string(m.from())
                                 + square_to_string(make_square(m.to() > m.from() ? 6 : 2, rank_of(m.from())));
            if (s == kxr || (s == k2 && !(sq_bb(make_square(m.to() > m.from() ? 6 : 2, rank_of(m.from())))
                                          & pieces(side_to_move(), ROOK))))
                return m;
        }
    }
    return Move::none();
}

bool Position::is_consistent() const {
    StateInfo si = *st_;
    compute_keys(si);
    if (si.key != st_->key || si.pawnKey != st_->pawnKey || si.nonPawnKey[WHITE] != st_->nonPawnKey[WHITE]
        || si.nonPawnKey[BLACK] != st_->nonPawnKey[BLACK])
        return false;
    Bitboard all = 0;
    for (Square s = 0; s < 64; ++s)
        if (board_[s] != NO_PIECE) {
            all |= sq_bb(s);
            if (!(byType_[type_of(board_[s])] & byColor_[color_of(board_[s])] & sq_bb(s))) return false;
        }
    return all == pieces() && (st_->checkers == (attackers_to(king_sq(stm_)) & pieces(~stm_)));
}

}  // namespace eng

namespace eng {

bool Position::is_repetition(int ply) const {
    const int end = std::min({st_->rule50, st_->pliesFromNull, int(st_ - states_)});
    int       cnt = 0;
    for (int i = 4; i <= end; i += 2)
        if ((st_ - i)->key == st_->key) {
            if (i < ply) return true;  // repetition strictly inside the search tree
            if (++cnt == 2) return true;
        }
    return false;
}

bool Position::is_draw(int ply) const {
    if (st_->rule50 > 99 && (!st_->checkers || MoveList<GEN_ALL>(*this).size())) return true;
    return is_repetition(ply);
}

bool Position::is_legal(Move m) const {
    if (!m.is_ok()) return false;
    const Color  us = stm_, them = ~us;
    const Square from = m.from(), to = m.to();
    const Piece  pc = board_[from];
    if (pc == NO_PIECE || color_of(pc) != us) return false;
    const Square ksq = king_sq(us);
    const Bitboard occ = pieces();

    if (m.type() != PROMOTION && ((m.raw() >> 12) & 3)) return false;  // garbage promo bits

    if (m.type() == CASTLING) {
        if (type_of(pc) != KING || st_->checkers) return false;
        const int cr = (us == WHITE ? WHITE_CASTLING : BLACK_CASTLING) & (to > from ? KING_SIDE : QUEEN_SIDE);
        if (!can_castle(cr) || castlingRookSq_[cr] != to || (castlingPath_[cr] & occ)) return false;
        const Square   kto  = relative_square(us, to > from ? SQ_G1 : SQ_C1);
        const Bitboard occ2 = occ ^ sq_bb(from) ^ sq_bb(to);
        Bitboard       path = BetweenBB[from][kto] | sq_bb(kto);
        while (path)
            if (attackers_to(pop_lsb(path), occ2) & pieces(them)) return false;
        return true;
    }

    if (m.type() == EN_PASSANT) {
        if (type_of(pc) != PAWN || to != st_->ep || !(PawnAttacks[us][from] & sq_bb(to))) return false;
        const Square   capsq = to - pawn_push(us);
        const Bitboard occ2  = (occ ^ sq_bb(from) ^ sq_bb(capsq)) | sq_bb(to);
        return !((attacks_bb<ROOK>(ksq, occ2) & pieces(them, ROOK, QUEEN))
                 | (attacks_bb<BISHOP>(ksq, occ2) & pieces(them, BISHOP, QUEEN))
                 | (KnightAttacks[ksq] & pieces(them, KNIGHT))
                 | (PawnAttacks[us][ksq] & pieces(them, PAWN) & ~sq_bb(capsq)));
    }

    if (pieces(us) & sq_bb(to)) return false;

    if (type_of(pc) == PAWN) {
        const bool lastRank = relative_rank(us, rank_of(to)) == 7;
        if (lastRank != (m.type() == PROMOTION)) return false;
        const int up = pawn_push(us);
        const bool capture = (PawnAttacks[us][from] & pieces(them) & sq_bb(to));
        const bool push    = from + up == to && empty(to);
        const bool dbl     = from + 2 * up == to && relative_rank(us, rank_of(from)) == 1 && empty(from + up)
                      && empty(to);
        if (!capture && !push && !dbl) return false;
    } else {
        if (m.type() == PROMOTION) return false;
        if (!(attacks_bb(type_of(pc), from, occ) & sq_bb(to))) return false;
    }

    if (type_of(pc) == KING) return !(attackers_to(to, occ ^ sq_bb(from)) & pieces(them));

    const Bitboard checkers = st_->checkers;
    if (checkers) {
        if (more_than_one(checkers)) return false;
        if (!((BetweenBB[ksq][lsb(checkers)] | checkers) & sq_bb(to))) return false;
    }
    if (blockers_for_king(us) & sq_bb(from)) return LineBB[ksq][from] & sq_bb(to);
    return true;
}

}  // namespace eng

namespace eng {

bool Position::see_ge(Move m, int threshold) const {
    // Castling, en passant and promotions are treated as neutral exchanges.
    if (m.type() != NORMAL) return 0 >= threshold;

    const Square from = m.from(), to = m.to();
    int          swap = SeeValue[board_[to]] - threshold;
    if (swap < 0) return false;
    swap = SeeValue[board_[from]] - swap;
    if (swap <= 0) return true;

    Bitboard occ       = pieces() ^ sq_bb(from) ^ sq_bb(to);
    Color    stm       = color_of(board_[from]);
    Bitboard attackers = attackers_to(to, occ);
    const Bitboard bishops = pieces(BISHOP, QUEEN), rooks = pieces(ROOK, QUEEN);
    int      res       = 1;

    for (;;) {
        stm = ~stm;
        attackers &= occ;
        Bitboard stmAttackers = attackers & pieces(stm);
        if (!stmAttackers) break;
        res ^= 1;

        Bitboard bb;
        if ((bb = stmAttackers & pieces(PAWN))) {
            if ((swap = SeeValue[PAWN] - swap) < res) break;
            occ ^= sq_bb(lsb(bb));
            attackers |= attacks_bb<BISHOP>(to, occ) & bishops;
        } else if ((bb = stmAttackers & pieces(KNIGHT))) {
            if ((swap = SeeValue[KNIGHT] - swap) < res) break;
            occ ^= sq_bb(lsb(bb));
        } else if ((bb = stmAttackers & pieces(BISHOP))) {
            if ((swap = SeeValue[BISHOP] - swap) < res) break;
            occ ^= sq_bb(lsb(bb));
            attackers |= attacks_bb<BISHOP>(to, occ) & bishops;
        } else if ((bb = stmAttackers & pieces(ROOK))) {
            if ((swap = SeeValue[ROOK] - swap) < res) break;
            occ ^= sq_bb(lsb(bb));
            attackers |= attacks_bb<ROOK>(to, occ) & rooks;
        } else if ((bb = stmAttackers & pieces(QUEEN))) {
            if ((swap = SeeValue[QUEEN] - swap) < res) break;
            occ ^= sq_bb(lsb(bb));
            attackers |= (attacks_bb<BISHOP>(to, occ) & bishops) | (attacks_bb<ROOK>(to, occ) & rooks);
        } else  // king: may only capture if the opponent has no attackers left
            return (attackers & ~pieces(stm)) ? res ^ 1 : res;
    }
    return bool(res);
}

}  // namespace eng
