# Usage

## Building

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

| Option | Default | Effect |
|---|---|---|
| `-DENGINE_ARCH=` | `native` | `native`, `avx512vnni`, `avx512`, `avx2`, `sse41`, `neon` or `generic` |
| `-DENGINE_USE_PEXT=OFF` | on | Use magic bitboards instead of PEXT (recommended on AMD Zen 1/2) |
| `-DENGINE_LTO=OFF` | on | Disable link-time optimisation |
| `-DENGINE_WITH_SYZYGY=ON` | off | Syzygy endgame tables (fetches Fathom) |
| `-DENGINE_WITH_LICHESS=ON` | off | Links libcurl and libzstd: `.zst` and URL input for `lichess-ingest`, and `lichess-bot` |
| `-DENGINE_EVAL_FILE=path.nnue` | `nets/default.nnue` | Net to embed; without one the classical evaluation is used |

The default build has no outside dependencies.

## Commands

```bash
./build/engine                                   # UCI mode
./build/engine bench [depth] [threads] [hashMB]  # speed and node-count signature
./build/engine perft <depth> [fen]               # move-generation check
./build/engine perft-suite [maxdepth]            # 26 reference positions
./build/engine nnue-test                         # SIMD vs scalar network check
```

Training data and nets:

```bash
./build/engine datagen <threads> <games> <out.bin> [nodes] [net.nnue]
./build/engine genbook <count> <out.epd> [plies] [maxcp] [threads]
./build/engine lichess-ingest <file.jsonl.zst | URL | -> <out.bin> [--min-depth 40] [--max N]
./build/engine data-stats <file.bin> [n]
./build/engine train <data.bin> <out.nnue> [--epochs 10] [--lr 0.001] [--wd 0.01] [--wdl 0.25]
                     [--batch 16384] [--buckets 1|4|16] [--no-factoriser] [--threads N]
                     [--seed N] [--max-positions N]
```

## UCI options

| Option | Default | Notes |
|---|---|---|
| Hash | 64 MB | 1–65536 |
| Threads | 1 | 1–256 |
| Move Overhead | 30 ms | Time kept back per move for communication lag |
| Ponder | false | |
| SyzygyPath | empty | Needs a build with Syzygy |
| EvalFile | `<embedded.nnue>` | Path to another net |
| UCI_ShowWDL | true | Win/draw/loss estimate in `info` lines |
| UCI_Chess960 | false | |
| Clear Hash | button | |

Extra commands: `d` (print the board and FEN), `eval`, `bench`, `go perft N`.

## Playing on lichess

`lichess-bot` connects the engine to [lichess.org](https://lichess.org) through the Bot API. It needs a
build with `-DENGINE_WITH_LICHESS=ON` and a lichess account upgraded to a BOT account.

```bash
LICHESS_TOKEN=... ./build/engine lichess-bot [--threads N] [--hash MB] [--max-games N]
                                             [--overhead 100] [--rated-only | --casual-only]
```

- It accepts standard and Chess960 challenges with real-time clocks and declines others or when busy.
- The token is read from the command line or `LICHESS_TOKEN` and is never printed. Do not commit it.
- Upgrading an account to BOT is permanent and only allowed for accounts with no games played. The tool
  never does it automatically; it explains how when the account is not a BOT.
