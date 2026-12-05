#include "tt.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

#if defined(__linux__)
#include <sys/mman.h>
#endif

namespace eng {

namespace {

// data word layout: move(16) | score(16) | eval(16) | depth(8) | genBound(8)
constexpr std::uint64_t pack(Move m, int score, int eval, int depth8, std::uint8_t genBound) {
    return std::uint64_t(m.raw()) | (std::uint64_t(std::uint16_t(std::int16_t(score))) << 16)
         | (std::uint64_t(std::uint16_t(std::int16_t(eval))) << 32) | (std::uint64_t(std::uint8_t(depth8)) << 48)
         | (std::uint64_t(genBound) << 56);
}
constexpr Move         d_move(std::uint64_t d) { return Move(std::uint16_t(d)); }
constexpr int          d_score(std::uint64_t d) { return std::int16_t(std::uint16_t(d >> 16)); }
constexpr int          d_eval(std::uint64_t d) { return std::int16_t(std::uint16_t(d >> 32)); }
constexpr int          d_depth8(std::uint64_t d) { return std::uint8_t(d >> 48); }
constexpr std::uint8_t d_genBound(std::uint64_t d) { return std::uint8_t(d >> 56); }

}  // namespace

TranspositionTable::~TranspositionTable() { std::free(table_); }

void TranspositionTable::resize(std::size_t mb, int threads) {
    std::free(table_);
    mb_      = mb;
    buckets_ = mb * 1024 * 1024 / sizeof(Bucket);
    const std::size_t bytes     = buckets_ * sizeof(Bucket);
    constexpr std::size_t Align = 2 * 1024 * 1024;  // huge-page friendly
    table_ = static_cast<Bucket*>(std::aligned_alloc(Align, (bytes + Align - 1) / Align * Align));
    if (!table_) {
        std::fprintf(stderr, "info string failed to allocate %zu MB hash\n", mb);
        std::abort();
    }
#if defined(__linux__) && defined(MADV_HUGEPAGE)
    madvise(table_, bytes, MADV_HUGEPAGE);
#endif
    clear(threads);
}

void TranspositionTable::clear(int threads) {
    generation_ = 0;
    if (!table_) return;
    threads = std::max(1, threads);
    const std::size_t        chunk = (buckets_ + threads - 1) / threads;
    std::vector<std::thread> pool;
    for (int t = 0; t < threads; ++t)
        pool.emplace_back([this, t, chunk] {
            const std::size_t begin = std::size_t(t) * chunk;
            const std::size_t end   = std::min(buckets_, begin + chunk);
            if (begin < end) std::memset(static_cast<void*>(table_ + begin), 0, (end - begin) * sizeof(Bucket));
        });
    for (auto& th : pool) th.join();
}

bool TranspositionTable::probe(Key key, TTData& out) const {
    const Bucket& b = table_[index(key)];
    for (const Entry& e : b.e) {
        const std::uint64_t d = e.data.load(std::memory_order_relaxed);
        const std::uint64_t c = e.check.load(std::memory_order_relaxed);
        if ((c ^ d) == key && d_depth8(d)) {
            out.move  = d_move(d);
            out.score = d_score(d);
            out.eval  = d_eval(d);
            out.depth = d_depth8(d) + DEPTH_OFFSET;
            out.bound = Bound(d_genBound(d) & 3);
            out.pv    = d_genBound(d) & 4;
            return true;
        }
    }
    return false;
}

void TranspositionTable::store(Key key, int score, int eval, int depth, Bound bound, bool pv, Move move) {
    Bucket& b       = table_[index(key)];
    Entry*  replace = nullptr;
    int     worst   = 1 << 30;

    for (Entry& e : b.e) {
        const std::uint64_t d = e.data.load(std::memory_order_relaxed);
        const std::uint64_t c = e.check.load(std::memory_order_relaxed);
        if (!d_depth8(d) || (c ^ d) == key) {
            replace = &e;
            break;
        }
        // Prefer replacing shallow and old entries.
        const int age   = std::uint8_t(generation_ - d_genBound(d)) / GEN_DELTA;
        const int value = d_depth8(d) - 8 * age;
        if (value < worst) worst = value, replace = &e;
    }

    const std::uint64_t old    = replace->data.load(std::memory_order_relaxed);
    const bool          same   = (replace->check.load(std::memory_order_relaxed) ^ old) == key && d_depth8(old);
    const int           depth8 = depth - DEPTH_OFFSET;

    if (same && !move) move = d_move(old);  // keep the old best move
    // Keep deeper same-position info unless the new result is exact or the entry is stale.
    if (same && bound != BOUND_EXACT && depth8 + 4 <= d_depth8(old)
        && std::uint8_t(d_genBound(old) & ~7) == generation_)
        return;

    const std::uint8_t  genBound = std::uint8_t(generation_ | (pv ? 4 : 0) | bound);
    const std::uint64_t d        = pack(move, score, eval, std::max(1, depth8), genBound);
    replace->data.store(d, std::memory_order_relaxed);
    replace->check.store(key ^ d, std::memory_order_relaxed);
}

int TranspositionTable::hashfull() const {
    int cnt = 0;
    for (int i = 0; i < 250; ++i)
        for (const Entry& e : table_[i].e) {
            const std::uint64_t d = e.data.load(std::memory_order_relaxed);
            cnt += d_depth8(d) && std::uint8_t(d_genBound(d) & ~7) == generation_;
        }
    return cnt;  // 250 buckets * 4 = 1000 samples
}

}  // namespace eng
