// engine lichess-bot [token] [--threads N] [--hash MB] [--max-games N] [--rated-only] [--no-casual]
//
// A lichess Bot API client that drives the engine in memory (no UCI pipe):
//   * the token comes from the command line or the LICHESS_TOKEN environment
//     variable and is never printed;
//   * GET /api/stream/event: accepts standard and chess960 challenges with a clock
//     (declines correspondence, other variants, and anything while --max-games
//     games are already running), starts a game thread on gameStart;
//   * each game thread owns an Engine, follows /api/bot/game/stream/{id}, searches
//     with the real clock when it is our turn and posts the move;
//   * the account must already be a BOT account: upgrading is irreversible, so
//     this tool only explains how to do it.
// Streams reconnect with exponential backoff.

#include <algorithm>
#include <atomic>
#include <cctype>
#include <ctime>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "board/position.h"
#include "net/http.h"
#include "net/json_scan.h"
#include "search/search.h"

namespace eng {

namespace {

const std::string API = "https://lichess.org";

struct BotConfig {
    std::string token;
    std::string botId;  // lowercase account id
    int         threads  = 1;
    int         hashMB   = 64;
    int         maxGames = 1;
    int         overheadMs = 100;
    bool        acceptRated  = true;
    bool        acceptCasual = true;
};

std::mutex logMutex;
template<typename... A>
void log(const char* fmt, A... args) {
    std::lock_guard<std::mutex> lk(logMutex);
    const auto t = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    char       ts[32];
    std::strftime(ts, sizeof(ts), "%H:%M:%S", std::localtime(&t));
    std::fprintf(stdout, "[%s] ", ts);
    if constexpr (sizeof...(A) == 0) std::fputs(fmt, stdout);
    else std::fprintf(stdout, fmt, args...);
    std::fputc('\n', stdout);
    std::fflush(stdout);
}

std::vector<std::string> auth(const BotConfig& c) { return {"Authorization: Bearer " + c.token}; }

// Splits a streamed ndjson body into lines (keep-alive blank lines are skipped).
class LineStream {
public:
    template<typename F>
    bool feed(const char* d, std::size_t n, F&& onLine) {
        buf_.append(d, n);
        std::size_t start = 0, nl;
        while ((nl = buf_.find('\n', start)) != std::string::npos) {
            std::string_view line(buf_.data() + start, nl - start);
            if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
            if (!line.empty() && !onLine(line)) return false;
            start = nl + 1;
        }
        buf_.erase(0, start);
        return true;
    }

private:
    std::string buf_;
};

long post(const BotConfig& c, const std::string& path, const std::string& body = "", std::string* resp = nullptr) {
    std::string err, sink;
    auto        h = auth(c);
    h.push_back("Content-Type: application/x-www-form-urlencoded");
    const long st = http::request("POST", API + path, h, body, resp ? resp : &sink, &err);
    if (st < 200 || st >= 300) log("POST %s failed: %ld %s", path.c_str(), st, err.c_str());
    return st;
}

// ---------------------------------------------------------------------------------
class Game {
public:
    Game(const BotConfig& cfg, std::string id) : cfg_(cfg), id_(std::move(id)) {}

    void run() {
        engine_.set_silent(true);
        engine_.set_threads(cfg_.threads);
        engine_.set_hash(std::size_t(cfg_.hashMB));
        engine_.set_move_overhead(cfg_.overheadMs);
        engine_.new_game();
        int backoff = 1;
        while (!finished_) {
            LineStream  ls;
            std::string err;
            const long  st = http::get_stream(
                API + "/api/bot/game/stream/" + id_, auth(cfg_),
                [&](const char* d, std::size_t n) {
                    return ls.feed(d, n, [&](std::string_view line) { return handle(line); });
                },
                &err);
            if (finished_) break;
            if (st == 404 || st == 400) {
                log("game %s: stream returned %ld, giving up", id_.c_str(), st);
                break;
            }
            log("game %s: stream ended (%ld %s), reconnecting in %ds", id_.c_str(), st, err.c_str(), backoff);
            std::this_thread::sleep_for(std::chrono::seconds(backoff));
            backoff = std::min(backoff * 2, 60);
        }
        log("game %s finished", id_.c_str());
    }

private:
    bool handle(std::string_view line) {
        const std::string_view type = json::get_string(line, "type");
        if (type == "gameFull") {
            const std::string_view white = json::after_key(line, "white");
            whiteId_                     = std::string(json::get_string(white, "id"));
            const std::string_view black = json::after_key(line, "black");
            blackId_                     = std::string(json::get_string(black, "id"));
            const std::string_view fen   = json::get_string(line, "initialFen");
            initialFen_                  = (fen.empty() || fen == "startpos") ? std::string(StartFEN) : std::string(fen);
            const std::string_view variant = json::after_key(line, "variant");
            chess960_                      = json::get_string(variant, "key") == "chess960";
            if (whiteId_ == cfg_.botId) us_ = WHITE;
            else if (blackId_ == cfg_.botId) us_ = BLACK;
            else {
                log("game %s: we are not playing (white %s, black %s)", id_.c_str(), whiteId_.c_str(), blackId_.c_str());
                finished_ = true;
                return false;
            }
            log("game %s: playing %s vs %s%s", id_.c_str(), us_ == WHITE ? "white" : "black",
                (us_ == WHITE ? blackId_ : whiteId_).c_str(), chess960_ ? " (chess960)" : "");
            return on_state(json::after_key(line, "state"));
        }
        if (type == "gameState") return on_state(line);
        return true;  // chatLine, opponentGone, ...
    }

    bool on_state(std::string_view st) {
        const std::string_view status = json::get_string(st, "status");
        if (!status.empty() && status != "started" && status != "created") {
            log("game %s: %.*s", id_.c_str(), int(status.size()), status.data());
            finished_ = true;
            return false;
        }
        Position pos;
        if (!pos.set(initialFen_, chess960_)) {
            log("game %s: cannot parse initial position", id_.c_str());
            finished_ = true;
            return false;
        }
        const std::string_view moves = json::get_string(st, "moves");
        int                    count = 0;
        for (std::size_t i = 0; i < moves.size();) {
            std::size_t j = moves.find(' ', i);
            if (j == std::string_view::npos) j = moves.size();
            const Move m = pos.parse_uci_move(moves.substr(i, j - i));
            if (m == Move::none()) {
                log("game %s: illegal move in stream", id_.c_str());
                return true;
            }
            pos.do_move(m);
            pos.compact_history();
            ++count;
            i = j + 1;
        }
        if (pos.side_to_move() != us_ || count == lastMoved_) return true;

        Limits l;
        l.time[WHITE] = json::get_int(st, "wtime", 60000);
        l.time[BLACK] = json::get_int(st, "btime", 60000);
        l.inc[WHITE]  = json::get_int(st, "winc", 0);
        l.inc[BLACK]  = json::get_int(st, "binc", 0);
        engine_.go(pos, l);
        engine_.wait();
        const Move best = engine_.last_best_move();
        if (best == Move::none()) return true;
        const std::string uci = pos.move_to_uci(best);
        lastMoved_            = count;
        const long code       = post(cfg_, "/api/bot/game/" + id_ + "/move/" + uci);
        log("game %s: move %d %s (score %d)%s", id_.c_str(), count / 2 + 1, uci.c_str(), engine_.last_score(),
            code == 200 ? "" : " REJECTED");
        return true;
    }

    const BotConfig& cfg_;
    std::string      id_;
    Engine           engine_;
    std::string      whiteId_, blackId_, initialFen_ = StartFEN;
    bool             chess960_ = false;
    Color            us_       = WHITE;
    int              lastMoved_ = -1;
    bool             finished_  = false;
};

// ---------------------------------------------------------------------------------
class Bot {
public:
    explicit Bot(BotConfig cfg) : cfg_(std::move(cfg)) {}

    int run() {
        if (!fetch_account()) return 1;
        int backoff = 1;
        for (;;) {
            LineStream  ls;
            std::string err;
            const auto  start = std::chrono::steady_clock::now();
            const long  st    = http::get_stream(
                API + "/api/stream/event", auth(cfg_),
                [&](const char* d, std::size_t n) {
                    return ls.feed(d, n, [&](std::string_view line) {
                        handle_event(line);
                        return true;
                    });
                },
                &err);
            if (st == 401) {
                log("event stream: 401 unauthorized (check the token and its bot:play scope)");
                return 1;
            }
            if (std::chrono::steady_clock::now() - start > std::chrono::minutes(1)) backoff = 1;
            log("event stream ended (%ld %s), reconnecting in %ds", st, err.c_str(), backoff);
            reap();
            std::this_thread::sleep_for(std::chrono::seconds(backoff));
            backoff = std::min(backoff * 2, 60);
        }
    }

private:
    bool fetch_account() {
        std::string resp, err;
        const long  st = http::request("GET", API + "/api/account", auth(cfg_), "", &resp, &err);
        if (st != 200) {
            log("GET /api/account failed (%ld %s); is the token valid?", st, err.c_str());
            return false;
        }
        cfg_.botId = std::string(json::get_string(resp, "id"));
        const std::string_view title = json::get_string(resp, "title");
        log("logged in as %s%s", cfg_.botId.c_str(), title == "BOT" ? " (BOT)" : "");
        if (title != "BOT") {
            log("this account is not a BOT account. Upgrading is irreversible and must be done");
            log("deliberately: POST https://lichess.org/api/bot/account/upgrade with the token,");
            log("on an account that has never played a game.");
            return false;
        }
        for (auto& ch : cfg_.botId) ch = char(std::tolower(static_cast<unsigned char>(ch)));
        return true;
    }

    void handle_event(std::string_view line) {
        const std::string_view type = json::get_string(line, "type");
        if (type == "challenge") {
            const std::string_view ch     = json::after_key(line, "challenge");
            const std::string      id     = std::string(json::get_string(ch, "id"));
            std::string            from   = std::string(json::get_string(json::after_key(ch, "challenger"), "id"));
            const std::string_view vkey   = json::get_string(json::after_key(ch, "variant"), "key");
            const std::string_view speed  = json::get_string(ch, "speed");
            const bool             rated  = json::get_bool(ch, "rated");
            if (from == cfg_.botId) return;  // our own outgoing challenge
            std::string decline;
            if (vkey != "standard" && vkey != "chess960") decline = "variant";
            else if (speed == "correspondence") decline = "tooSlow";
            else if (rated && !cfg_.acceptRated) decline = "casual";
            else if (!rated && !cfg_.acceptCasual) decline = "rated";
            else if (active_games() >= cfg_.maxGames) decline = "later";
            if (decline.empty()) {
                log("accepting challenge %s from %s (%.*s, %.*s, %s)", id.c_str(), from.c_str(), int(vkey.size()),
                    vkey.data(), int(speed.size()), speed.data(), rated ? "rated" : "casual");
                post(cfg_, "/api/challenge/" + id + "/accept");
            } else {
                log("declining challenge %s from %s (%s)", id.c_str(), from.c_str(), decline.c_str());
                post(cfg_, "/api/challenge/" + id + "/decline", "reason=" + http::url_escape(decline));
            }
        } else if (type == "gameStart") {
            const std::string_view g  = json::after_key(line, "game");
            std::string            id = std::string(json::get_string(g, "gameId"));
            if (id.empty()) id = std::string(json::get_string(g, "id"));
            if (id.empty()) return;
            reap();
            std::lock_guard<std::mutex> lk(gamesMutex_);
            for (auto& s : games_)
                if (s->id == id) return;  // already running (stream reconnect)
            auto slot  = std::make_unique<Slot>();
            slot->id   = id;
            Slot* raw  = slot.get();
            slot->thread = std::thread([this, raw] {
                Game g(cfg_, raw->id);
                g.run();
                raw->done = true;
            });
            games_.push_back(std::move(slot));
        }
    }

    struct Slot {
        std::string       id;
        std::thread       thread;
        std::atomic<bool> done{false};
    };

    int active_games() {
        reap();
        std::lock_guard<std::mutex> lk(gamesMutex_);
        return int(games_.size());
    }

    void reap() {
        std::lock_guard<std::mutex> lk(gamesMutex_);
        for (auto it = games_.begin(); it != games_.end();)
            if ((*it)->done) {
                (*it)->thread.join();
                it = games_.erase(it);
            } else
                ++it;
    }

    BotConfig                          cfg_;
    std::mutex                         gamesMutex_;
    std::vector<std::unique_ptr<Slot>> games_;
};

}  // namespace

int run_lichess_bot(int argc, char** argv) {
    if (!http::available()) {
        std::fprintf(stderr, "lichess-bot: this build has no libcurl (configure with -DENGINE_WITH_LICHESS=ON)\n");
        return 1;
    }
    BotConfig cfg;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--threads" && i + 1 < argc) cfg.threads = std::max(1, std::atoi(argv[++i]));
        else if (a == "--hash" && i + 1 < argc) cfg.hashMB = std::max(1, std::atoi(argv[++i]));
        else if (a == "--max-games" && i + 1 < argc) cfg.maxGames = std::max(1, std::atoi(argv[++i]));
        else if (a == "--overhead" && i + 1 < argc) cfg.overheadMs = std::max(0, std::atoi(argv[++i]));
        else if (a == "--rated-only") cfg.acceptCasual = false;
        else if (a == "--casual-only") cfg.acceptRated = false;
        else if (!a.empty() && a[0] != '-' && cfg.token.empty()) cfg.token = a;
        else {
            std::fprintf(stderr, "lichess-bot: unknown option %s\n", a.c_str());
            return 1;
        }
    }
    if (cfg.token.empty())
        if (const char* t = std::getenv("LICHESS_TOKEN")) cfg.token = t;
    if (cfg.token.empty()) {
        std::fprintf(stderr,
                     "usage: engine lichess-bot <token> [--threads N] [--hash MB] [--max-games N] [--overhead ms]\n"
                     "                                  [--rated-only | --casual-only]\n"
                     "       (or set LICHESS_TOKEN; the token needs the bot:play scope)\n");
        return 1;
    }
    return Bot(std::move(cfg)).run();
}

}  // namespace eng
