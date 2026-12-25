# Roadmap: what is needed to continue

The engine is complete and working; what remains is making it stronger. The main limit is now compute
time for data generation and testing, not missing code.

## What is needed to continue

1. **A multi-core machine.** 16–32+ cores running around the clock. Self-play data and SPRT tests both
   scale with cores; on 4 cores one improvement round takes about 4–6 hours.
2. **Run the automated improvement loop.** Halcyon Studio ([studio.md](studio.md)) repeats:
   1. generate self-play data with the current best net;
   2. train a new net on the old data plus the new;
   3. run an SPRT of the new net against the current best;
   4. keep the new net if it passes, otherwise discard it;
   5. save progress after every step so it can resume after an interruption.

   It is built and tested; it now needs long runs on real hardware.
3. **A measured rating.** Run a gauntlet against several engines with published CCRL ratings, so
   progress is tracked against a real number instead of an estimate.
4. **Human games.** Run `lichess-bot` on a lichess BOT account for a lichess rating and games people can
   review (see [usage.md](usage.md)).

## Potential improvements, by expected payoff

| Area | Idea | Why it should help |
|---|---|---|
| Data | 500M–2B positions, mostly self-play from the newest net | net2 has stopped improving on its 44.8M positions |
| Data | Re-score lichess positions with Halcyon's own search; filter by agreement | Better-matched targets for this engine |
| Network | Compare hidden sizes 512 / 1024 / 1536 on the same data | Bigger judges better but runs slower; the best trade-off is unmeasured |
| Network | Compare 4 vs 16 king buckets on the same data | net2 changed buckets and data at once |
| Network | Tune the score / result mix (now 75 / 25), learning rate, epochs | Cheap to test; often worth several Elo |
| Search | Build an SPSA tuner and retune pruning and reduction settings | They were tuned for the classical eval, not the NNUE |
| Search | SPRT the pending material-scaling patch (`sprt/material-scale`) | Common gain in NNUE engines |
| Speed | Faster accumulator updates, evaluation caching | NNUE search runs at 1.9M nodes/s vs 3.1M classical |
| Testing | Longer time controls and multi-threaded matches | All results so far are 8+0.08 on one thread |

## Estimated path to 3600

These are rough estimates, not measurements.

| Stage | Estimated CCRL rating | Assumes |
|---|---|---|
| Today (net2) | 3000–3300 | Current engine |
| After 1 month | 3250–3500 | Loop running daily, first network experiments, search retune |
| After 3–6 months | 3450–3650 | Dedicated 16–32 core machine, hundreds of millions of self-play positions |
| After 6–12 months | 3550–3700 | Continued loop, larger nets, billions of positions |

## Open issues

- [x] Build the automated improvement loop (Halcyon Studio).
- [ ] Run the loop for weeks on a multi-core machine.
- [ ] Run a CCRL-anchored gauntlet.
- [ ] Complete the SPRT for `sprt/material-scale`.
- [ ] Re-run net2 vs Phase 3 without background load (13 time losses in the original match).
- [ ] Build an SPSA tuner.
