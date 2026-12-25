# Testing and results

Two kinds of testing: **correctness** (does it follow the rules and the protocol?) and **strength** (is a
change actually better?). This page lists everything run so far and what has not been measured.

## Correctness tests

Run all of them with:

```bash
ctest --test-dir build --output-on-failure
```

| Suite | What it checks |
|---|---|
| `perft_suite_fast` | Move counts for 26 reference positions (standard, edge cases, Chess960) match published values. Also recomputes every hash from scratch, checks noisy + quiet lists exactly cover all moves, tests the legality check on all 65,536 move encodings, and runs the SEE unit tests. |
| `uci_protocol` (`tests/uci_test.sh`) | 36 scripted protocol checks: handshake, options, `isready` during search, `stop` latency, time controls, node/mate limits, ponder, Chess960 castling, malformed input, `quit` mid-search. |
| `bench_deterministic` | Single-threaded node counts are identical between runs. |
| `nnue_selftest` | Every SIMD path matches the scalar code on random nets, and incremental / Finny-table updates match a full recompute over random games. |
| `training_pipeline` | datagen → data-stats → train (2 epochs) → engine loads the exported net. |
| `perft_startpos_d5` | Perft 5 from the starting position gives exactly 4,865,609. |
| `match_runner` | The built-in match runner plays a short match and reports a result. |

**Status:** 7 of 7 pass on `main`. Bench gives 2,796,318 nodes on AVX-512, AVX2 and generic builds alike.

A quick self-play smoke test: `tests/selfplay_smoke.sh ./build/engine ./build/engine 4 3000 30`.

## Strength results

All matches used [fastchess](https://github.com/Disservin/fastchess), 8 seconds + 0.08 s per move, 1
thread, 16 MB hash, openings played with both colours. Elo is the difference between the two sides, with
a 95% error margin.

| Match | Games | Wins / draws / losses | Score | Elo |
|---|---|---|---|---|
| Phase 3 vs Phase 2 | 100 | 99 / 1 / 0 | 99.5% | far above (too lopsided to measure) |
| net1 vs Phase 3 (classical) | 100 | 49 / 15 / 36 | 56.5% | +45 ± 63 (not significant) |
| net2 vs Phase 3 (classical) | 200 | 163 / 6 / 31 | 83.0% | **+275 ± 64** |
| net2 vs net1 | 100 | 67 / 25 / 8 | 79.5% | +235 ± 67 |

The net2 vs Phase 3 match had 13 losses on time (net2 4, Phase 3 9), caused by a background job sharing
the 4 CPUs. The default Move Overhead was raised to 30 ms afterwards.

### SPRT tests

An SPRT (sequential probability ratio test) plays games until it is statistically confident whether a
change gains at least 5 Elo (accept) or gains nothing (reject), with 5% error rates each way.

| Change | Games | W / D / L | Outcome |
|---|---|---|---|
| Material scaling of the NNUE score (branch `sprt/material-scale`) | 95 | 24 / 45 / 26 | Stopped early when the cloud machine paused; no verdict |

A typical SPRT needs 5,000–40,000 games, so it needs a machine with many cores.

## What has not been measured

- **Absolute rating.** The ~3000–3300 CCRL figure is an estimate based on the feature set and the gains
  above. No gauntlet against engines with published CCRL ratings has been run yet.
- **Human evaluation.** The engine has not yet played rated games against people. The `lichess-bot` tool
  is built and tested offline, but it has not been run with a lichess BOT account. Running it would give a
  lichess rating and real games for people to review.
- **Longer time controls and multiple threads.** All matches were at 8+0.08 on one thread.

## Running tests yourself

```bash
tests/sprt/get_fastchess.sh                      # builds tests/sprt/fastchess once
tests/sprt/sprt.sh main my-branch                # 8+0.08, SPRT [0, 5]
tests/sprt/sprt.sh main my-branch --tc 40+0.4    # longer time control for search changes
tests/sprt/sprt.sh main WORKTREE                 # test uncommitted changes
```

The script builds both versions in separate git worktrees, warns if their bench counts are identical,
runs fastchess on the 10,000-opening book `tests/books/random8_10k.epd`, and writes a summary and the
games to `sprt-results/`. Exit codes: 0 accept (merge), 1 reject, 2 undecided at `--max-games`, 3 error.
Other options: `--concurrency`, `--elo0`, `--elo1`, `--hash`, `--threads`, `--book`, `--max-games`,
`--cmake-args`.
