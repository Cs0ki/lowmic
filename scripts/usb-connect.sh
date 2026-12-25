#!/usr/bin/env bash
set -euo pipefail

TCP_PORT="${1:-8445}"

if ! command -v adb >/dev/null 2>&1; then
    echo "Error: 'adb' (android-tools) is not installed."
    echo "Install it on Arch Linux with: sudo pacman -S android-tools"
    exit 1
fi

echo "Checking for connected Android device..."
adb devices

echo "Setting up USB reverse tunnel (Android localhost:${TCP_PORT} -> Linux :${TCP_PORT})..."
adb reverse "tcp:${TCP_PORT}" "tcp:${TCP_PORT}"

echo "Done! In the LowMic Android app, select 'USB (Wired)' and tap START MIC."
