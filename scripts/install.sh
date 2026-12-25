#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
APP_DIR="$HOME/.local/share/lowmic"
BIN_DIR="$HOME/.local/bin"
ICON_DIR="$HOME/.local/share/icons/hicolor/scalable/apps"
DESKTOP_DIR="$HOME/.local/share/applications"

mkdir -p "$APP_DIR" "$BIN_DIR" "$ICON_DIR" "$DESKTOP_DIR"

echo "Installing LowMic bundle into $APP_DIR..."

if [[ -x "$ROOT_DIR/lowmic" ]]; then
    cp -f "$ROOT_DIR/lowmic" "$APP_DIR/lowmic"
    chmod +x "$APP_DIR/lowmic"
    ln -sf "$APP_DIR/lowmic" "$BIN_DIR/lowmic"
fi

if [[ -x "$ROOT_DIR/lowmic-gui" ]]; then
    cp -f "$ROOT_DIR/lowmic-gui" "$APP_DIR/lowmic-gui"
    chmod +x "$APP_DIR/lowmic-gui"
    ln -sf "$APP_DIR/lowmic-gui" "$BIN_DIR/lowmic-gui"
fi

# Bundle bundled yt-dlp + deno so YouTube playback works from any working directory
if [[ -d "$ROOT_DIR/bin" ]]; then
    mkdir -p "$APP_DIR/bin"
    cp -af "$ROOT_DIR/bin/." "$APP_DIR/bin/"
fi

# Bundle DECtalk TTS runtime (say + lib + dic + DECtalk.conf)
if [[ -d "$ROOT_DIR/gui/third_party/dectalk/dist" ]]; then
    rm -rf "$APP_DIR/dectalk"
    mkdir -p "$APP_DIR/dectalk"
    cp -af "$ROOT_DIR/gui/third_party/dectalk/dist/say" "$APP_DIR/dectalk/"
    cp -af "$ROOT_DIR/gui/third_party/dectalk/dist/DECtalk.conf" "$APP_DIR/dectalk/"
    cp -af "$ROOT_DIR/gui/third_party/dectalk/dist/lib" "$APP_DIR/dectalk/"
    cp -af "$ROOT_DIR/gui/third_party/dectalk/dist/dic" "$APP_DIR/dectalk/"
fi

# Bundle Android APK if built
if [[ -f "$ROOT_DIR/dist/lowmic-android.apk" ]]; then
    mkdir -p "$APP_DIR/dist"
    cp -f "$ROOT_DIR/dist/lowmic-android.apk" "$APP_DIR/dist/lowmic-android.apk"
fi

# Install app icon
cp -f "$ROOT_DIR/assets/lowmic.svg" "$ICON_DIR/lowmic.svg"

# Install XDG Start Menu / Desktop Entry
cat > "$DESKTOP_DIR/lowmic.desktop" <<EOF
[Desktop Entry]
Type=Application
Version=1.0
Name=LowMic
GenericName=Virtual Microphone & TTS
Comment=Low-latency Android virtual microphone for Linux with DECtalk TTS and YouTube (mpv)
Exec=$APP_DIR/lowmic-gui
Icon=lowmic
Terminal=false
Categories=AudioVideo;Audio;Utility;
Keywords=microphone;mic;womic;android;pipewire;tts;dectalk;youtube;mpv;
StartupNotify=true
StartupWMClass=lowmic-gui
EOF
chmod 644 "$DESKTOP_DIR/lowmic.desktop"

if command -v update-desktop-database >/dev/null 2>&1; then
    update-desktop-database "$DESKTOP_DIR" 2>/dev/null || true
fi
if command -v gtk-update-icon-cache >/dev/null 2>&1; then
    gtk-update-icon-cache -f -t "$HOME/.local/share/icons/hicolor" 2>/dev/null || true
fi
if command -v kbuildsycoca6 >/dev/null 2>&1; then
    kbuildsycoca6 >/dev/null 2>&1 || true
elif command -v kbuildsycoca5 >/dev/null 2>&1; then
    kbuildsycoca5 >/dev/null 2>&1 || true
fi

echo ""
echo "Installed LowMic desktop app!"
echo "  App bundle : $APP_DIR"
echo "  Start Menu : $DESKTOP_DIR/lowmic.desktop"
echo "  Icon       : $ICON_DIR/lowmic.svg"
echo "  CLI links  : $BIN_DIR/lowmic-gui, $BIN_DIR/lowmic"
