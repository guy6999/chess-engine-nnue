#pragma once
// NNUE evaluation.
//
// Topology: (768 x KB king-bucketed inputs, horizontally mirrored -> L1)x2
//           -> SCReLU -> 1 output, selected from 8 material buckets.
//   * Inputs per perspective: (king bucket, piece colour relative to the
//     perspective, piece type, square) with the board flipped for black and
//     mirrored horizontally so the perspective's king is on files a-d.
//   * KB (number of king buckets) and the bucket layout are stored in the
//     net file, so 1-, 4- and 16-bucket nets all load (16 is the default
//     layout); L1 = 1024 is fixed at compile time for the SIMD kernels.
//   * Quantisation: feature transformer int16 (scale QA = 255), output
//     weights int8 (scale QB = 64), output bias int32 (QA * QB).
//   * SCReLU: v = clamp(x, 0, QA); out = sum(v * v * w) / QA + b, computed
//     as madd((v * w) as int16, v) -- the int16 product fits since |w| <= 127.
//
// Accumulators live in a ply-indexed stack (unmake = pointer decrement) and
// are updated lazily from DirtyPiece records. King moves that change bucket
// or mirroring refresh from a per-thread Finny table (cached accumulator +
// piece bitboards per [perspective][bucket][mirror]) by applying only the
// piece differences.

#include <cstdint>
#include <memory>
#include <string>

#include "board/position.h"

namespace eng::nnue {

constexpr int INPUTS            = 768;
constexpr int L1                = 1024;
constexpr int OUTPUT_BUCKETS    = 8;
constexpr int MAX_KING_BUCKETS  = 32;
constexpr int QA                = 255;
constexpr int QB                = 64;
constexpr int SCALE             = 400;
constexpr std::uint32_t MAGIC   = 0x4E4E4C48;  // "HLNN"
constexpr std::uint32_t VERSION = 1;

// Default 16-bucket layout over the 32 squares of files a-d (rank-major, a1 b1 c1 d1, a2 ...).
// clang-format off
constexpr std::uint8_t Layout16[32] = {
     0,  1,  2,  3,
     4,  5,  6,  7,
     8,  8,  9,  9,
    10, 10, 11, 11,
    12, 12, 13, 13,
    12, 12, 13, 13,
    14, 14, 15, 15,
    14, 14, 15, 15,
};
// clang-format on

struct Network {
    int          kingBuckets = 0;
    std::uint8_t layout[32]  = {};
    // ftWeights[(bucket * 768 + feature) * L1 + i]
    std::unique_ptr<std::int16_t[], void (*)(void*)> ftWeights{nullptr, nullptr};
    alignas(64) std::int16_t ftBias[L1];
    alignas(64) std::int16_t outWeights[OUTPUT_BUCKETS][2 * L1];  // int8 values widened to int16
    std::int32_t outBias[OUTPUT_BUCKETS];
};

// ---- loading -------------------------------------------------------------
bool        load_from_memory(const unsigned char* data, std::size_t size, std::string* error = nullptr);
bool        load_from_file(const std::string& path, std::string* error = nullptr);
bool        load_embedded();
bool        is_loaded();
std::string description();     // e.g. "embedded net, 16 king buckets"
const Network& network();

// File I/O helpers shared with the trainer (float -> quantised export).
struct FileHeader {
    std::uint32_t magic;
    std::uint32_t version;
    std::uint32_t kingBuckets;
    std::uint32_t l1;
    std::uint32_t outputBuckets;
    std::uint8_t  layout[32];
};

// ---- feature indexing -----------------------------------------------------
inline bool mirrored(Color, Square ksq) { return file_of(ksq) >= 4; }  // same for both perspectives
inline int  king_bucket(const Network& n, Color persp, Square ksq) {
    const Square k = persp == WHITE ? ksq : ksq ^ 56;
    const int    f = file_of(k) >= 4 ? 7 - file_of(k) : file_of(k);
    return n.layout[rank_of(k) * 4 + f];
}
inline int bucket_key(const Network& n, Color persp, Square ksq) {
    return king_bucket(n, persp, ksq) * 2 + int(mirrored(persp, ksq));
}
inline int feature_index(Color persp, Square ksq, Piece pc, Square sq, int bucket) {
    Square s = persp == WHITE ? sq : sq ^ 56;
    if (file_of(ksq) >= 4) s ^= 7;
    const int rel = (color_of(pc) == persp ? 0 : 6) + type_of(pc);
    return bucket * INPUTS + rel * 64 + s;
}
inline int output_bucket(const Position& pos) { return (popcount(pos.pieces()) - 2) / 4; }

// ---- accumulators ----------------------------------------------------------
struct alignas(64) Accumulator {
    std::int16_t v[COLOR_NB][L1];
    bool         computed[COLOR_NB];
    DirtyPiece   dirty;    // change from the previous stack entry
    Square       king[COLOR_NB];
};

class FinnyTable {
public:
    void reset();
    void refresh(const Position& pos, Color persp, Accumulator& acc);

private:
    struct Entry {
        alignas(64) std::int16_t acc[L1];
        Bitboard byColor[COLOR_NB];
        Bitboard byType[PIECE_TYPE_NB];
        bool     valid;
    };
    Entry entries_[COLOR_NB][MAX_KING_BUCKETS * 2];
};

class AccumulatorStack {
public:
    void reset(const Position& pos);  // root position: entry 0 uncomputed
    void push(const Position& posAfterMove) {
        Accumulator& a = stack_[++top_];
        a.computed[WHITE] = a.computed[BLACK] = false;
        a.dirty       = posAfterMove.state().dirty;
        a.king[WHITE] = posAfterMove.king_sq(WHITE);
        a.king[BLACK] = posAfterMove.king_sq(BLACK);
    }
    void pop() { --top_; }
    int  evaluate(const Position& pos, FinnyTable& finny);  // centipawns, side to move
    const Accumulator& top() const { return stack_[top_]; }
    void force_refresh(const Position& pos, FinnyTable& finny);  // tests

private:
    void update(Color persp, const Position& pos, FinnyTable& finny);
    Accumulator stack_[MAX_PLY + 16];
    int         top_ = 0;
};

// Full-refresh reference evaluation (no incremental state); used by tests.
int evaluate_full(const Position& pos);

// Kernels exposed for SIMD-vs-scalar parity tests.
std::int32_t forward(const std::int16_t* stmAcc, const std::int16_t* nstmAcc, int bucket);
std::int32_t forward_scalar(const std::int16_t* stmAcc, const std::int16_t* nstmAcc, int bucket);
const char*  simd_name();

}  // namespace eng::nnue
