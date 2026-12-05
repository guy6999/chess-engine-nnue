#pragma once
// Lockless shared transposition table.
//
// Each entry is 128 bits: a 64-bit verification word stored as (key ^ data)
// and a 64-bit data word. A torn write from a concurrent thread makes the XOR
// check fail, so readers never accept a mixed entry (Hyatt/Mann lockless
// hashing). Four entries form one 64-byte cache-line-aligned bucket.

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "board/types.h"

namespace eng {

enum Bound : std::uint8_t { BOUND_NONE = 0, BOUND_UPPER = 1, BOUND_LOWER = 2, BOUND_EXACT = 3 };

constexpr int DEPTH_QS        = 0;
constexpr int DEPTH_OFFSET    = -8;  // stored depth = depth - DEPTH_OFFSET (0 means empty)
constexpr int VALUE_NONE_TT   = 32002;

struct TTData {
    Move  move;
    int   score;
    int   eval;
    int   depth;
    Bound bound;
    bool  pv;
};

class TranspositionTable {
public:
    TranspositionTable() = default;
    ~TranspositionTable();
    TranspositionTable(const TranspositionTable&)            = delete;
    TranspositionTable& operator=(const TranspositionTable&) = delete;

    void resize(std::size_t mb, int threads);
    void clear(int threads);
    void new_search() { generation_ = std::uint8_t(generation_ + GEN_DELTA); }

    bool probe(Key key, TTData& out) const;
    void store(Key key, int score, int eval, int depth, Bound bound, bool pv, Move move);
    void prefetch(Key key) const { __builtin_prefetch(&table_[index(key)]); }

    int hashfull() const;  // permille of entries from the current search
    std::size_t size_mb() const { return mb_; }

private:
    static constexpr std::uint8_t GEN_DELTA = 8;  // low 3 bits: bound (2) + pv (1)
    static constexpr int          BUCKET    = 4;

    struct Entry {
        std::atomic<std::uint64_t> check;  // key ^ data
        std::atomic<std::uint64_t> data;
    };
    struct alignas(64) Bucket {
        Entry e[BUCKET];
    };
    static_assert(sizeof(Bucket) == 64);

    std::size_t index(Key key) const {
        return std::size_t((static_cast<unsigned __int128>(key) * buckets_) >> 64);
    }

    Bucket*      table_      = nullptr;
    std::size_t  buckets_    = 0;
    std::size_t  mb_         = 0;
    std::uint8_t generation_ = 0;
};

}  // namespace eng
