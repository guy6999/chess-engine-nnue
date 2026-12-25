// NNUE trainer:  engine train <data.bin> <output.nnue> [options]
//
// Pure C++ CPU trainer for the engine's topology:
//     (768 x KB inputs -> 1024)x2 -> SCReLU -> 1 output out of 8 material buckets
//
//   * float32 master weights, explicit SIMD kernels (AVX-512 / AVX2 / NEON / scalar)
//   * multi-threaded: every thread accumulates gradients for a slice of the batch
//     into its own buffer, then the threads reduce and step disjoint row ranges
//   * AdamW (decoupled weight decay), cosine learning-rate decay
//   * loss: MSE between sigmoid(eval / SCALE) and
//           target = (1 - wdl) * sigmoid(score / SCALE) + wdl * result
//   * optional king-bucket factoriser (shared 768 x 1024 rows folded into every
//     bucket at export), weights clipped to the int8 output range (+/-1.98)
//   * 1% of the records are held out for a validation loss every epoch
//   * export is the quantised HLNN format read by nnue.cpp; after each epoch the
//     net is written to <output.nnue> and checked against the float model.
//
// Options:  --epochs N (10)  --lr F (0.001)  --wd F (0.01)  --batch N (16384)
//           --wdl F (0.25)   --buckets 1|4|16 (16)  --no-factoriser
//           --threads N (all cores)  --seed N  --max-positions N

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

#if defined(USE_AVX512) || defined(USE_AVX2)
#include <immintrin.h>
#elif defined(USE_NEON)
#include <arm_neon.h>
#endif

#include "nnue/data.h"
#include "nnue/nnue.h"

namespace eng {

namespace {

using nnue::INPUTS;
using nnue::L1;
using nnue::OUTPUT_BUCKETS;

constexpr float CLIP  = 1.98f;
constexpr float SCALE = float(nnue::SCALE);

// ---- tiny SIMD layer ------------------------------------------------------------
namespace simd {
#if defined(USE_AVX512)
using V                = __m512;
constexpr int W        = 16;
inline V      load(const float* p) { return _mm512_loadu_ps(p); }
inline void   store(float* p, V v) { _mm512_storeu_ps(p, v); }
inline V      set1(float f) { return _mm512_set1_ps(f); }
inline V      zero() { return _mm512_setzero_ps(); }
inline V      add(V a, V b) { return _mm512_add_ps(a, b); }
inline V      sub(V a, V b) { return _mm512_sub_ps(a, b); }
inline V      mul(V a, V b) { return _mm512_mul_ps(a, b); }
inline V      div(V a, V b) { return _mm512_div_ps(a, b); }
inline V      fma(V a, V b, V c) { return _mm512_fmadd_ps(a, b, c); }
inline V      min(V a, V b) { return _mm512_min_ps(a, b); }
inline V      max(V a, V b) { return _mm512_max_ps(a, b); }
inline V      sqrt(V a) { return _mm512_sqrt_ps(a); }
inline V      and_lt(V x, V lim, V v) { return _mm512_maskz_mov_ps(_mm512_cmp_ps_mask(x, lim, _CMP_LT_OQ), v); }
inline float  hsum(V v) { return _mm512_reduce_add_ps(v); }
#elif defined(USE_AVX2)
using V                = __m256;
constexpr int W        = 8;
inline V      load(const float* p) { return _mm256_loadu_ps(p); }
inline void   store(float* p, V v) { _mm256_storeu_ps(p, v); }
inline V      set1(float f) { return _mm256_set1_ps(f); }
inline V      zero() { return _mm256_setzero_ps(); }
inline V      add(V a, V b) { return _mm256_add_ps(a, b); }
inline V      sub(V a, V b) { return _mm256_sub_ps(a, b); }
inline V      mul(V a, V b) { return _mm256_mul_ps(a, b); }
inline V      div(V a, V b) { return _mm256_div_ps(a, b); }
inline V      fma(V a, V b, V c) { return _mm256_fmadd_ps(a, b, c); }
inline V      min(V a, V b) { return _mm256_min_ps(a, b); }
inline V      max(V a, V b) { return _mm256_max_ps(a, b); }
inline V      sqrt(V a) { return _mm256_sqrt_ps(a); }
inline V      and_lt(V x, V lim, V v) { return _mm256_and_ps(_mm256_cmp_ps(x, lim, _CMP_LT_OQ), v); }
inline float  hsum(V v) {
    __m128 s = _mm_add_ps(_mm256_castps256_ps128(v), _mm256_extractf128_ps(v, 1));
    s        = _mm_add_ps(s, _mm_movehl_ps(s, s));
    s        = _mm_add_ss(s, _mm_shuffle_ps(s, s, 1));
    return _mm_cvtss_f32(s);
}
#elif defined(USE_NEON)
using V               = float32x4_t;
constexpr int W       = 4;
inline V      load(const float* p) { return vld1q_f32(p); }
inline void   store(float* p, V v) { vst1q_f32(p, v); }
inline V      set1(float f) { return vdupq_n_f32(f); }
inline V      zero() { return vdupq_n_f32(0.0f); }
inline V      add(V a, V b) { return vaddq_f32(a, b); }
inline V      sub(V a, V b) { return vsubq_f32(a, b); }
inline V      mul(V a, V b) { return vmulq_f32(a, b); }
inline V      div(V a, V b) { return vdivq_f32(a, b); }
inline V      fma(V a, V b, V c) { return vfmaq_f32(c, a, b); }
inline V      min(V a, V b) { return vminq_f32(a, b); }
inline V      max(V a, V b) { return vmaxq_f32(a, b); }
inline V      sqrt(V a) { return vsqrtq_f32(a); }
inline V      and_lt(V x, V lim, V v) {
    return vreinterpretq_f32_u32(vandq_u32(vcltq_f32(x, lim), vreinterpretq_u32_f32(v)));
}
inline float hsum(V v) { return vaddvq_f32(v); }
#else
struct V {
    float f;
};
constexpr int W = 1;
inline V      load(const float* p) { return {*p}; }
inline void   store(float* p, V v) { *p = v.f; }
inline V      set1(float f) { return {f}; }
inline V      zero() { return {0.0f}; }
inline V      add(V a, V b) { return {a.f + b.f}; }
inline V      sub(V a, V b) { return {a.f - b.f}; }
inline V      mul(V a, V b) { return {a.f * b.f}; }
inline V      div(V a, V b) { return {a.f / b.f}; }
inline V      fma(V a, V b, V c) { return {a.f * b.f + c.f}; }
inline V      min(V a, V b) { return {std::min(a.f, b.f)}; }
inline V      max(V a, V b) { return {std::max(a.f, b.f)}; }
inline V      sqrt(V a) { return {std::sqrt(a.f)}; }
inline V      and_lt(V x, V lim, V v) { return {x.f < lim.f ? v.f : 0.0f}; }
inline float  hsum(V v) { return v.f; }
#endif
static_assert(L1 % W == 0);

const char* name() {
#if defined(USE_AVX512)
    return "AVX-512";
#elif defined(USE_AVX2)
    return "AVX2";
#elif defined(USE_NEON)
    return "NEON";
#else
    return "scalar";
#endif
}

// dst += src
inline void add_row(float* dst, const float* src) {
    for (int i = 0; i < L1; i += W) store(dst + i, add(load(dst + i), load(src + i)));
}
// sum(screlu(x) * w)
inline float screlu_dot(const float* x, const float* w) {
    const V zero_ = zero(), one = set1(1.0f);
    V       s     = zero();
    for (int i = 0; i < L1; i += W) {
        const V c = min(max(load(x + i), zero_), one);
        s         = fma(mul(c, c), load(w + i), s);
    }
    return hsum(s);
}
// gw += g * screlu(x);  gx = g * w * screlu'(x)
inline void screlu_backward(const float* x, const float* w, float g, float* gw, float* gx) {
    const V zero_ = zero(), one = set1(1.0f), gv = set1(g), g2 = set1(2.0f * g);
    for (int i = 0; i < L1; i += W) {
        const V xv = load(x + i);
        const V c  = min(max(xv, zero_), one);
        store(gw + i, fma(gv, mul(c, c), load(gw + i)));
        store(gx + i, mul(mul(g2, load(w + i)), and_lt(xv, one, c)));
    }
}
}  // namespace simd

// ---- model ----------------------------------------------------------------------
// Parameters are stored as rows of L1 floats:
//   [0, ftRows)          feature-transformer rows ((KB + factoriser) * 768)
//   ftRows               feature-transformer bias
//   ftRows+1 .. +16      output weights, bucket b = rows 2b (stm half) and 2b+1 (nstm half)
//   ftRows+17            output biases (first 8 floats)
struct Layout {
    int kb = 16;
    bool factoriser = true;
    std::uint8_t layout[32];
    int ftRows() const { return (kb + (factoriser ? 1 : 0)) * INPUTS; }
    int biasRow() const { return ftRows(); }
    int outRow(int b) const { return ftRows() + 1 + 2 * b; }
    int outBiasRow() const { return ftRows() + 1 + 2 * OUTPUT_BUCKETS; }
    int rows() const { return outBiasRow() + 1; }
    int bucket(Color persp, Square ksq) const {
        const Square k = persp == WHITE ? ksq : ksq ^ 56;
        const int    f = file_of(k) >= 4 ? 7 - file_of(k) : file_of(k);
        return layout[rank_of(k) * 4 + f];
    }
};

struct AlignedFloats {
    float*      p = nullptr;
    std::size_t n = 0;
    AlignedFloats() = default;
    AlignedFloats(const AlignedFloats&)            = delete;
    AlignedFloats& operator=(const AlignedFloats&) = delete;
    void        alloc(std::size_t count) {
        n = count;
        p = static_cast<float*>(std::aligned_alloc(64, ((count * 4 + 63) / 64) * 64));
        std::memset(p, 0, count * 4);
    }
    ~AlignedFloats() { std::free(p); }
    float* row(int r) const { return p + std::size_t(r) * L1; }
};

struct Sample {
    int   nFeat[COLOR_NB];
    int   feat[COLOR_NB][64];  // bucket rows (+ factoriser rows)
    int   outBucket;
    Color stm;
    float target;
};

bool make_sample(const data::PackedRecord& r, const Layout& L, float wdl, Sample& s) {
    data::Decoded d;
    if (!data::decode(r, d)) return false;
    s.stm       = d.stm;
    s.outBucket = (d.count - 2) / 4;
    if (s.outBucket < 0 || s.outBucket >= OUTPUT_BUCKETS) return false;
    for (Color persp : {WHITE, BLACK}) {
        const Square ksq = d.king[persp];
        const int    b   = L.bucket(persp, ksq);
        int          n   = 0;
        for (int i = 0; i < d.count; ++i) {
            const int idx = nnue::feature_index(persp, ksq, d.pc[i], d.sq[i], b);
            s.feat[persp][n++] = idx;
            if (L.factoriser) s.feat[persp][n++] = L.kb * INPUTS + (idx - b * INPUTS);
        }
        s.nFeat[persp] = n;
    }
    const float score  = float(d.stm == WHITE ? r.score : -r.score);
    const float evalT  = 1.0f / (1.0f + std::exp(-score / SCALE));
    float       weight = wdl;
    float       res    = 0.5f;
    if (r.result <= 2) {
        res = r.result * 0.5f;
        if (d.stm == BLACK) res = 1.0f - res;
    } else
        weight = 0.0f;
    s.target = (1.0f - weight) * evalT + weight * res;
    return true;
}

struct Model {
    Layout        L;
    AlignedFloats p, m, v;

    void init(std::uint64_t seed) {
        p.alloc(std::size_t(L.rows()) * L1);
        m.alloc(p.n);
        v.alloc(p.n);
        std::mt19937_64                       rng(seed);
        std::uniform_real_distribution<float> ft(-1.0f / std::sqrt(float(INPUTS)), 1.0f / std::sqrt(float(INPUTS)));
        std::uniform_real_distribution<float> out(-1.0f / std::sqrt(float(2 * L1)), 1.0f / std::sqrt(float(2 * L1)));
        const int firstRandom = L.factoriser ? L.kb * INPUTS : 0;  // with a factoriser, buckets start at 0
        for (int r = firstRandom; r < L.ftRows(); ++r)
            for (int i = 0; i < L1; ++i) p.row(r)[i] = ft(rng);
        for (int b = 0; b < 2 * OUTPUT_BUCKETS; ++b)
            for (int i = 0; i < L1; ++i) p.row(L.outRow(0) + b)[i] = out(rng);
    }

    // Accumulators for both perspectives; returns the raw output (eval / SCALE).
    float forward(const Sample& s, float* accW, float* accB) const {
        float* acc[2] = {accW, accB};
        for (Color c : {WHITE, BLACK}) {
            std::memcpy(acc[c], p.row(L.biasRow()), L1 * 4);
            for (int i = 0; i < s.nFeat[c]; ++i) simd::add_row(acc[c], p.row(s.feat[c][i]));
        }
        const float* w = p.row(L.outRow(s.outBucket));
        return simd::screlu_dot(acc[s.stm], w) + simd::screlu_dot(acc[~s.stm], w + L1) +
               p.row(L.outBiasRow())[s.outBucket];
    }
};

struct ThreadGrad {
    AlignedFloats        g;
    std::vector<uint8_t> touched;
    AlignedFloats        scratch;  // accW, accB, gradW, gradB
    double               loss  = 0;
    std::size_t          count = 0;
};

double sigmoid(double x) { return 1.0 / (1.0 + std::exp(-x)); }

// Forward + backward for samples [begin, end) of the batch.
void accumulate(const Model& M, const std::vector<data::PackedRecord>& recs, const std::uint32_t* idx,
                std::size_t begin, std::size_t end, float wdl, ThreadGrad& T) {
    const Layout& L    = M.L;
    float*        accs = T.scratch.p;
    float*        acc[2]  = {accs, accs + L1};
    float*        gacc[2] = {accs + 2 * L1, accs + 3 * L1};
    Sample        s;
    for (std::size_t k = begin; k < end; ++k) {
        if (!make_sample(recs[idx[k]], L, wdl, s)) continue;
        const float  y    = M.forward(s, acc[WHITE], acc[BLACK]);
        const double pr   = sigmoid(y);
        const double diff = pr - s.target;
        T.loss += diff * diff;
        T.count++;
        const float g = float(2.0 * diff * pr * (1.0 - pr));

        const int outRow = L.outRow(s.outBucket);
        float*    gw     = T.g.row(outRow);
        const float* w   = M.p.row(outRow);
        simd::screlu_backward(acc[s.stm], w, g, gw, gacc[s.stm]);
        simd::screlu_backward(acc[~s.stm], w + L1, g, gw + L1, gacc[~s.stm]);
        T.g.row(L.outBiasRow())[s.outBucket] += g;

        float* gb = T.g.row(L.biasRow());
        for (Color c : {WHITE, BLACK}) {
            simd::add_row(gb, gacc[c]);
            for (int i = 0; i < s.nFeat[c]; ++i) {
                simd::add_row(T.g.row(s.feat[c][i]), gacc[c]);
                T.touched[std::size_t(s.feat[c][i])] = 1;
            }
        }
    }
}

// Reduce thread gradients over rows [r0, r1) and apply AdamW.
void adam_rows(Model& M, std::vector<ThreadGrad>& TG, int r0, int r1, float lr, float wd, float b1c, float b2c,
               float invBatch) {
    using namespace simd;
    constexpr float B1 = 0.9f, B2 = 0.999f, EPS = 1e-8f;
    alignas(64) float g[L1];
    const int         ftRows = M.L.ftRows();
    const V vB1 = set1(B1), vB1c = set1(1.0f - B1), vB2 = set1(B2), vB2c = set1(1.0f - B2), vEps = set1(EPS),
            vLr = set1(lr), vDecay = set1(1.0f - lr * wd), vInvB = set1(invBatch), vS1 = set1(1.0f / b1c),
            vS2 = set1(1.0f / b2c), vClip = set1(CLIP), vNClip = set1(-CLIP);
    for (int r = r0; r < r1; ++r) {
        const bool isBias = r == M.L.biasRow() || r == M.L.outBiasRow();
        const bool alwaysTouched = r >= ftRows;
        std::memset(g, 0, sizeof(g));
        for (auto& T : TG)
            if (alwaysTouched || T.touched[std::size_t(r)]) {
                float* tg = T.g.row(r);
                add_row(g, tg);
                std::memset(tg, 0, L1 * 4);
                if (!alwaysTouched) T.touched[std::size_t(r)] = 0;
            }
        float* p = M.p.row(r);
        float* m = M.m.row(r);
        float* v = M.v.row(r);
        const V decay = isBias ? set1(1.0f) : vDecay;
        for (int i = 0; i < L1; i += W) {
            const V gi = mul(load(g + i), vInvB);
            const V mi = fma(vB1, load(m + i), mul(vB1c, gi));
            const V vi = fma(vB2, load(v + i), mul(vB2c, mul(gi, gi)));
            store(m + i, mi);
            store(v + i, vi);
            const V step = div(mul(mi, vS1), add(sqrt(mul(vi, vS2)), vEps));
            V       pi   = sub(mul(load(p + i), decay), mul(vLr, step));
            if (!isBias) pi = min(max(pi, vNClip), vClip);
            store(p + i, pi);
        }
    }
}

template<typename F>
void parallel(int threads, F&& f) {
    std::vector<std::thread> pool;
    for (int t = 1; t < threads; ++t) pool.emplace_back(f, t);
    f(0);
    for (auto& th : pool) th.join();
}

double validation_loss(const Model& M, const std::vector<data::PackedRecord>& recs,
                       const std::vector<std::uint32_t>& val, float wdl, int threads) {
    std::vector<double>      loss(std::size_t(threads), 0.0);
    std::vector<std::size_t> cnt(std::size_t(threads), 0);
    parallel(threads, [&](int t) {
        AlignedFloats acc;
        acc.alloc(2 * L1);
        Sample s;
        for (std::size_t k = std::size_t(t); k < val.size(); k += std::size_t(threads)) {
            if (!make_sample(recs[val[k]], M.L, wdl, s)) continue;
            const double d = sigmoid(M.forward(s, acc.p, acc.p + L1)) - s.target;
            loss[std::size_t(t)] += d * d;
            cnt[std::size_t(t)]++;
        }
    });
    double      l = 0;
    std::size_t c = 0;
    for (int t = 0; t < threads; ++t) l += loss[std::size_t(t)], c += cnt[std::size_t(t)];
    return c ? l / double(c) : 0.0;
}

bool export_net(const Model& M, const std::string& path) {
    const Layout& L = M.L;
    nnue::FileHeader h{};
    h.magic         = nnue::MAGIC;
    h.version       = nnue::VERSION;
    h.kingBuckets   = std::uint32_t(L.kb);
    h.l1            = L1;
    h.outputBuckets = OUTPUT_BUCKETS;
    std::memcpy(h.layout, L.layout, 32);

    auto q16 = [](float x, float s) {
        return std::int16_t(std::clamp(std::lround(x * s), -32767L, 32767L));
    };
    std::vector<std::int16_t> ft(std::size_t(L.kb) * INPUTS * L1);
    for (int b = 0; b < L.kb; ++b)
        for (int f = 0; f < INPUTS; ++f) {
            const float* row    = M.p.row(b * INPUTS + f);
            const float* factor = L.factoriser ? M.p.row(L.kb * INPUTS + f) : nullptr;
            for (int i = 0; i < L1; ++i)
                ft[(std::size_t(b) * INPUTS + std::size_t(f)) * L1 + std::size_t(i)] =
                    q16(row[i] + (factor ? factor[i] : 0.0f), float(nnue::QA));
        }
    std::vector<std::int16_t> ftBias(L1);
    for (int i = 0; i < L1; ++i) ftBias[std::size_t(i)] = q16(M.p.row(L.biasRow())[i], float(nnue::QA));
    std::vector<std::int8_t> out(std::size_t(OUTPUT_BUCKETS) * 2 * L1);
    for (int b = 0; b < OUTPUT_BUCKETS; ++b)
        for (int i = 0; i < 2 * L1; ++i)
            out[std::size_t(b) * 2 * L1 + std::size_t(i)] =
                std::int8_t(std::clamp(std::lround(M.p.row(L.outRow(b))[i] * nnue::QB), -127L, 127L));
    std::int32_t outBias[OUTPUT_BUCKETS];
    for (int b = 0; b < OUTPUT_BUCKETS; ++b)
        outBias[b] = std::int32_t(std::lround(double(M.p.row(L.outBiasRow())[b]) * nnue::QA * nnue::QB));

    const std::string tmp = path + ".tmp";
    std::FILE*        f   = std::fopen(tmp.c_str(), "wb");
    if (!f) return false;
    bool ok = std::fwrite(&h, sizeof(h), 1, f) == 1;
    ok      = ok && std::fwrite(ft.data(), 2, ft.size(), f) == ft.size();
    ok      = ok && std::fwrite(ftBias.data(), 2, ftBias.size(), f) == ftBias.size();
    ok      = ok && std::fwrite(out.data(), 1, out.size(), f) == out.size();
    ok      = ok && std::fwrite(outBias, 4, OUTPUT_BUCKETS, f) == OUTPUT_BUCKETS;
    ok      = (std::fclose(f) == 0) && ok;
    return ok && std::rename(tmp.c_str(), path.c_str()) == 0;
}

// Mean |float eval - quantised engine eval| in centipawns over some validation positions.
double quantisation_error(const Model& M, const std::vector<data::PackedRecord>& recs,
                          const std::vector<std::uint32_t>& val, const std::string& path) {
    std::string err;
    if (!nnue::load_from_file(path, &err)) {
        std::printf("  re-load of %s failed: %s\n", path.c_str(), err.c_str());
        return -1;
    }
    AlignedFloats acc;
    acc.alloc(2 * L1);
    double      sum = 0;
    std::size_t n   = 0;
    Sample      s;
    for (std::size_t k = 0; k < val.size() && n < 2000; ++k) {
        const auto& r = recs[val[k]];
        if (!make_sample(r, M.L, 0.0f, s)) continue;
        Position pos;
        if (!pos.set(data::to_fen(r))) continue;
        const double fl = double(M.forward(s, acc.p, acc.p + L1)) * SCALE;
        sum += std::abs(fl - nnue::evaluate_full(pos));
        ++n;
    }
    return n ? sum / double(n) : -1;
}

}  // namespace

int run_train(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: engine train <data.bin> <output.nnue> [options]\n");
        return 1;
    }
    const std::string dataPath = argv[0], outPath = argv[1];
    int               epochs = 10, batch = 16384, buckets = 16, threads = int(std::thread::hardware_concurrency());
    float             lr = 0.001f, wd = 0.01f, wdl = 0.25f;
    bool              factoriser = true;
    std::uint64_t     seed = 1, maxPositions = 0;
    for (int i = 2; i < argc; ++i) {
        const std::string a    = argv[i];
        auto              next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : "0"; };
        if (a == "--epochs") epochs = std::atoi(next());
        else if (a == "--lr") lr = float(std::atof(next()));
        else if (a == "--wd") wd = float(std::atof(next()));
        else if (a == "--wdl") wdl = float(std::atof(next()));
        else if (a == "--batch") batch = std::atoi(next());
        else if (a == "--buckets") buckets = std::atoi(next());
        else if (a == "--threads") threads = std::atoi(next());
        else if (a == "--seed") seed = std::strtoull(next(), nullptr, 10);
        else if (a == "--max-positions") maxPositions = std::strtoull(next(), nullptr, 10);
        else if (a == "--no-factoriser") factoriser = false;
        else {
            std::fprintf(stderr, "train: unknown option %s\n", a.c_str());
            return 1;
        }
    }
    threads = std::max(1, threads);
    batch   = std::max(256, batch);
    if (buckets != 1 && buckets != 4 && buckets != 16) {
        std::fprintf(stderr, "train: --buckets must be 1, 4 or 16\n");
        return 1;
    }

    // ---- data ---------------------------------------------------------------
    // dataPath may list several files separated by commas; they are read in order.
    std::vector<std::string> files;
    for (std::size_t b = 0; b <= dataPath.size();) {
        const std::size_t e = std::min(dataPath.find(',', b), dataPath.size());
        if (e > b) files.push_back(dataPath.substr(b, e - b));
        b = e + 1;
    }
    std::vector<std::size_t> sizes;
    std::size_t              count = 0;
    for (const auto& path : files) {
        std::FILE* f = std::fopen(path.c_str(), "rb");
        if (!f) {
            std::fprintf(stderr, "train: cannot open %s\n", path.c_str());
            return 1;
        }
        std::fseek(f, 0, SEEK_END);
        sizes.push_back(std::size_t(std::ftell(f)) / sizeof(data::PackedRecord));  // ignore a torn tail
        std::fclose(f);
        count += sizes.back();
    }
    if (maxPositions && count > maxPositions) count = std::size_t(maxPositions);
    std::vector<data::PackedRecord> recs(count);
    for (std::size_t i = 0, at = 0; i < files.size() && at < count; ++i) {
        const std::size_t n = std::min(sizes[i], count - at);
        std::FILE*        f = std::fopen(files[i].c_str(), "rb");
        const bool        ok = f && std::fread(recs.data() + at, sizeof(data::PackedRecord), n, f) == n;
        if (f) std::fclose(f);
        if (!ok) {
            std::fprintf(stderr, "train: short read from %s\n", files[i].c_str());
            return 1;
        }
        at += n;
    }
    if (count < 1000) {
        std::fprintf(stderr, "train: need at least 1000 records (got %zu)\n", count);
        return 1;
    }

    std::mt19937_64            rng(seed);
    std::vector<std::uint32_t> order(count);
    for (std::size_t i = 0; i < count; ++i) order[i] = std::uint32_t(i);
    std::shuffle(order.begin(), order.end(), rng);
    const std::size_t          valCount = std::max<std::size_t>(count / 100, 500);
    std::vector<std::uint32_t> val(order.end() - std::ptrdiff_t(valCount), order.end());
    order.resize(count - valCount);
    batch = std::min(batch, int(order.size()));  // tiny data sets: one batch is the whole set

    // ---- model --------------------------------------------------------------
    Model M;
    M.L.kb         = buckets;
    M.L.factoriser = factoriser && buckets > 1;
    for (int i = 0; i < 32; ++i) {
        const int rank = i / 4, file = i % 4;
        M.L.layout[i] = buckets == 16 ? nnue::Layout16[i]
                      : buckets == 4  ? std::uint8_t(rank == 0 ? (file < 2 ? 0 : 1) : rank == 1 ? 2 : 3)
                                      : 0;
    }
    M.init(seed * 0x9E3779B97F4A7C15ULL + 7);

    std::vector<ThreadGrad> TG(static_cast<std::size_t>(threads));
    for (auto& T : TG) {
        T.g.alloc(M.p.n);
        T.touched.assign(std::size_t(M.L.rows()), 0);
        T.scratch.alloc(4 * L1);
    }

    const std::size_t batchesPerEpoch = std::max<std::size_t>(1, order.size() / std::size_t(batch));
    const std::size_t totalBatches    = batchesPerEpoch * std::size_t(epochs);
    std::printf("train: %zu train + %zu validation positions, %d epochs x %zu batches of %d\n", order.size(),
                val.size(), epochs, batchesPerEpoch, batch);
    std::printf("       %d king buckets%s, lr %g, wd %g, wdl %g, %d threads, %s kernels, %.0f MB params\n", buckets,
                M.L.factoriser ? " + factoriser" : "", double(lr), double(wd), double(wdl), threads, simd::name(),
                double(M.p.n) * 4 / 1e6);
    std::printf("epoch 0  val loss %.6f\n", validation_loss(M, recs, val, wdl, threads));
    std::fflush(stdout);

    std::size_t step = 0;
    const auto  t0   = std::chrono::steady_clock::now();
    for (int epoch = 1; epoch <= epochs; ++epoch) {
        std::shuffle(order.begin(), order.end(), rng);
        double      epochLoss = 0;
        std::size_t epochCnt  = 0;
        for (std::size_t bi = 0; bi < batchesPerEpoch; ++bi, ++step) {
            const std::uint32_t* idx      = order.data() + bi * std::size_t(batch);
            const float          progress = float(step) / float(totalBatches);
            const float curLr = lr * (0.05f + 0.95f * 0.5f * (1.0f + std::cos(3.14159265f * progress)));
            const float b1c   = 1.0f - std::pow(0.9f, float(step + 1));
            const float b2c   = 1.0f - std::pow(0.999f, float(step + 1));

            parallel(threads, [&](int t) {
                const std::size_t per = (std::size_t(batch) + std::size_t(threads) - 1) / std::size_t(threads);
                const std::size_t b0  = std::min(std::size_t(batch), per * std::size_t(t));
                const std::size_t b1  = std::min(std::size_t(batch), b0 + per);
                accumulate(M, recs, idx, b0, b1, wdl, TG[std::size_t(t)]);
            });
            std::size_t used = 0;
            for (auto& T : TG) {
                epochLoss += T.loss;
                epochCnt += T.count;
                used += T.count;
                T.loss  = 0;
                T.count = 0;
            }
            const float invB = 1.0f / float(std::max<std::size_t>(used, 1));
            parallel(threads, [&](int t) {
                const int rows = M.L.rows();
                const int r0   = int(std::int64_t(rows) * t / threads);
                const int r1   = int(std::int64_t(rows) * (t + 1) / threads);
                adam_rows(M, TG, r0, r1, curLr, wd, b1c, b2c, invB);
            });

            if ((bi + 1) % 100 == 0 || bi + 1 == batchesPerEpoch) {
                const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                std::printf("\r  epoch %d  batch %zu/%zu  loss %.6f  lr %.2e  %.0f pos/s   ", epoch, bi + 1,
                            batchesPerEpoch, epochLoss / double(std::max<std::size_t>(epochCnt, 1)), double(curLr),
                            double(step + 1) * batch / secs);
                std::fflush(stdout);
            }
        }
        const double vl = validation_loss(M, recs, val, wdl, threads);
        const bool   ok = export_net(M, outPath);
        const double qe = ok ? quantisation_error(M, recs, val, outPath) : -1;
        std::printf("\nepoch %d  train loss %.6f  val loss %.6f  %s  quantisation error %.2f cp\n", epoch,
                    epochLoss / double(std::max<std::size_t>(epochCnt, 1)), vl,
                    ok ? ("saved " + outPath).c_str() : "SAVE FAILED", qe);
        std::fflush(stdout);
        if (!ok) return 1;
    }
    return 0;
}

}  // namespace eng
