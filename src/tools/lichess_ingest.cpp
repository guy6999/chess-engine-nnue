// engine lichess-ingest <input> <output.bin> [--min-depth N] [--max N] [--keep-noisy] [--keep-check]
//
// Converts the lichess cloud-evaluation database (lichess_db_eval.jsonl[.zst]) into
// the engine's 32-byte training records, streaming end to end:
//   input  : a local file, "-" for stdin, or an http(s) URL (libcurl);
//            zstd is detected from the frame magic and decompressed on the fly
//   parse  : a zero-allocation scanner over each JSON line (no DOM): the fen and,
//            from the deepest evaluation, the first PV's cp/mate, its first move
//            and the depth
//   filter : depth >= --min-depth (default 40), no mate scores, side to move not
//            in check, best move quiet (both overridable)
//   output : records with the evaluation (White's point of view, as stored by
//            lichess) and result = RESULT_UNKNOWN
// Buffers are allocated once; the steady state performs no heap allocation.

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifdef ENGINE_HAVE_ZSTD
#include <zstd.h>
#endif

#include "board/movegen.h"
#include "board/position.h"
#include "net/http.h"
#include "net/json_scan.h"
#include "nnue/data.h"

namespace eng {

namespace {

struct Options {
    int           minDepth  = 40;
    std::uint64_t max       = 0;
    bool          keepNoisy = false;
    bool          keepCheck = false;
};

struct Stats {
    std::uint64_t lines = 0, kept = 0, badJson = 0, badFen = 0, shallow = 0, mate = 0, check = 0, noisy = 0;
};

using json::find_key;
using json::parse_int;

struct BestEval {
    int              depth = -1;
    bool             isMate = false;
    int              value  = 0;
    std::string_view move;
};

// Parses one line. Each element of "evals" is {"pvs":[{...},...],"knodes":N,"depth":N}:
// it is located by its "pvs" key; within its span the first "cp"/"mate" and "line"
// belong to the first (best) PV.
bool parse_line(const char* b, const char* e, std::string_view& fen, BestEval& best) {
    const char* f = find_key(b, e, "fen");
    if (!f || f >= e || *f != '"') return false;
    const char* fe = static_cast<const char*>(std::memchr(f + 1, '"', std::size_t(e - f - 1)));
    if (!fe) return false;
    fen = std::string_view(f + 1, std::size_t(fe - f - 1));

    const char* p = find_key(fe, e, "pvs");
    while (p) {
        const char* next = find_key(p, e, "pvs");
        const char* end  = next ? next : e;
        int         depth;
        const char* d = find_key(p, end, "depth");
        if (d && parse_int(d, end, depth) && depth > best.depth) {
            const char* cp   = find_key(p, end, "cp");
            const char* mate = find_key(p, end, "mate");
            const char* line = find_key(p, end, "line");
            BestEval    cand;
            cand.depth  = depth;
            cand.isMate = mate && (!cp || mate < cp);
            const char* v = cand.isMate ? mate : cp;
            if (v && parse_int(v, end, cand.value) && line && *line == '"') {
                const char* ms = line + 1;
                const char* me = ms;
                while (me < end && *me != ' ' && *me != '"') ++me;
                cand.move = std::string_view(ms, std::size_t(me - ms));
                best      = cand;
            }
        }
        p = next;
    }
    return best.depth >= 0;
}

class Ingest {
public:
    Ingest(std::FILE* out, const Options& o) : out_(out), opt_(o) {
        line_.reserve(1 << 16);
        recs_.reserve(1 << 15);
#ifdef ENGINE_HAVE_ZSTD
        zbuf_.resize(ZSTD_DStreamOutSize());
#endif
    }
    ~Ingest() {
#ifdef ENGINE_HAVE_ZSTD
        if (zs_) ZSTD_freeDStream(zs_);
#endif
    }

    // Raw input bytes (possibly zstd-compressed). Returns false to stop.
    bool feed(const char* data, std::size_t n) {
        if (mode_ == Mode::Unknown) {
            // Need 4 bytes to sniff the zstd magic (28 B5 2F FD, or a 5x 2A 4D 18 skippable frame).
            while (n && sniffLen_ < 4) sniff_[sniffLen_++] = *data++, --n;
            if (sniffLen_ < 4) return true;
            const auto* u    = reinterpret_cast<const unsigned char*>(sniff_);
            const bool  zstd = (u[0] == 0x28 && u[1] == 0xB5 && u[2] == 0x2F && u[3] == 0xFD) ||
                              ((u[0] & 0xF0) == 0x50 && u[1] == 0x2A && u[2] == 0x4D && u[3] == 0x18);  // skippable frame (pzstd)
            if (zstd) {
#ifdef ENGINE_HAVE_ZSTD
                mode_ = Mode::Zstd;
                zs_   = ZSTD_createDStream();
                ZSTD_initDStream(zs_);
#else
                std::fprintf(stderr, "lichess-ingest: input is zstd-compressed but this build lacks libzstd\n");
                return false;
#endif
            } else
                mode_ = Mode::Plain;
            if (!feed_mode(sniff_, 4)) return false;
        }
        return feed_mode(data, n);
    }

    void finish() {
        if (!line_.empty()) process_line(line_.data(), line_.data() + line_.size());
        line_.clear();
        flush();
    }

    bool         done() const { return opt_.max && stats_.kept >= opt_.max; }
    const Stats& stats() const { return stats_; }
    bool         failed() const { return failed_; }

private:
    enum class Mode { Unknown, Plain, Zstd };

    bool feed_mode(const char* data, std::size_t n) {
        if (mode_ == Mode::Plain) return feed_text(data, n);
#ifdef ENGINE_HAVE_ZSTD
        ZSTD_inBuffer in{data, n, 0};
        while (in.pos < in.size) {
            ZSTD_outBuffer o{zbuf_.data(), zbuf_.size(), 0};
            const std::size_t r = ZSTD_decompressStream(zs_, &o, &in);
            if (ZSTD_isError(r)) {
                std::fprintf(stderr, "lichess-ingest: zstd error: %s\n", ZSTD_getErrorName(r));
                failed_ = true;
                return false;
            }
            if (!feed_text(zbuf_.data(), o.pos)) return false;
        }
#endif
        return true;
    }

    void append_line(const char* p, std::size_t n) {
        if (!n) return;
        const std::size_t old = line_.size();
        line_.resize(old + n);
        std::memcpy(line_.data() + old, p, n);
    }

    bool feed_text(const char* data, std::size_t n) {
        const char* p = data;
        const char* e = data + n;
        while (p < e) {
            const char* nl = static_cast<const char*>(std::memchr(p, '\n', std::size_t(e - p)));
            if (!nl) {
                append_line(p, std::size_t(e - p));
                break;
            }
            if (line_.empty()) process_line(p, nl);
            else {
                append_line(p, std::size_t(nl - p));
                process_line(line_.data(), line_.data() + line_.size());
                line_.clear();
            }
            p = nl + 1;
            if (done()) return false;
        }
        return true;
    }

    void process_line(const char* b, const char* e) {
        if (e > b && e[-1] == '\r') --e;
        if (e == b) return;
        if ((++stats_.lines & ((1u << 22) - 1)) == 0) progress();
        std::string_view fen;
        BestEval         best;
        if (!parse_line(b, e, fen, best)) {
            ++stats_.badJson;
            return;
        }
        if (best.depth < opt_.minDepth) {
            ++stats_.shallow;
            return;
        }
        if (best.isMate) {
            ++stats_.mate;
            return;
        }
        // lichess FENs carry no move counters
        char fenBuf[128];
        if (fen.size() + 6 >= sizeof(fenBuf)) {
            ++stats_.badFen;
            return;
        }
        std::memcpy(fenBuf, fen.data(), fen.size());
        std::memcpy(fenBuf + fen.size(), " 0 1", 5);
        if (!pos_.set(std::string_view(fenBuf, fen.size() + 4)) || popcount(pos_.pieces()) > 32 ||
            popcount(pos_.pieces(KING)) != 2) {  // records hold at most 32 pieces
            ++stats_.badFen;
            return;
        }
        if (!opt_.keepCheck && pos_.in_check()) {
            ++stats_.check;
            return;
        }
        if (!opt_.keepNoisy) {
            const Move m = pos_.parse_uci_move(best.move);
            if (m == Move::none() || pos_.is_noisy(m)) {
                ++stats_.noisy;
                return;
            }
        }
        recs_.push_back(data::pack(pos_, best.value, data::RESULT_UNKNOWN));
        ++stats_.kept;
        if (recs_.size() == recs_.capacity()) flush();
    }

    void flush() {
        if (recs_.empty()) return;
        if (std::fwrite(recs_.data(), sizeof(data::PackedRecord), recs_.size(), out_) != recs_.size()) failed_ = true;
        recs_.clear();
    }

    void progress() const {
        const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0_).count();
        std::fprintf(stderr, "  %llu lines  %llu kept  (%.0f lines/s)\n", (unsigned long long)stats_.lines,
                     (unsigned long long)stats_.kept, double(stats_.lines) / secs);
    }

    std::FILE*                      out_;
    Options                         opt_;
    Stats                           stats_;
    Mode                            mode_ = Mode::Unknown;
    char                            sniff_[4];
    int                             sniffLen_ = 0;
    std::vector<char>               line_;
    std::vector<data::PackedRecord> recs_;
    Position                        pos_;
    bool                            failed_ = false;
    std::chrono::steady_clock::time_point t0_ = std::chrono::steady_clock::now();
#ifdef ENGINE_HAVE_ZSTD
    ZSTD_DStream*     zs_ = nullptr;
    std::vector<char> zbuf_;
#endif
};

}  // namespace

int run_lichess_ingest(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr,
                     "usage: engine lichess-ingest <lichess_db_eval.jsonl[.zst] | URL | -> <output.bin>\n"
                     "       [--min-depth N (40)] [--max N] [--keep-noisy] [--keep-check]\n");
        return 1;
    }
    const std::string input = argv[0], output = argv[1];
    Options           opt;
    for (int i = 2; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--min-depth" && i + 1 < argc) opt.minDepth = std::atoi(argv[++i]);
        else if (a == "--max" && i + 1 < argc) opt.max = std::strtoull(argv[++i], nullptr, 10);
        else if (a == "--keep-noisy") opt.keepNoisy = true;
        else if (a == "--keep-check") opt.keepCheck = true;
        else {
            std::fprintf(stderr, "lichess-ingest: unknown option %s\n", a.c_str());
            return 1;
        }
    }

    std::FILE* out = std::fopen(output.c_str(), "wb");
    if (!out) {
        std::fprintf(stderr, "lichess-ingest: cannot open %s\n", output.c_str());
        return 1;
    }
    Ingest     ing(out, opt);
    const auto t0 = std::chrono::steady_clock::now();
    bool       ok = true;

    if (input.rfind("http://", 0) == 0 || input.rfind("https://", 0) == 0) {
        // Dropped connections resume with a Range request at the exact byte offset; the
        // decompressor and line splitter simply continue with the next bytes.
        std::uint64_t received = 0;
        bool          stopped  = false;
        for (int attempt = 0, backoff = 1;; ++attempt) {
            std::string              err;
            std::vector<std::string> headers;
            if (received) headers.push_back("Range: bytes=" + std::to_string(received) + "-");
            const long status = http::get_stream(
                input, headers,
                [&](const char* d, std::size_t n) {
                    received += n;
                    if (!ing.feed(d, n)) {
                        stopped = true;
                        return false;
                    }
                    return true;
                },
                &err);
            if (stopped || ing.done() || ing.failed()) break;
            if (status == 200 || status == 206) {
                if (err.empty()) break;  // complete
            } else if (status > 0 && status != 206) {
                std::fprintf(stderr, "lichess-ingest: HTTP %ld\n", status);
                ok = false;
                break;
            }
            if (attempt >= 100) {
                std::fprintf(stderr, "lichess-ingest: giving up after %d retries (%s)\n", attempt, err.c_str());
                ok = false;
                break;
            }
            std::fprintf(stderr, "lichess-ingest: connection lost at byte %llu (%s), resuming in %ds\n",
                         (unsigned long long)received, err.c_str(), backoff);
            std::this_thread::sleep_for(std::chrono::seconds(backoff));
            backoff = std::min(backoff * 2, 30);
        }
    } else {
        std::FILE* in = input == "-" ? stdin : std::fopen(input.c_str(), "rb");
        if (!in) {
            std::fprintf(stderr, "lichess-ingest: cannot open %s\n", input.c_str());
            std::fclose(out);
            return 1;
        }
        std::vector<char> buf(1 << 20);
        std::size_t       n;
        while ((n = std::fread(buf.data(), 1, buf.size(), in)) > 0)
            if (!ing.feed(buf.data(), n)) break;
        if (in != stdin) std::fclose(in);
    }
    ing.finish();
    ok = ok && !ing.failed();
    if (std::fclose(out) != 0) ok = false;

    const Stats& s    = ing.stats();
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::printf("lichess-ingest: %llu lines in %.1fs -> %llu records\n", (unsigned long long)s.lines, secs,
                (unsigned long long)s.kept);
    std::printf("  skipped: shallow %llu, mate %llu, in-check %llu, noisy best move %llu, bad json %llu, bad fen %llu\n",
                (unsigned long long)s.shallow, (unsigned long long)s.mate, (unsigned long long)s.check,
                (unsigned long long)s.noisy, (unsigned long long)s.badJson, (unsigned long long)s.badFen);
    return ok ? 0 : 1;
}

}  // namespace eng
