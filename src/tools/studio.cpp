// Halcyon Studio:  engine studio [--port 8080] [--host 127.0.0.1] [--dir runs]
//
// A local web dashboard that runs the improvement loop and shows its progress:
//
//   1. generate self-play data with the current best net   (engine datagen)
//   2. train a new net on the base data plus all self-play  (engine train)
//   3. play the new net against the best net with an SPRT  (built-in match runner)
//   4. keep the new net if it is stronger, else discard it
//
// Every step runs as a child process of this binary, so the dashboard stays
// responsive and a step can be stopped at any time. Progress is saved in the run
// directory after each step; starting again resumes where it left off.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "net/json_scan.h"
#include "nnue/nnue.h"
#include "tools/match.h"
#include "tools/proc.h"
#include "tools/studio_ui.h"

#ifndef _WIN32
    #include <arpa/inet.h>
    #include <netinet/in.h>
    #include <poll.h>
    #include <sys/socket.h>
    #include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace eng::studio {

namespace {

// ---- small helpers ------------------------------------------------------------

double now_s() {
    return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string esc(const std::string& s) {
    std::string o;
    o.reserve(s.size() + 2);
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') o += '\\', o += char(c);
        else if (c == '\n') o += "\\n";
        else if (c < 0x20) o += ' ';
        else o += char(c);
    }
    return o;
}

// Builds a JSON object field by field.
struct Json {
    std::string s = "{";
    bool        first = true;
    Json&       key(const char* k) {
        s += first ? "\"" : ",\"";
        first = false;
        s += k;
        s += "\":";
        return *this;
    }
    Json& str(const char* k, const std::string& v) { return key(k), s += "\"" + esc(v) + "\"", *this; }
    Json& num(const char* k, double v) {
        key(k);
        char b[64];
        if (!std::isfinite(v)) v = 0;
        std::snprintf(b, sizeof b, "%.10g", v);
        s += b;
        return *this;
    }
    Json& boolean(const char* k, bool v) { return key(k), s += v ? "true" : "false", *this; }
    Json& raw(const char* k, const std::string& v) { return key(k), s += v, *this; }
    std::string done() { return s + "}"; }
};

std::string arr(const std::vector<std::string>& items) {
    std::string o = "[";
    for (std::size_t i = 0; i < items.size(); ++i) o += (i ? "," : "") + items[i];
    return o + "]";
}

double get_num(std::string_view s, std::string_view key, double def) {
    const char* e = s.data() + s.size();
    const char* p = json::find_key(s.data(), e, key);
    if (!p) return def;
    p = json::skip_ws(p, e);
    if (p < e && *p == '"') ++p;
    char* end = nullptr;
    const double v = std::strtod(p, &end);
    return end == p ? def : v;
}

std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void write_file_atomic(const fs::path& p, const std::string& text) {
    const fs::path tmp = p.string() + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out << text;
    }
    std::error_code ec;
    fs::rename(tmp, p, ec);
}

int hw_threads() { return std::max(1, int(std::thread::hardware_concurrency())); }

// ---- settings -----------------------------------------------------------------

struct Settings {
    int         threads  = std::max(1, hw_threads() - 1);
    int         rounds   = 0;  // 0 = until stopped
    int         games    = 4000;
    int         nodes    = 5000;
    int         epochs   = 10;
    double      lr       = 0.001;
    double      wdl      = 0.25;
    int         buckets  = 16;
    int         batch    = 16384;
    long long   maxPositions = 0;
    std::string baseData;
    bool        fetchLichess = false;
    int         minDepth     = 30;
    std::string tc           = "8+0.08";
    int         maxGames     = 4000;
    double      elo1         = 5.0;
    std::string undecided    = "keep-if-ahead";  // or "discard"
    std::string book         = "tests/books/random8_10k.epd";

    std::string to_json() const {
        return Json()
            .num("threads", threads).num("rounds", rounds).num("games", games).num("nodes", nodes)
            .num("epochs", epochs).num("lr", lr).num("wdl", wdl).num("buckets", buckets).num("batch", batch)
            .num("maxPositions", double(maxPositions)).str("baseData", baseData).boolean("fetchLichess", fetchLichess)
            .num("minDepth", minDepth).str("tc", tc).num("maxGames", maxGames).num("elo1", elo1)
            .str("undecided", undecided).str("book", book)
            .done();
    }

    void from_json(std::string_view j) {
        threads      = std::clamp(int(get_num(j, "threads", threads)), 1, 1024);
        rounds       = std::clamp(int(get_num(j, "rounds", rounds)), 0, 100000);
        games        = std::clamp(int(get_num(j, "games", games)), 10, 100000000);
        nodes        = std::clamp(int(get_num(j, "nodes", nodes)), 100, 10000000);
        epochs       = std::clamp(int(get_num(j, "epochs", epochs)), 1, 1000);
        lr           = std::clamp(get_num(j, "lr", lr), 1e-6, 1.0);
        wdl          = std::clamp(get_num(j, "wdl", wdl), 0.0, 1.0);
        const int b  = int(get_num(j, "buckets", buckets));
        buckets      = b == 1 || b == 4 || b == 16 ? b : 16;
        batch        = std::clamp(int(get_num(j, "batch", batch)), 256, 1 << 22);
        maxPositions = std::max(0LL, (long long)get_num(j, "maxPositions", double(maxPositions)));
        if (json::find_key(j.data(), j.data() + j.size(), "baseData")) baseData = std::string(json::get_string(j, "baseData"));
        fetchLichess = json::get_bool(j, "fetchLichess");
        minDepth     = std::clamp(int(get_num(j, "minDepth", minDepth)), 1, 99);
        if (auto v = json::get_string(j, "tc"); !v.empty()) tc = std::string(v);
        maxGames     = std::clamp(int(get_num(j, "maxGames", maxGames)), 2, 1000000);
        elo1         = std::clamp(get_num(j, "elo1", elo1), 0.5, 100.0);
        if (auto v = json::get_string(j, "undecided"); v == "discard" || v == "keep-if-ahead") undecided = std::string(v);
        if (json::find_key(j.data(), j.data() + j.size(), "book")) book = std::string(json::get_string(j, "book"));
    }
};

// ---- live state shown on the page ------------------------------------------------

enum StepId { S_BASE, S_DATA, S_TRAIN, S_MATCH, S_DECIDE, S_NB };
const char* StepKeys[S_NB] = {"base", "data", "train", "match", "decide"};

struct Step {
    std::string status = "pending";  // pending, running, done, failed, skipped
    double      progress = 0, startedAt = 0, finishedAt = 0;
    std::string detail;
};

struct Epoch {
    int    epoch;
    double train, val, quant;
};

struct Round {
    int         round = 0;
    long long   positions = 0, totalPositions = 0;
    double      valLoss = 0;
    match::Stats match;
    bool        accepted = false;
    std::string net;
    double      finishedAt = 0;

    std::string to_json() const {
        return Json()
            .num("round", round).num("positions", double(positions)).num("totalPositions", double(totalPositions))
            .num("valLoss", valLoss).num("games", match.games).num("wins", match.wins).num("draws", match.draws)
            .num("losses", match.losses).num("elo", match.elo).num("eloError", match.eloError).num("llr", match.llr)
            .str("verdict", match.verdict).boolean("accepted", accepted).str("net", net).num("finishedAt", finishedAt)
            .done();
    }
    static Round from_json(std::string_view j) {
        Round r;
        r.round          = int(get_num(j, "round", 0));
        r.positions      = (long long)get_num(j, "positions", 0);
        r.totalPositions = (long long)get_num(j, "totalPositions", 0);
        r.valLoss        = get_num(j, "valLoss", 0);
        r.match.games    = int(get_num(j, "games", 0));
        r.match.wins     = int(get_num(j, "wins", 0));
        r.match.draws    = int(get_num(j, "draws", 0));
        r.match.losses   = int(get_num(j, "losses", 0));
        r.match.elo      = get_num(j, "elo", 0);
        r.match.eloError = get_num(j, "eloError", 0);
        r.match.llr      = get_num(j, "llr", 0);
        r.match.verdict  = std::string(json::get_string(j, "verdict"));
        r.accepted       = json::get_bool(j, "accepted");
        r.net            = std::string(json::get_string(j, "net"));
        r.finishedAt     = get_num(j, "finishedAt", 0);
        return r;
    }
};

struct Event {
    int         id;
    double      at;
    std::string level, text;  // level: info, done, warn, error
};

struct State {
    std::mutex          m;
    std::string         status = "idle";  // idle, running, stopping, finished, error
    Settings            settings;
    int                 round = 0;
    Step                steps[S_NB];
    long long           dataGames = 0, dataTotal = 0, dataPositions = 0;
    double              dataRate  = 0;
    std::vector<Epoch>  epochs;
    int                 trainEpoch = 0, trainEpochs = 0;
    double              trainLoss = 0, trainRate = 0;
    match::Stats        match;
    std::vector<Round>  history;
    std::vector<Event>  events;
    int                 nextEvent = 1;
    std::deque<std::string> log;
    double              loopStartedAt = 0;
};

State             g;
std::atomic<bool> g_stop{false}, g_quit{false};
std::thread       g_loop;
fs::path          g_dir;

void log_line(const std::string& s) {  // caller holds no lock
    std::lock_guard lk(g.m);
    g.log.push_back(s);
    while (g.log.size() > 400) g.log.pop_front();
}

void event(const std::string& level, const std::string& text) {
    std::printf("[studio] %s\n", text.c_str());
    std::fflush(stdout);
    std::lock_guard lk(g.m);
    g.events.push_back({g.nextEvent++, now_s(), level, text});
    if (g.events.size() > 200) g.events.erase(g.events.begin());
    g.log.push_back("== " + text);
}

void set_step(StepId s, const std::string& status, const std::string& detail = "") {
    std::lock_guard lk(g.m);
    Step& st = g.steps[s];
    if (status == "running" && st.status != "running") st.startedAt = now_s(), st.progress = 0;
    if (status == "done" || status == "failed" || status == "skipped") st.finishedAt = now_s();
    if (status == "done") st.progress = 1;
    st.status = status;
    if (!detail.empty()) st.detail = detail;
}

void set_progress(StepId s, double p, const std::string& detail) {
    std::lock_guard lk(g.m);
    g.steps[s].progress = std::clamp(p, 0.0, 1.0);
    if (!detail.empty()) g.steps[s].detail = detail;
}

// ---- persistence ---------------------------------------------------------------------

fs::path data_dir() { return g_dir / "data"; }
fs::path nets_dir() { return g_dir / "nets"; }
fs::path best_net() { return g_dir / "best.nnue"; }
fs::path selfplay_file(int r) {
    char b[32];
    std::snprintf(b, sizeof b, "selfplay_r%03d.bin", r);
    return data_dir() / b;
}
fs::path net_file(int r) {
    char b[32];
    std::snprintf(b, sizeof b, "r%03d.nnue", r);
    return nets_dir() / b;
}

void save_settings() {
    std::string j;
    {
        std::lock_guard lk(g.m);
        j = g.settings.to_json();
    }
    write_file_atomic(g_dir / "settings.json", j + "\n");
}

void load_persisted() {
    std::lock_guard lk(g.m);
    if (fs::exists(g_dir / "settings.json")) g.settings.from_json(read_file(g_dir / "settings.json"));
    g.history.clear();
    std::ifstream in(g_dir / "history.jsonl");
    std::string   line;
    while (std::getline(in, line))
        if (line.size() > 2) g.history.push_back(Round::from_json(line));
}

void append_history(const Round& r) {
    std::ofstream out(g_dir / "history.jsonl", std::ios::app);
    out << r.to_json() << "\n";
}

long long file_positions(const fs::path& p) {
    std::error_code ec;
    const auto      n = fs::file_size(p, ec);
    return ec ? 0 : (long long)(n / 32);
}

// ---- running child processes -------------------------------------------------------------

// Runs `args` as a child, feeding each output line to `onLine`, and writes the
// output to logs/<name>.log. Returns the exit code, or -1 if stopped.
int run_child(const std::vector<std::string>& args, const std::string& name,
              const std::function<void(const std::string&)>& onLine) {
    std::error_code ec;
    fs::create_directories(g_dir / "logs", ec);
    std::ofstream logf(g_dir / "logs" / (name + ".log"), std::ios::trunc);
    std::string   cmd;
    for (const auto& a : args) cmd += (cmd.empty() ? "" : " ") + a;
    logf << "$ " << cmd << "\n";
    log_line("$ " + cmd);

    proc::Process p;
    if (!p.start(args, fs::current_path().string())) {
        log_line("could not start " + args[0]);
        return 127;
    }
    std::string line, lastProgress;
    while (!p.eof()) {
        if (g_stop) {
            p.terminate(3000);
            return -1;
        }
        if (!p.read_line(line, 250)) continue;
        if (line.empty()) continue;
        onLine(line);
        // \r progress lines are frequent: keep only every line that does not start with
        // spaces in the visible log, but write everything to the file.
        logf << line << "\n";
        if (line.rfind("  ", 0) != 0) log_line(line);
        else lastProgress = line;
    }
    const int code = p.wait();
    if (!lastProgress.empty()) log_line(lastProgress);
    logf << "[exit " << code << "]\n";
    return code;
}

std::string fmt(const char* f, double a, double b = 0, double c = 0, double d = 0) {
    char buf[256];
    std::snprintf(buf, sizeof buf, f, a, b, c, d);
    return buf;
}

// ---- the improvement loop ---------------------------------------------------------------

bool step_base(const Settings& S, std::string& baseFile) {
    baseFile = S.baseData;
    if (!baseFile.empty()) {
        if (!fs::exists(baseFile)) {
            event("error", "Base data file not found: " + baseFile);
            set_step(S_BASE, "failed", "file not found: " + baseFile);
            return false;
        }
        set_step(S_BASE, "done", fmt("%.1fM positions in ", file_positions(baseFile) / 1e6) + baseFile);
        return true;
    }
    if (!S.fetchLichess) {
        set_step(S_BASE, "skipped", "no base data: training uses self-play only");
        if (!fs::exists(best_net()))
            event("warn", "No base data set: until self-play builds up millions of positions, new nets will be much "
                          "weaker than the built-in net (trained on 44.8M positions) and will be discarded. "
                          "Set a base data file or enable the lichess download in Settings.");
        return true;
    }
    const fs::path out = data_dir() / "lichess.bin";
    if (fs::exists(out)) {
        baseFile = out.string();
        set_step(S_BASE, "done", fmt("%.1fM lichess positions (downloaded earlier)", file_positions(out) / 1e6));
        return true;
    }
#ifndef ENGINE_HAVE_CURL
    event("error", "This build cannot download lichess data (rebuild with -DENGINE_WITH_LICHESS=ON) - set a base data file instead.");
    set_step(S_BASE, "failed", "download needs a build with -DENGINE_WITH_LICHESS=ON");
    return false;
#else
    set_step(S_BASE, "running", "downloading and filtering the lichess evaluation database (about 30-60 min)");
    event("info", "Downloading lichess evaluations (one-time step)");
    const fs::path part = out.string() + ".part";
    fs::remove(part);
    const int code = run_child({proc::self_path(), "lichess-ingest", "https://database.lichess.org/lichess_db_eval.jsonl.zst",
                                part.string(), "--min-depth", std::to_string(S.minDepth)},
                               "base_lichess", [&](const std::string& l) {
                                   if (l.find("lines") != std::string::npos)
                                       set_progress(S_BASE, 0, l.substr(l.find_first_not_of(' ')));
                               });
    if (code != 0) {
        set_step(S_BASE, code < 0 ? "pending" : "failed", code < 0 ? "stopped" : "lichess-ingest failed (see logs)");
        if (code > 0) event("error", "Downloading lichess data failed");
        return false;
    }
    fs::rename(part, out);
    baseFile = out.string();
    set_step(S_BASE, "done", fmt("%.1fM lichess positions", file_positions(out) / 1e6));
    event("done", "Base data ready");
    return true;
#endif
}

bool step_data(const Settings& S, int r) {
    const fs::path out = selfplay_file(r);
    if (fs::exists(out)) {
        set_step(S_DATA, "done", fmt("%.0f positions (generated earlier)", double(file_positions(out))));
        return true;
    }
    const fs::path part = out.string() + ".part";
    fs::remove(part);
    {
        std::lock_guard lk(g.m);
        g.dataGames = 0, g.dataTotal = S.games, g.dataPositions = 0, g.dataRate = 0;
    }
    set_step(S_DATA, "running", "starting self-play");
    std::vector<std::string> args = {proc::self_path(), "datagen", std::to_string(S.threads), std::to_string(S.games),
                                     part.string(), std::to_string(S.nodes)};
    if (fs::exists(best_net())) args.push_back(best_net().string());
    const int code = run_child(args, fmt("r%03.0f_datagen", r), [&](const std::string& l) {
        unsigned long long pos = 0;
        int                done = 0, total = 0;
        double             rate = 0;
        if (std::sscanf(l.c_str(), " games %d/%d positions %llu (%lf", &done, &total, &pos, &rate) >= 3) {
            {
                std::lock_guard lk(g.m);
                g.dataGames = done, g.dataTotal = total, g.dataPositions = (long long)pos, g.dataRate = rate;
            }
            set_progress(S_DATA, total ? double(done) / total : 0,
                         fmt("%.0f of %.0f games, %.0f positions", done, total, double(pos)));
        }
    });
    if (code != 0) {
        set_step(S_DATA, code < 0 ? "pending" : "failed", code < 0 ? "stopped" : "datagen failed (see logs)");
        if (code > 0) event("error", fmt("Round %.0f: self-play failed", r));
        return false;
    }
    fs::rename(part, out);
    set_step(S_DATA, "done", fmt("%.0f games, %.0f positions", S.games, double(file_positions(out))));
    event("done", fmt("Round %.0f: self-play finished (%.0f positions)", r, double(file_positions(out))));
    return true;
}

bool step_train(const Settings& S, int r, const std::string& baseFile, long long& total, double& valLoss) {
    const fs::path out = net_file(r);
    // Newest self-play first, so --max-positions keeps the freshest data.
    std::vector<fs::path> files;
    for (int i = r; i >= 1; --i)
        if (fs::exists(selfplay_file(i))) files.push_back(selfplay_file(i));
    if (!baseFile.empty()) files.push_back(baseFile);
    std::string list;
    total = 0;
    for (const auto& f : files) list += (list.empty() ? "" : ",") + f.string(), total += file_positions(f);
    if (S.maxPositions > 0) total = std::min(total, S.maxPositions);

    if (fs::exists(out)) {
        set_step(S_TRAIN, "done", "trained earlier: " + out.filename().string());
        return true;
    }
    const fs::path part = nets_dir() / (out.stem().string() + ".part.nnue");
    {
        std::lock_guard lk(g.m);
        g.epochs.clear();
        g.trainEpoch = 0, g.trainEpochs = S.epochs, g.trainLoss = 0, g.trainRate = 0;
    }
    set_step(S_TRAIN, "running", fmt("loading %.1fM positions", total / 1e6));
    std::vector<std::string> args = {proc::self_path(), "train", list, part.string(), "--epochs", std::to_string(S.epochs),
                                     "--lr", fmt("%g", S.lr), "--wdl", fmt("%g", S.wdl), "--buckets",
                                     std::to_string(S.buckets), "--batch", std::to_string(S.batch), "--threads",
                                     std::to_string(S.threads)};
    if (S.maxPositions > 0) args.insert(args.end(), {"--max-positions", std::to_string(S.maxPositions)});
    valLoss        = 0;
    const int code = run_child(args, fmt("r%03.0f_train", r), [&](const std::string& l) {
        int          ep = 0;
        unsigned long bi = 0, bn = 0;
        double       loss = 0, lr = 0, rate = 0, tl = 0, vl = 0, q = 0;
        if (std::sscanf(l.c_str(), " epoch %d batch %lu/%lu loss %lf lr %lf %lf", &ep, &bi, &bn, &loss, &lr, &rate) >= 4 && bn) {
            {
                std::lock_guard lk(g.m);
                g.trainEpoch = ep, g.trainLoss = loss, g.trainRate = rate;
            }
            set_progress(S_TRAIN, ((ep - 1) + double(bi) / bn) / S.epochs,
                         fmt("epoch %.0f of %.0f, batch loss %.5f", ep, S.epochs, loss));
        } else if (std::sscanf(l.c_str(), "epoch %d train loss %lf val loss %lf", &ep, &tl, &vl) == 3) {
            const auto qa = l.find("quantisation error ");
            if (qa != std::string::npos) q = std::atof(l.c_str() + qa + 19);
            valLoss = vl;
            std::lock_guard lk(g.m);
            g.epochs.push_back({ep, tl, vl, q});
        } else if (std::sscanf(l.c_str(), "epoch 0 val loss %lf", &vl) == 1) {
            std::lock_guard lk(g.m);
            g.epochs.push_back({0, 0, vl, 0});
        }
    });
    if (code != 0) {
        set_step(S_TRAIN, code < 0 ? "pending" : "failed", code < 0 ? "stopped" : "training failed (see logs)");
        if (code > 0) event("error", fmt("Round %.0f: training failed", r));
        std::error_code ec;
        fs::remove(part, ec);
        return false;
    }
    fs::rename(part, out);
    set_step(S_TRAIN, "done", fmt("%.0f epochs, validation loss %.6f", S.epochs, valLoss));
    event("done", fmt("Round %.0f: training finished (validation loss %.6f)", r, valLoss));
    return true;
}

bool step_match(const Settings& S, int r, match::Stats& result) {
    match::Config cfg;
    cfg.netA        = fs::absolute(net_file(r)).string();
    cfg.netB        = fs::exists(best_net()) ? fs::absolute(best_net()).string() : "";
    cfg.nameA       = net_file(r).stem().string();
    cfg.nameB       = cfg.netB.empty() ? "embedded" : "best";
    cfg.book        = fs::exists(S.book) ? S.book : "";
    cfg.concurrency = S.threads;
    cfg.maxGames    = S.maxGames;
    cfg.elo0 = 0, cfg.elo1 = S.elo1;
    cfg.seed        = unsigned(r * 7919 + 1);
    cfg.tcBase      = std::atof(S.tc.c_str());
    const auto plus = S.tc.find('+');
    cfg.tcInc       = plus == std::string::npos ? 0 : std::atof(S.tc.c_str() + plus + 1);
    if (cfg.tcBase <= 0) cfg.tcBase = 8, cfg.tcInc = 0.08;
    {
        std::lock_guard lk(g.m);
        g.match = match::Stats{};
        match::update_statistics(g.match, cfg);
    }
    set_step(S_MATCH, "running", "new net vs " + cfg.nameB + ", " + S.tc + ", SPRT [0, " + fmt("%g", S.elo1) + "]");
    log_line("match: " + cfg.nameA + " vs " + cfg.nameB + " (" + (cfg.netB.empty() ? "embedded net" : cfg.netB) + ")");
    result = match::run(cfg, g_stop, [&](const match::Stats& s) {
        {
            std::lock_guard lk(g.m);
            g.match = s;
        }
        const double span = s.upper - s.lower;
        const double byLlr = span > 0 ? std::abs(s.llr) / (span / 2) : 0;
        set_progress(S_MATCH, std::max(double(s.games) / S.maxGames, std::min(byLlr, 0.99)),
                     fmt("%.0f games, %+.1f Elo, LLR %.2f", s.games, s.elo, s.llr));
    });
    if (result.verdict == "stopped") {
        set_step(S_MATCH, "pending", "stopped");
        return false;
    }
    if (result.verdict == "error") {
        set_step(S_MATCH, "failed", result.error);
        event("error", "Round " + std::to_string(r) + ": match failed: " + result.error);
        return false;
    }
    set_step(S_MATCH, "done", fmt("%.0f games, %+.1f +- %.1f Elo, ", result.games, result.elo, result.eloError) + result.verdict);
    return true;
}

void loop_main() {
    Settings S;
    {
        std::lock_guard lk(g.m);
        S = g.settings;
        g.status        = "running";
        g.loopStartedAt = now_s();
    }
    std::error_code ec;
    fs::create_directories(data_dir(), ec);
    fs::create_directories(nets_dir(), ec);
    event("info", "Training loop started");

    std::string baseFile;
    bool        ok = step_base(S, baseFile);
    int         doneRounds = 0;
    while (ok && !g_stop && (S.rounds == 0 || doneRounds < S.rounds)) {
        int r;
        {
            std::lock_guard lk(g.m);
            r       = int(g.history.size()) + 1;
            g.round = r;
            for (int s = S_DATA; s < S_NB; ++s) g.steps[s] = Step{};
        }
        event("info", "Round " + std::to_string(r) + " started");
        long long total = 0;
        double    valLoss = 0;
        match::Stats ms;
        if (!step_data(S, r) || g_stop) break;
        if (!step_train(S, r, baseFile, total, valLoss) || g_stop) break;
        if (!step_match(S, r, ms) || g_stop) break;

        set_step(S_DECIDE, "running");
        bool accept = ms.verdict == "H1";
        if (ms.verdict == "undecided" && S.undecided == "keep-if-ahead") accept = ms.llr > 0 && ms.elo > 0;
        Round rec;
        rec.round = r, rec.positions = file_positions(selfplay_file(r)), rec.totalPositions = total;
        rec.valLoss = valLoss, rec.match = ms, rec.accepted = accept, rec.net = net_file(r).string(), rec.finishedAt = now_s();
        if (accept) {
            fs::copy_file(net_file(r), best_net(), fs::copy_options::overwrite_existing, ec);
            set_step(S_DECIDE, "done", fmt("kept: %+.1f Elo, now the best net", ms.elo));
            event("done", fmt("Round %.0f: new net KEPT (%+.1f +- %.1f Elo)", r, ms.elo, ms.eloError));
        } else {
            set_step(S_DECIDE, "done", fmt("discarded: %+.1f Elo", ms.elo));
            event("warn", fmt("Round %.0f: new net discarded (%+.1f +- %.1f Elo)", r, ms.elo, ms.eloError));
        }
        append_history(rec);
        {
            std::lock_guard lk(g.m);
            g.history.push_back(rec);
        }
        ++doneRounds;
    }

    std::lock_guard lk(g.m);
    if (g_stop) {
        g.status = "idle";
        g.events.push_back({g.nextEvent++, now_s(), "info", "Training loop stopped; press Start to resume"});
    } else if (!ok || std::any_of(std::begin(g.steps), std::end(g.steps), [](const Step& s) { return s.status == "failed"; })) {
        g.status = "error";
        g.events.push_back({g.nextEvent++, now_s(), "error", "Training loop stopped because a step failed"});
    } else {
        g.status = "finished";
        g.events.push_back({g.nextEvent++, now_s(), "done", "Training finished: all rounds complete"});
    }
}

void start_loop() {
    std::lock_guard lk(g.m);
    if (g.status == "running" || g.status == "stopping") return;
    if (g_loop.joinable()) g_loop.join();
    g_stop = false;
    g.status = "running";
    g_loop   = std::thread(loop_main);
}

void stop_loop() {
    {
        std::lock_guard lk(g.m);
        if (g.status != "running") return;
        g.status = "stopping";
    }
    g_stop = true;
}

// ---- JSON state for the page ----------------------------------------------------------------

std::string state_json() {
    std::lock_guard lk(g.m);
    std::vector<std::string> steps, epochs, hist, evs, logs;
    for (int s = 0; s < S_NB; ++s) {
        const Step& st = g.steps[s];
        steps.push_back(Json().str("key", StepKeys[s]).str("status", st.status).num("progress", st.progress)
                            .num("startedAt", st.startedAt).num("finishedAt", st.finishedAt).str("detail", st.detail).done());
    }
    for (const auto& e : g.epochs)
        epochs.push_back(Json().num("epoch", e.epoch).num("train", e.train).num("val", e.val).num("quant", e.quant).done());
    for (const auto& h : g.history) hist.push_back(h.to_json());
    for (const auto& e : g.events) evs.push_back(Json().num("id", e.id).num("at", e.at).str("level", e.level).str("text", e.text).done());
    const std::size_t from = g.log.size() > 120 ? g.log.size() - 120 : 0;
    for (std::size_t i = from; i < g.log.size(); ++i) logs.push_back("\"" + esc(g.log[i]) + "\"");
    const match::Stats& m = g.match;
    std::string pentas = "[" + std::to_string(m.penta[0]);
    for (int k = 1; k < 5; ++k) pentas += "," + std::to_string(m.penta[k]);
    pentas += "]";
    const std::string matchJ = Json().num("games", m.games).num("wins", m.wins).num("draws", m.draws).num("losses", m.losses)
                                   .num("timeLosses", m.timeLosses).num("crashes", m.crashes).num("llr", m.llr)
                                   .num("lower", m.lower).num("upper", m.upper).num("elo", m.elo).num("eloError", m.eloError)
                                   .str("verdict", m.verdict).raw("penta", pentas).done();
    const std::string machine = Json().num("cores", hw_threads()).str("simd", nnue::simd_name())
                                    .str("net", nnue::description()).str("dir", g_dir.string())
#ifdef ENGINE_HAVE_CURL
                                    .boolean("canDownload", true)
#else
                                    .boolean("canDownload", false)
#endif
                                    .boolean("hasBest", fs::exists(best_net()))
                                    .boolean("hasBook", fs::exists(g.settings.book))
                                    .done();
    return Json()
        .num("now", now_s()).str("status", g.status).num("round", g.round).num("loopStartedAt", g.loopStartedAt)
        .raw("settings", g.settings.to_json()).raw("steps", arr(steps))
        .raw("data", Json().num("games", double(g.dataGames)).num("total", double(g.dataTotal))
                         .num("positions", double(g.dataPositions)).num("rate", g.dataRate).done())
        .raw("train", Json().num("epoch", g.trainEpoch).num("epochs", g.trainEpochs).num("loss", g.trainLoss)
                          .num("rate", g.trainRate).raw("history", arr(epochs)).done())
        .raw("match", matchJ).raw("history", arr(hist)).raw("events", arr(evs)).raw("log", arr(logs))
        .raw("machine", machine)
        .done();
}

// ---- HTTP server ------------------------------------------------------------------------------

#ifndef _WIN32
void send_response(int fd, int code, const char* type, const std::string& body) {
    const char* reason = code == 200 ? "OK" : code == 404 ? "Not Found" : code == 403 ? "Forbidden" : "Bad Request";
    std::string head   = "HTTP/1.1 " + std::to_string(code) + " " + reason + "\r\nContent-Type: " + type +
                       "\r\nContent-Length: " + std::to_string(body.size()) +
                       "\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n";
    head += body;
    const char* p = head.data();
    std::size_t n = head.size();
    while (n) {
        const ssize_t w = send(fd, p, n, MSG_NOSIGNAL);
        if (w <= 0) break;
        p += w, n -= std::size_t(w);
    }
}

void handle(int fd) {
    timeval tv{3, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    std::string req;
    char        buf[8192];
    std::size_t headerEnd = std::string::npos;
    while (headerEnd == std::string::npos && req.size() < 65536) {
        const ssize_t n = recv(fd, buf, sizeof buf, 0);
        if (n <= 0) return;
        req.append(buf, std::size_t(n));
        headerEnd = req.find("\r\n\r\n");
    }
    if (headerEnd == std::string::npos) return;
    std::string lower = req.substr(0, headerEnd);
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    std::size_t len = 0;
    if (auto at = lower.find("\r\ncontent-length:"); at != std::string::npos) len = std::strtoul(lower.c_str() + at + 17, nullptr, 10);
    len = std::min<std::size_t>(len, 65536);
    while (req.size() < headerEnd + 4 + len) {
        const ssize_t n = recv(fd, buf, sizeof buf, 0);
        if (n <= 0) break;
        req.append(buf, std::size_t(n));
    }
    const std::string body = req.substr(headerEnd + 4, len);
    std::istringstream is(req);
    std::string        method, path;
    is >> method >> path;
    if (const auto q = path.find('?'); q != std::string::npos) path.resize(q);

    if (method == "GET" && (path == "/" || path == "/index.html")) return send_response(fd, 200, "text/html; charset=utf-8", ui::Html);
    if (method == "GET" && path == "/api/state") return send_response(fd, 200, "application/json", state_json());
    if (method == "POST") {
        // A custom header cannot be sent cross-site without a CORS preflight, which this
        // server never approves, so other websites cannot drive the studio.
        if (lower.find("\r\nx-studio: 1") == std::string::npos) return send_response(fd, 403, "text/plain", "forbidden");
        if (path == "/api/settings" || path == "/api/start") {
            {
                std::lock_guard lk(g.m);
                if (g.status != "running" && g.status != "stopping" && !body.empty()) g.settings.from_json(body);
            }
            save_settings();
            if (path == "/api/start") start_loop();
            return send_response(fd, 200, "application/json", state_json());
        }
        if (path == "/api/stop") {
            stop_loop();
            return send_response(fd, 200, "application/json", state_json());
        }
    }
    send_response(fd, 404, "text/plain", "not found");
}
#endif

extern "C" void on_signal(int) { g_quit = true; }

}  // namespace

int run(int argc, char** argv) {
#ifdef _WIN32
    (void)argc, (void)argv;
    std::fprintf(stderr, "studio: not supported on native Windows; run it inside WSL\n");
    return 1;
#else
    int         port = 8080;
    std::string host = "127.0.0.1", dir = "runs";
    bool        autostart = false;
    for (int i = 0; i < argc; ++i) {
        const std::string a    = argv[i];
        auto              next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--port") port = std::atoi(next().c_str());
        else if (a == "--host") host = next();
        else if (a == "--dir") dir = next();
        else if (a == "--start") autostart = true;
        else {
            std::fprintf(stderr, "usage: engine studio [--port 8080] [--host 127.0.0.1] [--dir runs] [--start]\n");
            return 1;
        }
    }
    std::error_code ec;
    fs::create_directories(dir, ec);
    g_dir = fs::absolute(dir);
    load_persisted();
    {
        std::lock_guard lk(g.m);
        g.round = int(g.history.size());
        g.events.push_back({g.nextEvent++, now_s(), "info",
                            g.history.empty() ? "Studio ready" : "Studio ready: " + std::to_string(g.history.size()) + " rounds done so far"});
    }

    const int srv = socket(AF_INET, SOCK_STREAM, 0);
    int       one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port   = htons(std::uint16_t(port));
    if (inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1) {
        std::fprintf(stderr, "studio: bad --host %s\n", host.c_str());
        return 1;
    }
    if (bind(srv, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0 || listen(srv, 16) != 0) {
        std::fprintf(stderr, "studio: cannot listen on %s:%d (%s)\n", host.c_str(), port, std::strerror(errno));
        return 1;
    }
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    std::signal(SIGPIPE, SIG_IGN);

    const std::string shown = host == "0.0.0.0" ? "localhost" : host;
    std::printf("Halcyon Studio running at http://%s:%d   (run directory: %s)\n", shown.c_str(), port, g_dir.c_str());
    if (host != "127.0.0.1" && host != "localhost")
        std::printf("WARNING: listening on %s - anyone who can reach this address can start and stop training.\n", host.c_str());
    std::printf("Press Ctrl+C to quit (a running step is stopped and resumes next time).\n");
    std::fflush(stdout);
    if (autostart) start_loop();

    while (!g_quit) {
        pollfd pfd{srv, POLLIN, 0};
        if (poll(&pfd, 1, 300) <= 0) continue;
        const int fd = accept(srv, nullptr, nullptr);
        if (fd < 0) continue;
        handle(fd);
        close(fd);
    }
    std::printf("\nstudio: shutting down...\n");
    stop_loop();
    if (g_loop.joinable()) g_loop.join();
    close(srv);
    return 0;
#endif
}

}  // namespace eng::studio
