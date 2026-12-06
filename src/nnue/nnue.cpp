#include "nnue.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <vector>

#if defined(USE_AVX2) || defined(USE_AVX512)
#include <immintrin.h>
#elif defined(USE_NEON)
#include <arm_neon.h>
#endif

// ---------------------------------------------------------------------------
// Embedded default network (assembler .incbin, no generated source file).
// ---------------------------------------------------------------------------
#if defined(ENGINE_EMBEDDED_NET)
#if defined(__APPLE__)
asm(".const_data\n.globl _g_embeddedNet\n.balign 64\n_g_embeddedNet:\n.incbin \"" ENGINE_EMBEDDED_NET
    "\"\n.globl _g_embeddedNetEnd\n_g_embeddedNetEnd:\n.byte 0\n.text\n");
#else
asm(".section .rodata\n.globl g_embeddedNet\n.balign 64\ng_embeddedNet:\n.incbin \"" ENGINE_EMBEDDED_NET
    "\"\n.globl g_embeddedNetEnd\ng_embeddedNetEnd:\n.byte 0\n.previous\n");
#endif
extern "C" const unsigned char g_embeddedNet[];
extern "C" const unsigned char g_embeddedNetEnd[];
#endif

namespace eng::nnue {

namespace {

Network     g_net;
bool        g_loaded = false;
std::string g_desc   = "none";

// ---------------------------------------------------------------------------
// SIMD kernels
// ---------------------------------------------------------------------------
#if defined(USE_AVX512)
using vec_t              = __m512i;
constexpr int VEC_I16    = 32;
inline vec_t vload(const std::int16_t* p) { return _mm512_load_si512(reinterpret_cast<const void*>(p)); }
inline void  vstore(std::int16_t* p, vec_t v) { _mm512_store_si512(reinterpret_cast<void*>(p), v); }
inline vec_t vadd(vec_t a, vec_t b) { return _mm512_add_epi16(a, b); }
inline vec_t vsub(vec_t a, vec_t b) { return _mm512_sub_epi16(a, b); }
#elif defined(USE_AVX2)
using vec_t              = __m256i;
constexpr int VEC_I16    = 16;
inline vec_t vload(const std::int16_t* p) { return _mm256_load_si256(reinterpret_cast<const vec_t*>(p)); }
inline void  vstore(std::int16_t* p, vec_t v) { _mm256_store_si256(reinterpret_cast<vec_t*>(p), v); }
inline vec_t vadd(vec_t a, vec_t b) { return _mm256_add_epi16(a, b); }
inline vec_t vsub(vec_t a, vec_t b) { return _mm256_sub_epi16(a, b); }
#elif defined(USE_NEON)
using vec_t              = int16x8_t;
constexpr int VEC_I16    = 8;
inline vec_t vload(const std::int16_t* p) { return vld1q_s16(p); }
inline void  vstore(std::int16_t* p, vec_t v) { vst1q_s16(p, v); }
inline vec_t vadd(vec_t a, vec_t b) { return vaddq_s16(a, b); }
inline vec_t vsub(vec_t a, vec_t b) { return vsubq_s16(a, b); }
#endif

inline const std::int16_t* ft_row(int feature) { return g_net.ftWeights.get() + std::size_t(feature) * L1; }

// out = in + sum(rows[adds]) - sum(rows[subs])  (out may alias in)
void apply_rows(std::int16_t* out, const std::int16_t* in, const int* adds, int nAdd, const int* subs, int nSub) {
#if defined(USE_AVX512) || defined(USE_AVX2) || defined(USE_NEON)
    for (int i = 0; i < L1; i += VEC_I16) {
        vec_t v = vload(in + i);
        for (int k = 0; k < nAdd; ++k) v = vadd(v, vload(ft_row(adds[k]) + i));
        for (int k = 0; k < nSub; ++k) v = vsub(v, vload(ft_row(subs[k]) + i));
        vstore(out + i, v);
    }
#else
    for (int i = 0; i < L1; ++i) {
        int v = in[i];
        for (int k = 0; k < nAdd; ++k) v += ft_row(adds[k])[i];
        for (int k = 0; k < nSub; ++k) v -= ft_row(subs[k])[i];
        out[i] = std::int16_t(v);
    }
#endif
}

inline std::int32_t finalize(std::int64_t sum, int bucket) {
    const std::int64_t out = sum / QA + g_net.outBias[bucket];
    return std::int32_t(out * SCALE / (QA * QB));
}

}  // namespace

const char* simd_name() {
#if defined(USE_AVX512) && defined(USE_VNNI)
    return "AVX-512 VNNI";
#elif defined(USE_AVX512)
    return "AVX-512";
#elif defined(USE_AVX2) && defined(USE_AVXVNNI)
    return "AVX2 + AVX-VNNI";
#elif defined(USE_AVX2)
    return "AVX2";
#elif defined(USE_NEON)
    return "NEON";
#else
    return "scalar";
#endif
}

std::int32_t forward_scalar(const std::int16_t* stmAcc, const std::int16_t* nstmAcc, int bucket) {
    const std::int16_t* w   = g_net.outWeights[bucket];
    std::int64_t        sum = 0;
    for (int i = 0; i < L1; ++i) {
        const int v = std::clamp<int>(stmAcc[i], 0, QA);
        sum += std::int64_t(std::int16_t(v * w[i])) * v;
    }
    for (int i = 0; i < L1; ++i) {
        const int v = std::clamp<int>(nstmAcc[i], 0, QA);
        sum += std::int64_t(std::int16_t(v * w[L1 + i])) * v;
    }
    return finalize(sum, bucket);
}

std::int32_t forward(const std::int16_t* stmAcc, const std::int16_t* nstmAcc, int bucket) {
#if defined(USE_AVX512) || defined(USE_AVX2) || defined(USE_NEON)
    const std::int16_t* w = g_net.outWeights[bucket];
#endif
#if defined(USE_AVX512)
    const __m512i zero = _mm512_setzero_si512(), qa = _mm512_set1_epi16(QA);
    __m512i       sum  = _mm512_setzero_si512();
    auto          half = [&](const std::int16_t* acc, const std::int16_t* ww) {
        for (int i = 0; i < L1; i += 32) {
            const __m512i v = _mm512_min_epi16(_mm512_max_epi16(vload(acc + i), zero), qa);
            const __m512i p = _mm512_mullo_epi16(v, vload(ww + i));  // v*w fits in int16
#if defined(USE_VNNI)
            sum = _mm512_dpwssd_epi32(sum, p, v);
#else
            sum = _mm512_add_epi32(sum, _mm512_madd_epi16(p, v));
#endif
        }
    };
    half(stmAcc, w);
    half(nstmAcc, w + L1);
    return finalize(_mm512_reduce_add_epi32(sum), bucket);
#elif defined(USE_AVX2)
    const __m256i zero = _mm256_setzero_si256(), qa = _mm256_set1_epi16(QA);
    __m256i       sum  = _mm256_setzero_si256();
    auto          half = [&](const std::int16_t* acc, const std::int16_t* ww) {
        for (int i = 0; i < L1; i += 16) {
            const __m256i v = _mm256_min_epi16(_mm256_max_epi16(vload(acc + i), zero), qa);
            const __m256i p = _mm256_mullo_epi16(v, vload(ww + i));
#if defined(USE_AVXVNNI)
            sum = _mm256_dpwssd_avx_epi32(sum, p, v);
#else
            sum = _mm256_add_epi32(sum, _mm256_madd_epi16(p, v));
#endif
        }
    };
    half(stmAcc, w);
    half(nstmAcc, w + L1);
    __m128i s = _mm_add_epi32(_mm256_castsi256_si128(sum), _mm256_extracti128_si256(sum, 1));
    s         = _mm_add_epi32(s, _mm_shuffle_epi32(s, 0x4E));
    s         = _mm_add_epi32(s, _mm_shuffle_epi32(s, 0xB1));
    return finalize(_mm_cvtsi128_si32(s), bucket);
#elif defined(USE_NEON)
    const int16x8_t zero = vdupq_n_s16(0), qa = vdupq_n_s16(QA);
    int32x4_t       sum  = vdupq_n_s32(0);
    auto            half = [&](const std::int16_t* acc, const std::int16_t* ww) {
        for (int i = 0; i < L1; i += 8) {
            const int16x8_t v = vminq_s16(vmaxq_s16(vld1q_s16(acc + i), zero), qa);
            const int16x8_t p = vmulq_s16(v, vld1q_s16(ww + i));
            sum               = vmlal_s16(sum, vget_low_s16(p), vget_low_s16(v));
            sum               = vmlal_high_s16(sum, p, v);
        }
    };
    half(stmAcc, w);
    half(nstmAcc, w + L1);
    return finalize(vaddvq_s32(sum), bucket);
#else
    return forward_scalar(stmAcc, nstmAcc, bucket);
#endif
}

// ---------------------------------------------------------------------------
// Loading
// ---------------------------------------------------------------------------
bool load_from_memory(const unsigned char* data, std::size_t size, std::string* error) {
    auto fail = [&](const char* msg) {
        if (error) *error = msg;
        return false;
    };
    FileHeader h;
    if (size < sizeof(FileHeader)) return fail("file too small");
    std::memcpy(&h, data, sizeof(h));
    if (h.magic != MAGIC) return fail("bad magic (not a Halcyon NNUE file)");
    if (h.version != VERSION) return fail("unsupported version");
    if (h.l1 != L1 || h.outputBuckets != OUTPUT_BUCKETS) return fail("topology mismatch (L1 / output buckets)");
    if (h.kingBuckets < 1 || h.kingBuckets > MAX_KING_BUCKETS) return fail("bad king bucket count");
    for (auto b : h.layout)
        if (b >= h.kingBuckets) return fail("bad king bucket layout");

    const std::size_t ftCount = std::size_t(h.kingBuckets) * INPUTS * L1;
    const std::size_t expect  = sizeof(FileHeader) + ftCount * 2 + L1 * 2 + OUTPUT_BUCKETS * 2 * L1 + OUTPUT_BUCKETS * 4;
    if (size != expect) return fail("file size does not match header");

    auto* ft = static_cast<std::int16_t*>(std::aligned_alloc(64, ftCount * 2));
    if (!ft) return fail("out of memory");
    const unsigned char* p = data + sizeof(FileHeader);
    std::memcpy(ft, p, ftCount * 2);
    p += ftCount * 2;

    g_net.ftWeights = decltype(g_net.ftWeights)(ft, std::free);
    g_net.kingBuckets = int(h.kingBuckets);
    std::memcpy(g_net.layout, h.layout, 32);
    std::memcpy(g_net.ftBias, p, L1 * 2);
    p += L1 * 2;
    for (int b = 0; b < OUTPUT_BUCKETS; ++b)
        for (int i = 0; i < 2 * L1; ++i) g_net.outWeights[b][i] = std::int8_t(*p++);
    std::memcpy(g_net.outBias, p, OUTPUT_BUCKETS * 4);
    g_loaded = true;
    return true;
}

bool load_from_file(const std::string& path, std::string* error) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) {
        if (error) *error = "cannot open " + path;
        return false;
    }
    const std::size_t          size = std::size_t(f.tellg());
    std::vector<unsigned char> buf(size);
    f.seekg(0);
    f.read(reinterpret_cast<char*>(buf.data()), std::streamsize(size));
    if (!load_from_memory(buf.data(), size, error)) return false;
    g_desc = path + ", " + std::to_string(g_net.kingBuckets) + " king bucket(s)";
    return true;
}

bool load_embedded() {
#if defined(ENGINE_EMBEDDED_NET)
    if (!load_from_memory(g_embeddedNet, std::size_t(g_embeddedNetEnd - g_embeddedNet))) return false;
    g_desc = "embedded net, " + std::to_string(g_net.kingBuckets) + " king bucket(s)";
    return true;
#else
    return false;
#endif
}

bool           is_loaded() { return g_loaded; }
std::string    description() { return g_loaded ? g_desc : "none (classical evaluation)"; }
const Network& network() { return g_net; }

// ---------------------------------------------------------------------------
// Finny table
// ---------------------------------------------------------------------------
void FinnyTable::reset() {
    for (auto& side : entries_)
        for (auto& e : side) e.valid = false;
}

void FinnyTable::refresh(const Position& pos, Color persp, Accumulator& acc) {
    const Square ksq    = pos.king_sq(persp);
    const int    key    = bucket_key(g_net, persp, ksq);
    const int    bucket = key / 2;
    Entry&       e      = entries_[persp][key];
    if (!e.valid) {
        std::memcpy(e.acc, g_net.ftBias, sizeof(e.acc));
        std::memset(e.byColor, 0, sizeof(e.byColor));
        std::memset(e.byType, 0, sizeof(e.byType));
        e.valid = true;
    }

    int adds[32], subs[32], nAdd = 0, nSub = 0;
    auto flush = [&] {
        apply_rows(e.acc, e.acc, adds, nAdd, subs, nSub);
        nAdd = nSub = 0;
    };
    for (Color c : {WHITE, BLACK})
        for (int pt = PAWN; pt <= KING; ++pt) {
            const Bitboard cur = pos.pieces(c, PieceType(pt));
            const Bitboard old = e.byColor[c] & e.byType[pt];
            const Piece    pc  = make_piece(c, PieceType(pt));
            for (Bitboard b = cur & ~old; b;) {
                adds[nAdd++] = feature_index(persp, ksq, pc, pop_lsb(b), bucket);
                if (nAdd == 32) flush();
            }
            for (Bitboard b = old & ~cur; b;) {
                subs[nSub++] = feature_index(persp, ksq, pc, pop_lsb(b), bucket);
                if (nSub == 32) flush();
            }
        }
    if (nAdd || nSub) flush();

    for (Color c : {WHITE, BLACK}) e.byColor[c] = pos.pieces(c);
    for (int pt = PAWN; pt <= KING; ++pt) e.byType[pt] = pos.pieces(PieceType(pt));
    std::memcpy(acc.v[persp], e.acc, sizeof(e.acc));
    acc.computed[persp] = true;
}

// ---------------------------------------------------------------------------
// Accumulator stack
// ---------------------------------------------------------------------------
void AccumulatorStack::reset(const Position& pos) {
    top_ = 0;
    Accumulator& a = stack_[0];
    a.computed[WHITE] = a.computed[BLACK] = false;
    a.dirty.count = 0;
    a.king[WHITE] = pos.king_sq(WHITE);
    a.king[BLACK] = pos.king_sq(BLACK);
}

void AccumulatorStack::update(Color persp, const Position& pos, FinnyTable& finny) {
    // Walk back to the most recent computed entry; a bucket/mirror-changing
    // king move of this perspective forces a (Finny) refresh instead.
    int i = top_;
    for (;;) {
        if (stack_[i].computed[persp]) break;
        const DirtyPiece& d = stack_[i].dirty;
        if (i == 0
            || (d.count && d.pc[0] == make_piece(persp, KING)
                && bucket_key(g_net, persp, d.from[0]) != bucket_key(g_net, persp, d.to[0]))) {
            finny.refresh(pos, persp, stack_[top_]);
            return;
        }
        --i;
    }
    for (int j = i + 1; j <= top_; ++j) {
        const Accumulator& prev   = stack_[j - 1];
        Accumulator&       cur    = stack_[j];
        const Square       ksq    = cur.king[persp];
        const int          bucket = king_bucket(g_net, persp, ksq);
        int                adds[3], subs[3], nAdd = 0, nSub = 0;
        for (int k = 0; k < cur.dirty.count; ++k) {
            if (cur.dirty.from[k] != SQ_NONE)
                subs[nSub++] = feature_index(persp, ksq, cur.dirty.pc[k], cur.dirty.from[k], bucket);
            if (cur.dirty.to[k] != SQ_NONE)
                adds[nAdd++] = feature_index(persp, ksq, cur.dirty.pc[k], cur.dirty.to[k], bucket);
        }
        apply_rows(cur.v[persp], prev.v[persp], adds, nAdd, subs, nSub);
        cur.computed[persp] = true;
    }
}

int AccumulatorStack::evaluate(const Position& pos, FinnyTable& finny) {
    update(WHITE, pos, finny);
    update(BLACK, pos, finny);
    const Accumulator& a   = stack_[top_];
    const Color        stm = pos.side_to_move();
    return forward(a.v[stm], a.v[~stm], output_bucket(pos));
}

void AccumulatorStack::force_refresh(const Position& pos, FinnyTable& finny) {
    finny.refresh(pos, WHITE, stack_[top_]);
    finny.refresh(pos, BLACK, stack_[top_]);
}

int evaluate_full(const Position& pos) {
    alignas(64) static thread_local std::int16_t acc[COLOR_NB][L1];
    for (Color persp : {WHITE, BLACK}) {
        std::memcpy(acc[persp], g_net.ftBias, sizeof(acc[persp]));
        const Square ksq    = pos.king_sq(persp);
        const int    bucket = king_bucket(g_net, persp, ksq);
        for (Bitboard b = pos.pieces(); b;) {
            const Square s   = pop_lsb(b);
            const int    idx = feature_index(persp, ksq, pos.piece_on(s), s, bucket);
            for (int i = 0; i < L1; ++i) acc[persp][i] = std::int16_t(acc[persp][i] + ft_row(idx)[i]);
        }
    }
    const Color stm = pos.side_to_move();
    return forward_scalar(acc[stm], acc[~stm], output_bucket(pos));
}

}  // namespace eng::nnue
