# Halcyon (working name)

A UCI chess engine in pure C++20. The goal is 3600+ Elo on the CCRL scale, with a SIMD NNUE evaluator
plus a self-play data generator and trainer, also in C++.

## Status

| Phase | Contents | State |
|---|---|---|
| 1 | Bitboards, magic/PEXT attacks, 16-bit moves, FEN + Chess960, fully legal movegen, perft | done |
| 2 | Non-blocking UCI loop, lockless 128-bit TT, iterative deepening + aspiration windows, fail-soft PVS, qsearch, Lazy SMP, time management, `bench` | done |
| 3 | SEE, histories, LMR / NMP / RFP / FP / LMP, singular extensions, ProbCut, Syzygy | next |
| 4 | AVX2 / AVX-512 / NEON NNUE, Finny tables, datagen, trainer, Lichess tools | |
| 5 | fastchess SPRT tooling | |

## Build

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

Options: `-DENGINE_ARCH=native|avx512vnni|avx512|avx2|sse41|neon|generic`, `-DENGINE_USE_PEXT=OFF`
(recommended on AMD Zen 1/2), `-DENGINE_LTO=OFF`.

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
