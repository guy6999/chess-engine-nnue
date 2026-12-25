# Data and training

The network learns by example: it is shown millions of positions, each with a score, and adjusts its
weights to predict those scores. Data quality and quantity are the main limits on its strength.

## Training data so far

The current net (net2) was trained on **44,817,708 positions**:

| Source | Positions | Produced by |
|---|---|---|
| lichess cloud-evaluation database | 44.1M | `lichess-ingest`: Stockfish analyses of positions from lichess, depth 30 or more |
| Halcyon self-play, classical evaluation | 0.55M | `datagen` at 5,000 nodes per move |
| Halcyon self-play, net1 | 0.15M | `datagen` with the first trained net |

The full lichess database run scanned 418.7M lines and kept 44.1M positions, taking about 30 minutes.

### Filters

A position is dropped if:

- the side to move is in check;
- the best move is a capture or promotion (the score would depend on the exchange, not the position);
- the score is a forced mate;
- the record is invalid (more than 32 pieces, or not exactly one king per side).

### Record format

Each position is stored as a fixed 32-byte record (`src/nnue/data.h`): an occupancy bitboard, a 4-bit
code per piece, the score from White's point of view (clamped to ±32,000), the game result (win, draw,
loss, or unknown for lichess positions) and the side to move. Files are plain arrays of records, so
several can be joined with `cat`.

## Self-play data generation (`datagen`)

1. Start each game from a random 8–9 ply opening, kept only if a short search scores it within ±400 cp.
2. Each side searches a fixed number of nodes (default 5,000, varied ±1/8 so games differ).
3. Record every quiet position with its search score.
4. End the game by adjudication: a win once the score stays above 2,500 cp for 4 plies, a draw once it
   stays within ±8 cp for 12 plies after move 40, or at 400 plies.
5. Write the game result into every record from that game.

Self-play from the newest net is the usual way strong engines improve: each net teaches the next one.

## Training (`train`)

| Setting | Value used for net2 |
|---|---|
| Optimiser | AdamW, weight decay 0.01 |
| Learning rate | 0.001 with cosine decay |
| Batch size | 16,384 positions |
| Epochs | 10 |
| Target | 75% the score (as a win probability, sigmoid(score / 400)), 25% the game result |
| Loss | mean squared error between sigmoid(output) and the target |
| Validation | 1% of positions held back to check the net generalises |
| Factoriser | on: an extra shared set of input weights added to every king bucket during training |

The trainer is plain C++ with explicit SIMD (AVX-512, AVX2, NEON or scalar). Each thread computes
gradients on a slice of the batch, then the threads reduce them and apply AdamW on separate row ranges.
It trained net2 at about 90,000 positions per second on 4 cores. After each epoch it exports the
quantised net and reports the error against the float model.

## Training history

| Net | King buckets | Positions | Epochs | Best validation loss | Result |
|---|---|---|---|---|---|
| net1 | 4 | 6.5M | 8 | 0.006877 (epoch 8) | +45 ± 63 Elo vs classical (not significant) |
| net2 | 16 + factoriser | 44.8M | 10 | 0.006253 (epoch 7) | +275 ± 64 Elo vs classical; +235 ± 67 vs net1 |

Validation loss per epoch:

| Epoch | net1 | net2 |
|---|---|---|
| 1 | 0.008472 | 0.007076 |
| 2 | 0.007703 | 0.006616 |
| 3 | 0.007316 | 0.006413 |
| 4 | 0.007104 | 0.006316 |
| 5 | 0.006975 | 0.006280 |
| 6 | 0.006912 | 0.006255 |
| 7 | 0.006889 | 0.006253 |
| 8 | 0.006877 | 0.006263 |
| 9 | | 0.006282 |
| 10 | | 0.006299 |

net2's validation loss stopped improving after epoch 7 while its training loss kept falling. The net has
learned most of what this data can teach; more data, not more epochs, is the next step.

net2 changed two things at once (more buckets and 7× more data), so the results cannot say which mattered
more. One-change-at-a-time experiments are listed in [roadmap.md](roadmap.md).

## Reproducing net2

```bash
./build/engine lichess-ingest https://database.lichess.org/lichess_db_eval.jsonl.zst lichess.bin --min-depth 30
./build/engine datagen 4 20000 selfplay.bin 5000
cat lichess.bin selfplay.bin > all.bin
./build/engine train all.bin net2.nnue --epochs 10 --lr 0.001 --wd 0.01 --wdl 0.25 --buckets 16
```

URL input needs a build with `-DENGINE_WITH_LICHESS=ON`. The self-play count above is an example; net2
used about 0.7M self-play positions in total.
