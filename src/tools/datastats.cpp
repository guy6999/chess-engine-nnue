// engine data-stats <file.bin> [show]: sanity statistics for 32-byte training records.

#include <cmath>
#include <cstdio>
#include <vector>

#include "nnue/data.h"

namespace eng {

int run_data_stats(const char* path, int show) {
    std::FILE* f = std::fopen(path, "rb");
    if (!f) {
        std::fprintf(stderr, "data-stats: cannot open %s\n", path);
        return 1;
    }
    std::vector<data::PackedRecord> buf(1 << 16);
    std::uint64_t n = 0, invalid = 0, res[4] = {0, 0, 0, 0}, stm[2] = {0, 0}, pieces = 0;
    double        sum = 0, sumAbs = 0;
    std::size_t   got;
    while ((got = std::fread(buf.data(), sizeof(data::PackedRecord), buf.size(), f)) > 0) {
        for (std::size_t i = 0; i < got; ++i) {
            const auto&   r = buf[i];
            data::Decoded d;
            if (!data::decode(r, d)) {
                ++invalid;
                continue;
            }
            if (int(n) < show) std::printf("%s  score %d  result %d\n", data::to_fen(r).c_str(), r.score, r.result);
            ++n;
            res[r.result <= 2 ? r.result : 3]++;
            stm[r.stm & 1]++;
            pieces += std::uint64_t(d.count);
            sum += r.score;
            sumAbs += std::abs(r.score);
        }
    }
    std::fclose(f);
    if (!n) {
        std::printf("no valid records (%llu invalid)\n", (unsigned long long)invalid);
        return 1;
    }
    std::printf("records %llu (invalid %llu)\n", (unsigned long long)n, (unsigned long long)invalid);
    std::printf("results (white POV): loss %llu  draw %llu  win %llu  unknown %llu\n", (unsigned long long)res[0],
                (unsigned long long)res[1], (unsigned long long)res[2], (unsigned long long)res[3]);
    std::printf("stm white %llu black %llu   avg pieces %.1f   mean score %.1f   mean |score| %.1f\n",
                (unsigned long long)stm[0], (unsigned long long)stm[1], double(pieces) / n, sum / n, sumAbs / n);
    return 0;
}

}  // namespace eng
