# Halcyon

Halcyon is a chess engine written entirely in C++20. It speaks the standard UCI protocol, so it plugs into
any chess GUI (Arena, Cute Chess, En Croissant, Banksia) or match tool.

**Goal:** reach 3600+ Elo on the [CCRL](https://computerchess.org.uk/ccrl/) scale with a self-contained
codebase. The engine, its neural-network evaluation, the training-data generator, the trainer and the
lichess tools are all C++. No Python, no Rust, and no outside libraries in the core binary.

## Where it stands

| | |
|---|---|
| Estimated strength | **~3000–3300 CCRL** (an estimate; not yet measured against rated engines) |
| Biggest measured gain | Neural-network eval beat the hand-written eval by **+275 ± 64 Elo** (200 games) |
| Speed | 1.9M nodes/s on one thread with the neural network; scales over threads with Lazy SMP |
| Tests | 7 of 7 automated suites pass |
| Development | All 5 planned phases are complete (see below) |

| Phase | What it added | State |
|---|---|---|
| 1 | Board representation, legal move generation, perft | done |
| 2 | UCI protocol, alpha-beta search, transposition table, time management | done |
| 3 | Advanced pruning and extensions, Syzygy endgame tables, multi-threaded search | done |
| 4 | SIMD neural-network evaluation (NNUE), data generator, trainer, lichess tools | done |
| 5 | Automated statistical testing (SPRT) with fastchess | done (tools) |

## Quick start

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/engine            # starts in UCI mode; point your chess GUI at this binary
./build/engine bench      # speed check; should print "Nodes searched  : 2796318"
```

The trained network is built into the binary, so `build/engine` is the only file you need.

## Train it on your own computer

```bash
./studio.sh        # Linux, macOS, WSL; on Windows double-click studio.cmd
```

This builds the engine and opens **Halcyon Studio** in your browser: a dashboard that runs the
improvement loop (self-play → train → match → keep or discard), shows live progress for every step,
and notifies you when steps and rounds finish. See [docs/studio.md](docs/studio.md).

## Documentation

| Read this | To learn |
|---|---|
| [docs/architecture.md](docs/architecture.md) | How the code is organised: board, search, evaluation, UCI, tools |
| [docs/nnue.md](docs/nnue.md) | The neural network: layout, quantisation, how it is evaluated fast |
| [docs/data-and-training.md](docs/data-and-training.md) | What the network was trained on and how training works |
| [docs/testing-and-results.md](docs/testing-and-results.md) | Every test suite, every match result, and what has not been measured yet |
| [docs/roadmap.md](docs/roadmap.md) | What is needed to continue, potential improvements, the path to 3600 |
| [docs/studio.md](docs/studio.md) | Running the training dashboard on another desktop or laptop, step by step |
| [docs/usage.md](docs/usage.md) | Build options, all commands, UCI options, running the lichess bot |

## Repository layout

```
src/board/    board representation, move generation, perft
src/search/   search, move ordering, transposition table, Syzygy probing
src/eval/     classical hand-written evaluation (fallback)
src/nnue/     neural-network inference, training-record format, SIMD self-test
src/uci/      UCI protocol loop and output
src/tools/    datagen, trainer, match runner, Studio dashboard, lichess ingest and bot
src/net/      HTTP and JSON helpers used by the lichess tools
nets/         default.nnue, the network embedded in the binary
tests/        protocol, pipeline and self-play tests; SPRT scripts; opening books
docs/         the guides listed above
studio.sh     launcher for the training dashboard (studio.cmd on Windows)
```

## Contributing a change

Every change that affects playing strength must pass an SPRT test against `main` before it is merged:

```bash
tests/sprt/get_fastchess.sh            # once
tests/sprt/sprt.sh main my-branch      # exits 0 = stronger (merge), 1 = not stronger (reject)
```

Put the bench node count in the commit message (`Bench: 2796318`). See
[docs/testing-and-results.md](docs/testing-and-results.md) for details.
