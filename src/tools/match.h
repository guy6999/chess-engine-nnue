#pragma once
// Built-in match runner: plays engine A against engine B (both are this binary,
// each with its own EvalFile) in game pairs from an opening book, swapping
// colours within each pair, and runs an SPRT on the pair results.

#include <atomic>
#include <functional>
#include <string>

namespace eng::match {

struct Config {
    std::string engine;           // path of the engine binary (default: this executable)
    std::string netA, netB;       // EvalFile values; empty = the embedded net
    std::string nameA = "new", nameB = "best";
    std::string book;             // EPD/FEN file, one opening per line; empty = random 8-ply openings
    int         concurrency = 1;
    double      tcBase      = 8.0;   // seconds
    double      tcInc       = 0.08;  // seconds
    long long   nodes       = 0;     // > 0: fixed nodes per move instead of a clock
    int         hash        = 16;
    int         maxGames    = 20000;
    double      elo0 = 0.0, elo1 = 5.0, alpha = 0.05, beta = 0.05;
    unsigned    seed = 1;
};

struct Stats {
    int    games = 0, wins = 0, draws = 0, losses = 0;  // from A's point of view
    int    penta[5] = {0, 0, 0, 0, 0};                  // pair scores 0, 0.5, 1, 1.5, 2
    int    timeLosses = 0, crashes = 0;
    double llr = 0, lower = 0, upper = 0;               // SPRT log-likelihood ratio and bounds
    double elo = 0, eloError = 0;                       // estimate and 95% margin
    double score = 0.5;
    // "running", "H1" (A is stronger), "H0" (not stronger), "undecided" (max games), "stopped", "error"
    std::string verdict = "running";
    std::string error;
};

using Callback = std::function<void(const Stats&)>;

// Blocks until the SPRT decides, maxGames is reached or `stop` becomes true.
// `cb` is called after every finished pair (from worker threads, serialised).
Stats run(const Config& cfg, const std::atomic<bool>& stop, const Callback& cb);

// Recomputes llr/elo/score for the given counts (exposed for tests and the UI).
void update_statistics(Stats& s, const Config& cfg);

// `engine match` command line.
int run_cli(int argc, char** argv);

}  // namespace eng::match
