# Neural network (NNUE)

The engine judges positions with an NNUE ("efficiently updatable neural network"). It is small enough to
run millions of times per second on a CPU, because most of its work is updated incrementally as moves are
made rather than recomputed.

## Layout

```
  White's view                         Black's view
  768 inputs × 16 king buckets         768 inputs × 16 king buckets
  (piece type × colour × square)       (same, from Black's side)
            │                                   │
            ▼                                   ▼
     1024 hidden neurons                 1024 hidden neurons      ← feature transformer
            │                                   │                    (the "accumulators")
            └──────── side to move first ───────┘
                              │
                     2048 values, SCReLU
                              │
                              ▼
              1 output, from one of 8 output buckets            ← chosen by piece count
                              │
                    × 400 = score in centipawns
```

- **Inputs:** 768 = 12 piece kinds × 64 squares, seen once from each side's point of view.
- **King buckets (16):** the input weights depend on where that side's king stands, so the net can learn
  king-safety patterns. The board is mirrored left-right so the king is always on files a–d, which halves
  the number of buckets needed. The bucket layout is stored in the net file.
- **Hidden layer:** 1024 neurons per side.
- **Activation:** SCReLU, squared clipped ReLU: `clamp(x, 0, 1)²`.
- **Output buckets (8):** one of 8 output layers is used depending on how many pieces are on the board, so
  openings, middlegames and endgames get separate final weights.

## Quantisation

Training uses 32-bit floats; the engine uses integers for speed.

| Part | Type | Scale |
|---|---|---|
| Feature transformer weights and biases | int16 | QA = 255 |
| Output weights | int8 | QB = 64 |
| Output bias | int32 | QA × QB |

The trainer measures the difference between the float and integer versions after export. For the current
net it is 3.9 centipawns on average.

## Fast evaluation

- **Accumulator stack:** each ply keeps its hidden-layer values. A move only adds and subtracts the
  weights of the 2–4 inputs it changes, instead of recomputing all 1024 sums.
- **Lazy updates:** the update is done only when a position is actually evaluated.
- **Finny tables:** when a king move changes bucket or mirroring, the accumulator is rebuilt from a cached
  copy for that bucket rather than from scratch.
- **SIMD kernels:** AVX-512 VNNI (`vpdpwssd`), AVX-512, AVX2 / AVX-VNNI, NEON and scalar. `engine
  nnue-test` checks that all of them give identical results.

## Net file format

A net file starts with a 52-byte header, then the weights:

| Field | Size | Meaning |
|---|---|---|
| magic | 4 bytes | `HLNN` |
| version | 4 bytes | currently 1 |
| kingBuckets | 4 bytes | 1, 4 or 16 |
| l1 | 4 bytes | hidden size (1024) |
| outputBuckets | 4 bytes | 8 |
| layout | 32 bytes | king bucket for each of the 32 squares on files a–d |

The default net (`nets/default.nnue`, 25 MB) is embedded in the binary at build time. To use another:
`setoption name EvalFile value my.nnue`; `<embedded.nnue>` switches back.

## The current net (net2)

| Property | Value |
|---|---|
| King buckets | 16, trained with a factoriser (shared weights that help rarely seen buckets) |
| Hidden size | 1024 |
| Training data | 44.8M positions (see [data-and-training.md](data-and-training.md)) |
| Final validation loss | 0.0063 |
| Quantisation error | 3.9 cp |
| Strength | +275 ± 64 Elo over the classical evaluation |

The layout (1024 hidden, 16 king buckets, 8 output buckets) was set in the project specification, not
chosen by experiment. Comparing sizes is listed in [roadmap.md](roadmap.md).
