#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
BIN_DIR="$HOME/.local/bin"

mkdir -p "$BIN_DIR"
cp "$ROOT_DIR/lowmic" "$BIN_DIR/lowmic"
chmod +x "$BIN_DIR/lowmic"
echo "Installed lowmic -> $BIN_DIR/lowmic"

if [[ -x "$ROOT_DIR/lowmic-gui" ]]; then
    cp "$ROOT_DIR/lowmic-gui" "$BIN_DIR/lowmic-gui"
    chmod +x "$BIN_DIR/lowmic-gui"
    echo "Installed lowmic-gui -> $BIN_DIR/lowmic-gui"
fi
echo "Make sure $BIN_DIR is in your PATH."
