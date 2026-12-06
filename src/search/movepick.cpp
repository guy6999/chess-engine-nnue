#include "movepick.h"

namespace eng {

namespace {
template<GenType T>
int gen_into(const Position& pos, Move* tmp) {
    return int(generate<T>(pos, tmp) - tmp);
}
}  // namespace

MovePicker::MovePicker(const Position& pos, Move ttMove, const HistoryRefs& h, const Move* killers, Move counter)
    : pos_(pos), h_(h), ttMove_(ttMove), refutations_{killers[0], killers[1], counter} {
    stage_ = pos.in_check() ? EVASION_TT : MAIN_TT;
    if (!(ttMove_ && pos.is_legal(ttMove_))) ttMove_ = Move::none(), ++stage_;
}

MovePicker::MovePicker(const Position& pos, Move ttMove, const HistoryRefs& h)
    : pos_(pos), h_(h), ttMove_(ttMove), refutations_{Move::none(), Move::none(), Move::none()} {
    if (pos.in_check())
        stage_ = EVASION_TT;
    else {
        stage_ = QS_TT;
        if (ttMove_ && !pos.is_noisy(ttMove_)) ttMove_ = Move::none();
    }
    if (!(ttMove_ && pos.is_legal(ttMove_))) ttMove_ = Move::none(), ++stage_;
}

MovePicker::MovePicker(const Position& pos, Move ttMove, int threshold, const HistoryRefs& h)
    : pos_(pos), h_(h), ttMove_(ttMove), refutations_{Move::none(), Move::none(), Move::none()},
      threshold_(threshold) {
    stage_ = PROBCUT_TT;
    if (!(ttMove_ && pos.is_noisy(ttMove_) && pos.is_legal(ttMove_) && pos.see_ge(ttMove_, threshold_)))
        ttMove_ = Move::none(), ++stage_;
}

void MovePicker::score_noisy(Scored* b, Scored* e) const {
    for (Scored* s = b; s != e; ++s) {
        const Move      m      = s->m;
        const PieceType victim = m.type() == EN_PASSANT ? PAWN : type_of(pos_.piece_on(m.to()));
        const int       vval   = victim == NO_PIECE_TYPE ? 0 : SeeValue[victim];
        s->score = 7 * vval + (victim == NO_PIECE_TYPE ? 0 : (*h_.capture)[pos_.moved_piece(m)][m.to()][victim]);
        if (m.type() == PROMOTION) s->score += m.promotion_type() == QUEEN ? 8000 : -8000;
    }
}

void MovePicker::score_quiet(Scored* b, Scored* e) const {
    const Color us = pos_.side_to_move();
    for (Scored* s = b; s != e; ++s) {
        const Move   m  = s->m;
        const Piece  pc = pos_.moved_piece(m);
        const Square to = m.to();
        s->score = 2 * (*h_.main)[us][from_to(m)] + 2 * (*h_.cont[0])[pc][to] + (*h_.cont[1])[pc][to]
                 + (*h_.cont[3])[pc][to] / 2;
    }
}

void MovePicker::score_evasions(Scored* b, Scored* e) const {
    const Color us = pos_.side_to_move();
    for (Scored* s = b; s != e; ++s) {
        const Move m = s->m;
        if (pos_.is_noisy(m)) {
            const PieceType victim = m.type() == EN_PASSANT ? PAWN : type_of(pos_.piece_on(m.to()));
            s->score = (1 << 28) + (victim == NO_PIECE_TYPE ? 0 : SeeValue[victim]) * 16
                     - SeeValue[type_of(pos_.moved_piece(m))];
        } else
            s->score = (*h_.main)[us][from_to(m)] + (*h_.cont[0])[pos_.moved_piece(m)][m.to()];
    }
}

MovePicker::Scored MovePicker::pick_best() {
    Scored* best = cur_;
    for (Scored* s = cur_ + 1; s < end_; ++s)
        if (s->score > best->score) best = s;
    std::swap(*best, *cur_);
    return *cur_++;
}

Move MovePicker::next() {
    Move tmp[MAX_MOVES];
    for (;;) {
        switch (stage_) {
        case MAIN_TT:
        case EVASION_TT:
        case QS_TT:
        case PROBCUT_TT:
            ++stage_;
            return ttMove_;

        case CAPTURE_INIT:
        case QS_INIT:
        case PROBCUT_INIT: {
            const int n = gen_into<GEN_NOISY>(pos_, tmp);
            cur_ = endBad_ = moves_;
            end_           = moves_;
            for (int i = 0; i < n; ++i)
                if (tmp[i] != ttMove_) (end_++)->m = tmp[i];
            score_noisy(cur_, end_);
            ++stage_;
            break;
        }
        case GOOD_CAPTURE:
            while (cur_ < end_) {
                const Scored s = pick_best();
                if (pos_.see_ge(s.m, -s.score / 18)) return s.m;
                *endBad_++ = s;  // endBad_ < cur_, slot already consumed
            }
            ++stage_;
            break;

        case KILLER1:
        case KILLER2:
        case COUNTER: {
            const int  idx = stage_ - KILLER1;
            const Move k   = refutations_[idx];
            ++stage_;
            bool dup = k == ttMove_;
            for (int i = 0; i < idx; ++i) dup |= k == refutations_[i];
            if (k && !dup && !pos_.is_noisy(k) && pos_.is_legal(k)) return k;
            break;
        }
        case QUIET_INIT:
            if (!skipQuiets_) {
                const int n = gen_into<GEN_QUIET>(pos_, tmp);
                cur_        = end_;
                for (int i = 0; i < n; ++i)
                    if (!is_special(tmp[i])) (end_++)->m = tmp[i];
                score_quiet(cur_, end_);
            }
            ++stage_;
            break;

        case QUIET:
            if (!skipQuiets_ && cur_ < end_) return pick_best().m;
            cur_   = moves_;  // bad captures live in [moves_, endBad_)
            stage_ = BAD_CAPTURE;
            break;

        case BAD_CAPTURE:
            if (cur_ < endBad_) return (cur_++)->m;
            stage_ = DONE;
            break;

        case EVASION_INIT: {
            const int n = gen_into<GEN_ALL>(pos_, tmp);
            cur_ = end_ = moves_;
            for (int i = 0; i < n; ++i)
                if (tmp[i] != ttMove_) (end_++)->m = tmp[i];
            score_evasions(cur_, end_);
            ++stage_;
            break;
        }
        case EVASION:
        case QS_CAPTURE:
            if (cur_ < end_) return pick_best().m;
            stage_ = DONE;
            break;

        case PROBCUT:
            while (cur_ < end_) {
                const Scored s = pick_best();
                if (pos_.see_ge(s.m, threshold_)) return s.m;
            }
            stage_ = DONE;
            break;

        case DONE:
        default:
            return Move::none();
        }
    }
}

}  // namespace eng
