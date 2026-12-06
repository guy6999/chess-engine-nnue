# Halcyon (working name)

A UCI chess engine in pure C++20. The goal is 3600+ Elo on the CCRL scale, with a SIMD NNUE evaluator
plus a self-play data generator and trainer, also in C++.

## Status

| Phase | Contents | State |
|---|---|---|
| 1 | Bitboards, magic/PEXT attacks, 16-bit moves, FEN + Chess960, fully legal movegen, perft | done |
| 2 | Non-blocking UCI loop, lockless 128-bit TT, iterative deepening + aspiration windows, fail-soft PVS, qsearch, Lazy SMP, time management, `bench` | done |
| 3 | SEE, histories, LMR / NMP / RFP / FP / LMP, singular extensions, ProbCut, correction history, Syzygy, thread voting | done |
| 4 | AVX2 / AVX-512 / NEON NNUE, Finny tables, datagen, trainer, Lichess tools | next |
| 5 | fastchess SPRT tooling | |

## Build

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

Options: `-DENGINE_ARCH=native|avx512vnni|avx512|avx2|sse41|neon|generic`, `-DENGINE_USE_PEXT=OFF`
(recommended on AMD Zen 1/2), `-DENGINE_LTO=OFF`, `-DENGINE_WITH_SYZYGY=ON` (fetches Fathom; the
default binary has no dependencies).

## Search

- Iterative deepening, aspiration windows (widening, fail-high depth reduction), fail-soft PVS
- Lockless 128-bit TT shared by all threads (Lazy SMP), with thread voting for the final move
- Move ordering: TT move, good captures (MVV + capture history, SEE-gated), 2 killers,
  countermove, quiets by butterfly + 1/2/4-ply continuation history, bad captures last
- Pruning: reverse futility, razoring, null move (with verification at depth >= 14), ProbCut,
  internal iterative reductions, late move pruning, futility, continuation-history and SEE pruning
- Late move reductions from a log table, adjusted by history, PV/ttPv, improving, cut-node,
  check, and child cutoff counts, with deeper/shallower re-searches
- Singular extensions with double, multi-cut and negative extensions; check extension
- Quiescence search with SEE pruning, delta pruning and limited quiet evasions
- Static-eval correction history (pawn structure + non-pawn material keys)
- Syzygy WDL probing in search; DTZ-based root move filtering (optional build)
- Time management: soft/hard limits, scaled by best-move stability, score drops and the share of
  nodes spent on the best move

## Usage

```bash
./build/engine                      # UCI mode
./build/engine bench [depth] [threads] [hashMB]
./build/engine perft <depth> [fen]
./build/engine perft-suite [maxdepth]
```

Extra UCI commands: `d` (print FEN), `eval`, `bench`, `go perft N`.

## Tests

```bash
cd build && ctest --output-on-failure
../tests/selfplay_smoke.sh ./engine ./engine 4 3000 30
```

- `perft-suite`: 26 reference positions (standard, edge cases, Chess960). It also recomputes every
  hash from scratch, checks that the noisy and quiet move lists exactly partition the full list,
  and tests `is_legal` against the generator on all 65,536 move encodings.
- `tests/uci_test.sh`: 36 scripted protocol checks, covering handshake, options, `isready`
  mid-search, `stop` latency, movetime / clock / nodes / mate / searchmoves, ponder + ponderhit,
  Chess960 castling, malformed input, and `quit` during a search.
- `bench_deterministic`: single-threaded node counts must match exactly between runs.
- SEE unit tests run as part of `perft-suite`.

Match testing uses [fastchess](https://github.com/Disservin/fastchess) with the bundled opening book
`tests/books/openings.epd` (49 positions, each played with both colours).

## Match results

| Test | Time control | Result |
|---|---|---|
| Phase 3 vs Phase 2 | 8+0.08, 1 thread, 16 MB, 100 games | +99 =1 -0 (99.5%), no time losses |
