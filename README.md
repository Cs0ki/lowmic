# LowMic — Ultra-Low-Latency WO Mic Alternative for Linux + Android

Use your Android phone as a **real-time, ultra-low-latency Linux microphone** over **Wi-Fi (UDP)** or **USB (Wired ADB)** — with a native **PipeWire** virtual microphone, a **Dear ImGui** desktop GUI, **DECtalk TTS**, and **YouTube video/audio playback via `mpv`** routed straight through your virtual mic.

## Features
- **Native PipeWire `Audio/Source`** (plus PulseAudio fallback): Registers directly as `"LowMic Virtual Microphone"` in Discord, OBS, Zoom, Chrome, and System Sound Settings (`256/48000` = `5.3ms` quantum, configurable down to `128` = `2.7ms`).
- **Lock-free C Audio Ring Buffer + Adaptive Clock-Drift Resampler**: Zero latency drift over hours, automatic 44.1/48 kHz resampling, smooth underrun fade-out, burst trimming, soft-clipping gain, and noise gate.
- **Dear ImGui Desktop GUI (`lowmic-gui`)**:
  - Live connection status, peak VU meter, scrolling waveform, buffer latency, latency presets (`Turbo 10ms` / `Balanced 20ms` / `Stable 40ms`), Gain, Noise Gate, and Mute.
  - **DECtalk TTS** (`github.com/dectalk/dectalk`): All 9 classic voices (*Paul, Betty, Harry, Frank, Dennis, Kit, Ursula, Rita, Wendy*), `[:phone on]` singing commands, Speed/Pitch/Volume, and direct injection into your virtual mic + local speaker monitor.
  - **YouTube / Media Player (`mpv` + `yt-dlp`)**: Paste any YouTube URL or search query, toggle optional `mpv` video window, and stream audio straight into your virtual mic and/or speakers with Pause/Resume, Seek, Volume, and live progress.
- **Native Android App (`android/`, v1.1.0)**:
  - `AudioRecord` on `THREAD_PRIORITY_URGENT_AUDIO` streaming 256-sample (`5.33ms`) frames over **Wi-Fi UDP** (with DSCP EF VoIP QoS + `WIFI_MODE_FULL_LOW_LATENCY`) or **USB Wired (`adb reverse`)**.
  - **1-Tap LAN Auto-Discovery** (UDP `:8446`) — finds your Linux PC automatically.
  - **Background & Screen-Off Ready**: Persistent silent foreground notification visible on lock screen (with Mute/Stop actions), `PARTIAL_WAKE_LOCK`, `AudioFocusRequest`, and 1-tap Unrestricted Battery permission card.

---

## Quick Start

### 1. Fetch Dependencies & Build Linux Desktop GUI + CLI
Requires: `gcc`, `g++`, `go`, `libpipewire` (`pipewire`), `sdl2`, `mesa`/`libgl`, `mpv`, `autoconf`, `automake`.
```bash
make deps     # Fetches Dear ImGui, builds DECtalk, and downloads standalone yt-dlp
make gui      # Builds ./lowmic-gui (Dear ImGui + PipeWire + DECtalk + mpv)
make build    # Builds ./lowmic (headless CLI + HTTPS web fallback)
```

Launch the desktop GUI:
```bash
./lowmic-gui
```
*(Or headless CLI: `./lowmic`)*

### 2. Build & Install the Android App (`.apk`)
Requires JDK 17+ (`scripts/build-apk.sh` automatically fetches lightweight Android SDK command-line tools — no Android Studio required):
```bash
make apk
```
Outputs `dist/lowmic-android.apk` (~42 KB).
- **Install over Wi-Fi**: Run `python3 scripts/serve-apk.py` and open the printed `http://<LAN-IP>:8088/` URL on your Android phone.
- **Install over USB**: `adb install -r dist/lowmic-android.apk`

### 3. Connect Your Phone
- **Wi-Fi (UDP, ~10–20ms)**: Open **LowMic** on Android -> tap **Allow** on the battery card for screen-off reliability -> tap **Scan LAN** -> **START MIC**.
- **USB Wired (<8ms)**: Enable USB Debugging, run `./scripts/usb-connect.sh` on Linux, choose **USB (Wired)** in the app -> **START MIC**.

---

## Firewall Note
If your Android phone cannot see your PC over Wi-Fi, allow UDP `8444` & `8446` (and TCP `8088` if using the APK download server):
```bash
# UFW:
sudo ufw allow 8444/udp && sudo ufw allow 8446/udp && sudo ufw allow 8088/tcp
# firewalld:
sudo firewall-cmd --add-port=8444/udp --add-port=8446/udp --add-port=8088/tcp
```
