#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
SDK_DIR="${ANDROID_HOME:-$ROOT_DIR/.android-sdk}"
export JAVA_HOME="/usr/lib/jvm/java-17-openjdk"
export PATH="$JAVA_HOME/bin:$PATH"

mkdir -p "$SDK_DIR/cmdline-tools" "$SDK_DIR/tmp"
CMDLINE_ZIP="$SDK_DIR/tmp/cmdline-tools.zip"

if [[ ! -x "$SDK_DIR/cmdline-tools/latest/bin/sdkmanager" ]]; then
    echo "Downloading Android command-line tools..."
    curl -fL "https://dl.google.com/android/repository/commandlinetools-linux-11076708_latest.zip" -o "$CMDLINE_ZIP"
    rm -rf "$SDK_DIR/cmdline-tools/latest" "$SDK_DIR/tmp/unpack"
    mkdir -p "$SDK_DIR/tmp/unpack"
    python3 -m zipfile -e "$CMDLINE_ZIP" "$SDK_DIR/tmp/unpack"
    chmod +x "$SDK_DIR/tmp/unpack/cmdline-tools/bin/"*
    mv "$SDK_DIR/tmp/unpack/cmdline-tools" "$SDK_DIR/cmdline-tools/latest"
    rm -rf "$SDK_DIR/tmp"
fi

SDKMGR="$SDK_DIR/cmdline-tools/latest/bin/sdkmanager"
yes | "$SDKMGR" --sdk_root="$SDK_DIR" --licenses >/dev/null 2>&1 || true
"$SDKMGR" --sdk_root="$SDK_DIR" "platforms;android-35" "build-tools;35.0.0"
chmod +x "$SDK_DIR/build-tools/35.0.0/"* 2>/dev/null || true
echo "Android SDK ready at $SDK_DIR"
