#!/usr/bin/env bash
# Halcyon Studio launcher: builds the engine if needed, starts the training
# dashboard and opens it in the browser.
#
#   ./studio.sh                 # dashboard on http://localhost:8080, data in ./runs
#   ./studio.sh --port 9000     # another port
#   ./studio.sh --dir /big/disk/halcyon-runs
#   ./studio.sh --host 0.0.0.0  # let other computers on your network open it (no password!)
#
# Works on Linux, macOS and Windows (inside WSL; double-click studio.cmd).
set -euo pipefail
cd "$(dirname "$0")"

PORT=8080
HOST=127.0.0.1
for ((i = 1; i <= $#; i++)); do
  case "${!i}" in
    --port) j=$((i + 1)); PORT="${!j}" ;;
    --host) j=$((i + 1)); HOST="${!j}" ;;
  esac
done

need() {
  if ! command -v "$1" >/dev/null 2>&1; then
    echo "Halcyon Studio needs '$1', which is not installed."
    echo "  Ubuntu/Debian/WSL: sudo apt install build-essential cmake libcurl4-openssl-dev pkg-config"
    echo "  macOS:             xcode-select --install && brew install cmake"
    exit 1
  fi
}

if [ ! -x build/engine ] || [ -n "$(find src CMakeLists.txt nets -newer build/engine -print -quit 2>/dev/null)" ]; then
  need cmake
  echo "==> Building the engine (first time takes a few minutes)..."
  if [ ! -f build/CMakeCache.txt ]; then
    cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DENGINE_WITH_LICHESS=ON >/dev/null
  fi
  JOBS=$( (command -v nproc >/dev/null && nproc) || sysctl -n hw.ncpu 2>/dev/null || echo 4)
  cmake --build build -j "$JOBS" | grep -E "error|warning: [^u]" || true
  [ -x build/engine ] || { echo "Build failed; run: cmake --build build"; exit 1; }
fi

SHOWN_HOST=$HOST
[ "$HOST" = "0.0.0.0" ] && SHOWN_HOST=localhost
URL="http://$SHOWN_HOST:$PORT"

open_browser() {
  sleep 1.5
  if grep -qi microsoft /proc/version 2>/dev/null; then
    (command -v wslview >/dev/null && wslview "$URL") || cmd.exe /c start "" "$URL" >/dev/null 2>&1 || true
  elif command -v open >/dev/null 2>&1 && [ "$(uname)" = "Darwin" ]; then
    open "$URL"
  elif command -v xdg-open >/dev/null 2>&1; then
    xdg-open "$URL" >/dev/null 2>&1 || true
  fi
}
open_browser &

echo "==> Opening $URL  (keep this window open while training; Ctrl+C to quit)"
exec ./build/engine studio "$@"
