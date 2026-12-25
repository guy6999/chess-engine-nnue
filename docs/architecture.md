# Architecture

Halcyon is one binary, `engine`, built from about 6,500 lines of C++20. With no arguments it runs the UCI
protocol; with a subcommand it runs one of the built-in tools (see [usage.md](usage.md)).

```
GUI or match tool
      │  UCI text commands
      ▼
UCI loop (src/uci)
      │  go / stop
      ▼
Search (src/search) ── one worker per thread (Lazy SMP)
      │        ├── transposition table, shared by all threads
      │        └── Syzygy endgame tables (optional)
      │
      ├── Board (src/board): make/unmake moves, legal move lists
      └── Evaluation: NNUE (src/nnue), classical fallback (src/eval)
```

## Board (`src/board/`)

- **Bitboards:** one 64-bit integer per piece type and colour.
- **Sliding attacks:** PEXT lookups on CPUs with fast BMI2, magic bitboards elsewhere
  (`-DENGINE_USE_PEXT=OFF` for AMD Zen 1/2, where PEXT is slow).
- **Moves:** 16-bit encoding (from, to, flags). Fully legal generation, plus separate noisy
  (captures and promotions) and quiet lists for the search.
- **Chess960:** castling is encoded king-takes-rook, so standard chess and Chess960 share one code path.
- **Zobrist hashing:** incremental position keys, plus pawn and non-pawn keys used by correction history.
- **Perft:** counts all move sequences to a given depth, the standard correctness check.

## Search (`src/search/`)

- Iterative deepening with aspiration windows, fail-soft principal variation search (PVS).
- **Transposition table:** lockless, 128-bit entries, shared by all threads.
- **Lazy SMP:** every thread searches the same position; they share results through the table, and the
  final move is chosen by thread voting.
- **Move ordering:** table move, good captures (MVV + capture history, gated by static exchange
  evaluation), two killers, countermove, quiet moves by butterfly and continuation histories, bad
  captures last.
- **Pruning:** reverse futility, razoring, null move (verified at depth 14+), ProbCut, internal
  iterative reductions, late-move pruning, futility, history and SEE pruning.
- **Reductions and extensions:** late-move reductions from a log table, adjusted by history, PV status,
  improving, cut-node and check; singular extensions with double, multi-cut and negative extensions.
- **Quiescence search** with SEE and delta pruning.
- **Correction history:** learns where the static evaluation tends to be wrong (by pawn structure and
  non-pawn material) and corrects it.
- **Time management:** soft and hard limits scaled by best-move stability, score drops and node share.

## Evaluation (`src/nnue/`, `src/eval/`)

The default evaluation is a neural network built into the binary; see [nnue.md](nnue.md). The classical
hand-written evaluation from Phase 2–3 is kept as a fallback when the engine is built without a net.

## UCI (`src/uci/`)

A non-blocking command loop: `isready` and `stop` are answered while a search runs. Supports pondering,
`searchmoves`, node/depth/mate/movetime limits, Chess960 and WDL output. Extra commands for debugging:
`d` (print the board), `eval`, `bench`, `go perft N`.

## Tools (`src/tools/`, `src/net/`)

| Tool | File | Purpose |
|---|---|---|
| `datagen` | datagen.cpp | Self-play games that produce training positions |
| `genbook` | datagen.cpp | Builds balanced opening books for matches |
| `data-stats` | datastats.cpp | Summarises a training-data file |
| `train` | train.cpp | Trains a network on CPU with SIMD and exports it |
| `lichess-ingest` | lichess_ingest.cpp | Converts the lichess evaluation database to training data |
| `lichess-bot` | lichess_bot.cpp | Plays on lichess.org through the Bot API |
| `match` | match.cpp | Plays two nets against each other over UCI and runs an SPRT |
| `studio` | studio.cpp, studio_ui.h | Web dashboard that runs the datagen → train → match loop ([studio.md](studio.md)) |

`proc.cpp` starts child processes; `match` and `studio` run the engine itself as a child, because the
net is a single global and two nets cannot share one process.

`src/net/` holds a small libcurl wrapper and an allocation-free JSON scanner. Both are compiled only when
the build enables lichess support; otherwise the core binary has no outside dependencies.

## Build flags

The CMake build uses `-O3 -march=native -flto`, no exceptions and no RTTI. SIMD code is selected at build
time (`-DENGINE_ARCH=avx512vnni|avx512|avx2|sse41|neon|generic`); every path gives identical search
results. Full options are in [usage.md](usage.md).
