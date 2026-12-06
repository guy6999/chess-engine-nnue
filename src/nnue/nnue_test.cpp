// NNUE self-tests: SIMD vs scalar parity, incremental/Finny vs full refresh.
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

#include "board/movegen.h"
#include "nnue.h"

namespace eng::nnue {

namespace {

std::vector<unsigned char> random_net(std::mt19937_64& rng, int kingBuckets, const std::uint8_t* layout) {
    FileHeader h{MAGIC, VERSION, std::uint32_t(kingBuckets), L1, OUTPUT_BUCKETS, {}};
    std::memcpy(h.layout, layout, 32);
    const std::size_t          ft = std::size_t(kingBuckets) * INPUTS * L1;
    std::vector<unsigned char> buf(sizeof(h) + ft * 2 + L1 * 2 + OUTPUT_BUCKETS * 2 * L1 + OUTPUT_BUCKETS * 4);
    unsigned char*             p = buf.data();
    std::memcpy(p, &h, sizeof(h));
    p += sizeof(h);
    auto put16 = [&](int v) { std::int16_t x = std::int16_t(v); std::memcpy(p, &x, 2); p += 2; };
    for (std::size_t i = 0; i < ft; ++i) put16(int(rng() % 129) - 64);
    for (int i = 0; i < L1; ++i) put16(int(rng() % 201) - 50);
    for (int i = 0; i < OUTPUT_BUCKETS * 2 * L1; ++i) *p++ = static_cast<unsigned char>(std::int8_t(int(rng() % 255) - 127));
    for (int i = 0; i < OUTPUT_BUCKETS; ++i) {
        std::int32_t b = std::int32_t(rng() % 20001) - 10000;
        std::memcpy(p, &b, 4);
        p += 4;
    }
    return buf;
}

}  // namespace

int run_selftest() {
    std::mt19937_64 rng(12345);
    int             failures = 0;

    for (int kb : {1, 16}) {
        std::uint8_t layout[32];
        for (int i = 0; i < 32; ++i) layout[i] = kb == 1 ? 0 : Layout16[i];
        auto        net = random_net(rng, kb, layout);
        std::string err;
        if (!load_from_memory(net.data(), net.size(), &err)) {
            std::printf("FAIL  load random net: %s\n", err.c_str());
            return 1;
        }

        // 1) SIMD forward == scalar forward on random accumulators.
        alignas(64) std::int16_t a[L1], b[L1];
        int mismatches = 0;
        for (int t = 0; t < 2000; ++t) {
            for (int i = 0; i < L1; ++i) a[i] = std::int16_t(int(rng() % 801) - 300), b[i] = std::int16_t(int(rng() % 801) - 300);
            const int bucket = int(rng() % OUTPUT_BUCKETS);
            mismatches += forward(a, b, bucket) != forward_scalar(a, b, bucket);
        }
        std::printf("%s  [%2d king buckets] SIMD (%s) vs scalar forward: %d mismatches / 2000\n",
                    mismatches ? "FAIL" : "ok  ", kb, simd_name(), mismatches);
        failures += mismatches != 0;

        // 2) Incremental + Finny updates == full refresh along random games with unmakes.
        Position         pos;
        auto             stack = std::make_unique<AccumulatorStack>();
        auto             finny = std::make_unique<FinnyTable>();
        int              checked = 0, bad = 0;
        const char* fens[] = {StartFEN, "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1",
                              "8/2p5/3p4/KP5r/1R3p1k/8/4P1P1/8 w - - 0 1",
                              "r3k2r/Pppp1ppp/1b3nbN/nP6/BBP1P3/q4N2/Pp1P2PP/R2Q1RK1 w kq - 0 1"};
        for (int game = 0; game < 200; ++game) {
            pos.set(fens[game % 4]);
            finny->reset();
            stack->reset(pos);
            Move played[120];
            int  depth = 0;
            for (int ply = 0; ply < 160; ++ply) {
                MoveList<GEN_ALL> list(pos);
                // Randomly unmake to exercise the lazy stack walk-back.
                if ((!list.size() || rng() % 5 == 0) && depth > 0) {
                    pos.undo_move(played[--depth]);
                    stack->pop();
                } else if (list.size() && depth < 119) {
                    const Move m = *(list.begin() + rng() % list.size());
                    pos.do_move(m);
                    stack->push(pos);
                    played[depth++] = m;
                } else
                    break;
                if (rng() % 3 == 0) continue;  // leave some plies unevaluated (lazy updates)
                ++checked;
                const int inc = stack->evaluate(pos, *finny), full = evaluate_full(pos);
                if (inc != full && bad++ < 3)
                    std::printf("      mismatch inc=%d full=%d fen=%s\n", inc, full, pos.fen().c_str());
            }
        }
        std::printf("%s  [%2d king buckets] incremental/Finny vs full refresh: %d mismatches / %d evals\n",
                    bad ? "FAIL" : "ok  ", kb, bad, checked);
        failures += bad != 0;
    }
    return failures;
}

}  // namespace eng::nnue
