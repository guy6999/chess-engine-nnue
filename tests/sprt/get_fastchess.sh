#!/usr/bin/env bash
# Fetch and build fastchess (https://github.com/Disservin/fastchess) into tests/sprt/fastchess.
set -euo pipefail
DIR=$(cd "$(dirname "$0")" && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
git clone --depth 1 https://github.com/Disservin/fastchess.git "$TMP/fastchess"
make -C "$TMP/fastchess" -j"$(nproc 2>/dev/null || sysctl -n hw.ncpu)"
cp "$TMP/fastchess/fastchess" "$DIR/fastchess"
echo "installed $DIR/fastchess"
