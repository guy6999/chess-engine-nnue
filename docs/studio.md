# Halcyon Studio: training on your own computer

Halcyon Studio is a dashboard that runs the engine's improvement loop on any desktop or laptop and shows
what it is doing. You launch it, press **Start training**, and watch each step: generating games,
training a new net, testing it in matches, and keeping it if it is stronger. You get a notification when
a step or round finishes.

Everything runs locally. The dashboard is a web page served by the engine itself, so it needs no
internet connection, no Python and no extra software beyond a C++ compiler and CMake.

## 1. Install the tools (once)

| Computer | What to do |
|---|---|
| **Windows 10/11** | Open PowerShell as administrator, run `wsl --install`, restart. Then in the Ubuntu window that opens: `sudo apt update && sudo apt install -y build-essential cmake git libcurl4-openssl-dev pkg-config` |
| **macOS** | In Terminal: `xcode-select --install`, then install [Homebrew](https://brew.sh) and run `brew install cmake` |
| **Linux (Ubuntu/Debian)** | `sudo apt install -y build-essential cmake git libcurl4-openssl-dev pkg-config` |

## 2. Get the code (once)

```bash
git clone https://github.com/guy6999/chess-engine-nnue.git
cd chess-engine-nnue
```

On Windows, run this inside the Ubuntu (WSL) window. The project then lives in your WSL home folder,
which keeps builds fast.

## 3. Launch

| Computer | How |
|---|---|
| Linux, macOS, or the WSL window | `./studio.sh` |
| Windows Explorer | Double-click `studio.cmd` in the project folder (starts `studio.sh` inside WSL) |

The first launch builds the engine, which takes a few minutes. Your browser then opens
**http://localhost:8080**. Keep the terminal window open: closing it stops training. A step that was
running is stopped and picks up again the next time you launch.

Options: `./studio.sh --port 9000`, `./studio.sh --dir /path/with/space` (where data and nets are stored;
default `runs/` in the project folder).

## 4. Choose settings and start

Open **Settings** on the page before the first start:

- **CPU threads to use.** Defaults to all but one core. Lower it if you want to keep using the computer.
- **Base data.** Strongly recommended. Without it, the first new nets learn only from a few hundred
  thousand self-play positions and lose badly to the built-in net, which was trained on 44.8M positions.
  Either point it at an existing `.bin` file, or tick **Download lichess evaluations**: a one-time
  download and filter of about 30–60 minutes that needs about 1.5 GB of disk space for the result.
- **Rounds to run.** 0 means keep going until you press Stop.

Then press **Start training**. Click **Enable notifications** to get desktop pop-ups when steps finish.

## 5. What you see

| Part of the page | Shows |
|---|---|
| Top tiles | Rounds finished (kept / discarded), estimated Elo gained, training-set size, running time, machine |
| Current round | One card per step with status, progress bar, details, time taken and an estimate of time left |
| Training loss | Training and validation loss per epoch for the net being trained |
| Match | Live wins / draws / losses, the Elo difference with its error margin, and the SPRT gauge from "not stronger" to "stronger" |
| Progress across rounds | Estimated Elo gained over the starting net, and a table of every round |
| Log | The commands being run and their output; full logs are in `runs/logs/` |

## 6. How long it takes

A round's length depends on the settings and the number of cores. Rough figures for the defaults with
lichess base data (44M positions):

| Step | 4 cores | 16 cores |
|---|---|---|
| Self-play (4,000 games at 5,000 nodes) | ~15–30 min | ~5–10 min |
| Training (10 epochs over ~45M positions) | ~80–90 min | ~25–30 min |
| Match (up to 4,000 games at 8+0.08) | up to ~8–9 h | up to ~2 h |

Many rounds end the match early, once the SPRT is confident; a clearly weaker net is usually rejected within a few hundred games. Lower **Max games** for quicker but less certain rounds.

## 7. Using the result

Each kept net is copied to `runs/best.nnue`, and every net trained is in `runs/nets/`. To make the
engine use the best net:

- for one session: in a chess GUI set the UCI option `EvalFile` to the full path of `runs/best.nnue`;
- permanently: copy it to `nets/default.nnue` and rebuild (`cmake --build build`), then run an SPRT
  against `main` before committing it (see [testing-and-results.md](testing-and-results.md)).

## Watching from another device

By default the dashboard is only reachable from the computer it runs on. To check progress from a phone
or another computer on the same home network, start it with `./studio.sh --host 0.0.0.0` and open
`http://<that computer's IP address>:8080`. There is no password: anyone on the network can then start
and stop training, so only do this on a network you trust. Desktop notifications only work on the
computer running the studio (browsers allow them only on `localhost` or HTTPS).

## Files in the run directory

```
runs/
  settings.json        your settings
  history.jsonl        one line per finished round
  best.nnue            the current best net (missing until a round is kept)
  data/selfplay_rNNN.bin, data/lichess.bin
  nets/rNNN.nnue       every trained net
  logs/                full output of every step
```

Delete the folder to start over. The data files are reused by every round, so keep them while training.

## Troubleshooting

| Problem | Fix |
|---|---|
| "needs 'cmake', which is not installed" | Do step 1 for your system |
| Page says "disconnected" | The terminal window was closed or Ctrl+C was pressed; run `./studio.sh` again |
| "cannot listen on 127.0.0.1:8080" | Another program uses the port: `./studio.sh --port 8090` |
| Download option fails | The build lacks libcurl: install `libcurl4-openssl-dev`, delete the `build` folder, launch again |
| Every new net is discarded | Expected without base data for many rounds; add base data |
| Laptop goes to sleep | Training pauses while asleep; turn off sleep while training or use a desktop |

## Command line equivalents

The studio runs these commands, which also work on their own:

```bash
./build/engine datagen <threads> <games> out.bin <nodes> [best.nnue]
./build/engine train base.bin,selfplay.bin new.nnue --epochs 10
./build/engine match --a new.nnue --b best.nnue --tc 8+0.08 --games 4000
```
