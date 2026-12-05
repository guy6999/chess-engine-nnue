#include "movepick.h"

namespace eng {

namespace {
constexpr int MvvValue[7] = {100, 320, 330, 500, 900, 0, 0};
}

MovePicker::MovePicker(const Position& pos, Move ttMove, const Move* killers, const ButterflyHistory* hist)
    : pos_(pos), hist_(hist), ttMove_(ttMove), killers_{killers[0], killers[1]} {
    stage_ = pos.in_check() ? EVASION_TT : MAIN_TT;
    if (!(ttMove_ && pos.is_legal(ttMove_))) ttMove_ = Move::none(), ++stage_;
}

MovePicker::MovePicker(const Position& pos, Move ttMove, const ButterflyHistory* hist)
    : pos_(pos), hist_(hist), ttMove_(ttMove), killers_{Move::none(), Move::none()} {
    if (pos.in_check()) stage_ = EVASION_TT;
    else {
        stage_ = QS_TT;
        if (ttMove_ && !pos.is_noisy(ttMove_)) ttMove_ = Move::none();
    }
    if (!(ttMove_ && pos.is_legal(ttMove_))) ttMove_ = Move::none(), ++stage_;
}

void MovePicker::score_noisy(Scored* begin, Scored* end) {
    for (Scored* s = begin; s != end; ++s) {
        const Move      m      = s->m;
        const PieceType victim = m.type() == EN_PASSANT ? PAWN : type_of(pos_.piece_on(m.to()));
        const PieceType attacker = type_of(pos_.moved_piece(m));
        s->score = MvvValue[victim] * 16 - MvvValue[attacker] / 16;
        if (m.type() == PROMOTION) s->score += m.promotion_type() == QUEEN ? 8000 : -8000;
    }
}

void MovePicker::score_quiet(Scored* begin, Scored* end) {
    const Color us = pos_.side_to_move();
    for (Scored* s = begin; s != end; ++s) s->score = (*hist_)[us][s->m.from()][s->m.to()];
}

void MovePicker::score_evasions(Scored* begin, Scored* end) {
    const Color us = pos_.side_to_move();
    for (Scored* s = begin; s != end; ++s) {
        if (pos_.is_noisy(s->m)) {
            const PieceType victim = s->m.type() == EN_PASSANT ? PAWN : type_of(pos_.piece_on(s->m.to()));
            s->score = 1'000'000 + MvvValue[victim] * 16 - MvvValue[type_of(pos_.moved_piece(s->m))] / 16;
        } else
            s->score = (*hist_)[us][s->m.from()][s->m.to()];
    }
}

Move MovePicker::pick_best() {
    Scored* best = cur_;
    for (Scored* s = cur_ + 1; s < end_; ++s)
        if (s->score > best->score) best = s;
    std::swap(*best, *cur_);
    return (cur_++)->m;
}

template<GenType T>
static int gen_into(const Position& pos, Move* tmp) {
    return int(generate<T>(pos, tmp) - tmp);
}

Move MovePicker::next() {
    Move tmp[MAX_MOVES];
    for (;;) {
        switch (stage_) {
        case MAIN_TT:
        case EVASION_TT:
        case QS_TT:
            ++stage_;
            return ttMove_;

        case NOISY_INIT:
        case QS_INIT: {
            const int n = gen_into<GEN_NOISY>(pos_, tmp);
            cur_ = moves_, end_ = moves_;
            for (int i = 0; i < n; ++i)
                if (tmp[i] != ttMove_) (end_++)->m = tmp[i];
            score_noisy(cur_, end_);
            ++stage_;
            break;
        }
        case NOISY:
            if (cur_ < end_) return pick_best();
            ++stage_;
            break;

        case KILLER1:
        case KILLER2: {
            const Move k = killers_[stage_ - KILLER1];
            ++stage_;
            if (k && k != ttMove_ && (stage_ != KILLER2 + 1 || k != killers_[0]) && !pos_.is_noisy(k)
                && pos_.is_legal(k))
                return k;
            break;
        }
        case QUIET_INIT: {
            const int n = gen_into<GEN_QUIET>(pos_, tmp);
            cur_ = moves_, end_ = moves_;
            for (int i = 0; i < n; ++i)
                if (!is_special(tmp[i])) (end_++)->m = tmp[i];
            score_quiet(cur_, end_);
            ++stage_;
            break;
        }
        case QUIET:
            if (cur_ < end_) return pick_best();
            stage_ = DONE;
            break;

        case EVASION_INIT: {
            const int n = gen_into<GEN_ALL>(pos_, tmp);
            cur_ = moves_, end_ = moves_;
            for (int i = 0; i < n; ++i)
                if (tmp[i] != ttMove_) (end_++)->m = tmp[i];
            score_evasions(cur_, end_);
            ++stage_;
            break;
        }
        case EVASION:
        case QS_NOISY:
            if (cur_ < end_) return pick_best();
            stage_ = DONE;
            break;

        case DONE:
        default:
            return Move::none();
        }
    }
}

}  // namespace eng
