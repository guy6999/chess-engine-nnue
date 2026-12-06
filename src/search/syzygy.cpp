#include "syzygy.h"

#include "board/movegen.h"

#if defined(USE_SYZYGY)
#include "tbprobe.h"
#endif

namespace eng::tb {

#if defined(USE_SYZYGY)

namespace {
int g_largest = 0;

int map_wdl(unsigned r) {
    switch (r) {
    case TB_LOSS: return LOSS;
    case TB_BLESSED_LOSS: return BLESSED_LOSS;
    case TB_DRAW: return DRAW;
    case TB_CURSED_WIN: return CURSED_WIN;
    case TB_WIN: return WIN;
    default: return FAILED;
    }
}
}  // namespace

bool available() { return true; }

bool init(const std::string& path) {
    tb_free();
    g_largest = 0;
    if (path.empty() || path == "<empty>") return false;
    if (!tb_init(path.c_str())) return false;
    g_largest = int(TB_LARGEST);
    return g_largest > 0;
}

int largest() { return g_largest; }

int probe_wdl(const Position& pos) {
    if (!g_largest || popcount(pos.pieces()) > g_largest || pos.castling_rights() || pos.rule50()) return FAILED;
    const Square ep = pos.ep_square();
    return map_wdl(tb_probe_wdl(pos.pieces(WHITE), pos.pieces(BLACK), pos.pieces(KING), pos.pieces(QUEEN),
                                pos.pieces(ROOK), pos.pieces(BISHOP), pos.pieces(KNIGHT), pos.pieces(PAWN), 0, 0,
                                ep == SQ_NONE ? 0 : unsigned(ep), pos.side_to_move() == WHITE));
}

int probe_root(const Position& pos, RootResult* out, int maxOut) {
    if (!g_largest || popcount(pos.pieces()) > g_largest || pos.castling_rights()) return 0;
    unsigned       results[TB_MAX_MOVES];
    const Square   ep  = pos.ep_square();
    const unsigned res = tb_probe_root(pos.pieces(WHITE), pos.pieces(BLACK), pos.pieces(KING), pos.pieces(QUEEN),
                                       pos.pieces(ROOK), pos.pieces(BISHOP), pos.pieces(KNIGHT), pos.pieces(PAWN),
                                       unsigned(pos.rule50()), 0, ep == SQ_NONE ? 0 : unsigned(ep),
                                       pos.side_to_move() == WHITE, results);
    if (res == TB_RESULT_FAILED || res == TB_RESULT_CHECKMATE || res == TB_RESULT_STALEMATE) return 0;

    int n = 0;
    for (int i = 0; results[i] != TB_RESULT_FAILED && n < maxOut; ++i) {
        const unsigned r    = results[i];
        const Square   from = Square(TB_GET_FROM(r)), to = Square(TB_GET_TO(r));
        const unsigned pr   = TB_GET_PROMOTES(r);
        // Match against our legal moves (handles EP / promotion encodings).
        for (Move m : MoveList<GEN_ALL>(pos)) {
            if (m.from() != from || m.to() != to) continue;
            if (m.type() == PROMOTION) {
                static constexpr PieceType Map[5] = {NO_PIECE_TYPE, QUEEN, ROOK, BISHOP, KNIGHT};
                if (pr == TB_PROMOTES_NONE || m.promotion_type() != Map[pr]) continue;
            } else if (pr != TB_PROMOTES_NONE)
                continue;
            out[n++] = {m, map_wdl(TB_GET_WDL(r)), int(TB_GET_DTZ(r))};
            break;
        }
    }
    return n;
}

#else

bool available() { return false; }
bool init(const std::string&) { return false; }
int  largest() { return 0; }
int  probe_wdl(const Position&) { return FAILED; }
int  probe_root(const Position&, RootResult*, int) { return 0; }

#endif

}  // namespace eng::tb
