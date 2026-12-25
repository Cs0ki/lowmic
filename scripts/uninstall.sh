#!/usr/bin/env bash
set -euo pipefail

rm -rf "$HOME/.local/share/lowmic"
rm -f "$HOME/.local/bin/lowmic" "$HOME/.local/bin/lowmic-gui"
rm -f "$HOME/.local/share/applications/lowmic.desktop"
rm -f "$HOME/.local/share/icons/hicolor/scalable/apps/lowmic.svg"

if command -v update-desktop-database >/dev/null 2>&1; then
    update-desktop-database "$HOME/.local/share/applications" 2>/dev/null || true
fi
if command -v kbuildsycoca6 >/dev/null 2>&1; then
    kbuildsycoca6 >/dev/null 2>&1 || true
fi

echo "Uninstalled LowMic from ~/.local."
