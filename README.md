# Halcyon (working name)

A UCI chess engine in pure C++20. The goal is 3600+ Elo on the CCRL scale, with a SIMD NNUE evaluator
plus a self-play data generator and trainer, also in C++.

## Status

| Phase | Contents | State |
|---|---|---|
| 1 | Bitboards, magic/PEXT attacks, 16-bit moves, FEN + Chess960, fully legal movegen, perft | done |
| 2 | Non-blocking UCI loop, lockless 128-bit TT, iterative deepening + aspiration windows, fail-soft PVS, qsearch, Lazy SMP, time management, `bench` | done |
| 3 | SEE, histories, LMR / NMP / RFP / FP / LMP, singular extensions, ProbCut, correction history, Syzygy, thread voting | done |
| 4 | AVX2 / AVX-512 VNNI / NEON NNUE, Finny tables, datagen, trainer, Lichess tools | in progress (tools done, net training) |
| 5 | fastchess SPRT tooling | |

## Build

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

Options: `-DENGINE_ARCH=native|avx512vnni|avx512|avx2|sse41|neon|generic`, `-DENGINE_USE_PEXT=OFF`
(recommended on AMD Zen 1/2), `-DENGINE_LTO=OFF`, `-DENGINE_WITH_SYZYGY=ON` (fetches Fathom; the
default binary has no dependencies).

- `-DENGINE_WITH_LICHESS=ON` links libcurl and libzstd, which adds `.zst` and URL input to
  `lichess-ingest` and enables `lichess-bot`. The libraries are found with find_package / pkg-config,
  and zstd is fetched if it is missing.
- `-DENGINE_EVAL_FILE=path.nnue` selects the net to embed (default `nets/default.nnue`). Without a net
  the binary uses the classical evaluation.

## NNUE

Topology `(768 x KB king-bucketed inputs, horizontally mirrored -> 1024)x2 -> SCReLU -> 1`, with one of
8 output buckets chosen by piece count. The bucket count (1, 4 or 16) and the layout are stored in the net
file. The feature transformer is int16 (QA = 255) and the output weights int8 (QB = 64). Kernels:
AVX-512 VNNI (`vpdpwssd`), AVX-512, AVX2 / AVX-VNNI, NEON and scalar, checked against each other by
`engine nnue-test`.

Accumulators sit in a ply-indexed stack updated lazily from per-move dirty-piece records. King moves that
change bucket or mirroring refresh from a Finny table (cached accumulator plus piece bitboards per
perspective, bucket and mirror state).

The default net is embedded with `.incbin`. `setoption name EvalFile value <file>` loads another one, and
`<embedded.nnue>` restores it.

### Training pipeline (all C++)

```bash
./build/engine datagen <threads> <games> <out.bin> [nodes]       # self-play, fixed nodes (default 5000)
./build/engine lichess-ingest <lichess_db_eval.jsonl.zst | URL | -> <out.bin> [--min-depth 40] [--max N]
./build/engine data-stats <file.bin> [n]                         # counts, result split, first n as FEN
./build/engine train <data.bin> <out.nnue> [--epochs 10] [--lr 0.001] [--wd 0.01] [--wdl 0.25]
                     [--batch 16384] [--buckets 1|4|16] [--no-factoriser] [--threads N]
./build/engine lichess-bot <token>   # or LICHESS_TOKEN=...; needs a BOT account
```

- Records are 32 bytes: an occupancy bitboard, a 4-bit code per piece, the score (White's point of
  view), the game result (or unknown) and the side to move.
- datagen: random 8-9 ply openings, adjudication, and no positions that are in check, have a noisy best
  move or have a mate score.
- lichess-ingest: streams the cloud-eval database through libcurl and libzstd and scans each JSON line
  without allocating. It keeps the deepest evaluation's best line and drops shallow, mate, in-check and
  noisy-best-move positions.
- train: float32 master weights and explicit SIMD kernels. Threads accumulate gradients over slices of
  each batch, then reduce and apply AdamW over disjoint row ranges. It uses a cosine learning-rate decay,
  an optional king-bucket factoriser and a 1% validation split. After each epoch it exports the
  quantised net and checks it against the float model.
- lichess-bot: event stream, challenge filter (standard / chess960, real-time clocks), one in-memory
  `Engine` per game, and reconnection with backoff. The token is never printed.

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
| Phase 4 net1 (4 buckets, 6.5M positions) vs Phase 3 | 8+0.08, 1 thread, 16 MB, 100 games | +49 =15 -36 (56.5%), +45 ± 63 Elo |
