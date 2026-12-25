package main

import (
	"context"
	"flag"
	"fmt"
	"os"
	"os/exec"
	"os/signal"
	"path/filepath"
	"strings"
	"syscall"
	"time"

	"lowmic/internal/audio"
	"lowmic/internal/netio"
	"lowmic/internal/web"
)

func main() {
	backend := flag.String("backend", "auto", "Linux audio backend: auto, pipewire, pulse, mock")
	nodeName := flag.String("node-name", "lowmic_virtual_mic", "PipeWire/PulseAudio internal node name")
	nodeDesc := flag.String("name", "LowMic Virtual Microphone", "Microphone display name in apps (Discord, OBS, etc.)")
	sampleRate := flag.Uint("rate", 48000, "Virtual microphone sample rate (Hz)")
	quantum := flag.Uint("quantum", 256, "PipeWire audio quantum in samples (128=2.7ms, 256=5.3ms)")
	targetMs := flag.Uint("latency", 20, "Initial jitter buffer target in ms (10=turbo, 20=balanced, 40=stable)")

	udpPort := flag.Int("udp-port", 8444, "UDP audio port for Android Wi-Fi mode")
	tcpPort := flag.Int("tcp-port", 8445, "TCP audio port for Android USB wired mode (adb reverse)")
	discPort := flag.Int("discover-port", 8446, "UDP LAN auto-discovery port")
	webPort := flag.Int("web-port", 8443, "HTTPS port for browser fallback and APK download")
	noWeb := flag.Bool("no-web", false, "Disable embedded HTTPS web client / APK download server")
	noQR := flag.Bool("no-qr", false, "Do not print QR code in terminal")
	apkPath := flag.String("apk", "", "Path to lowmic-android.apk to serve at /lowmic.apk (auto-detected if empty)")

	flag.Parse()

	resolvedAPK := *apkPath
	if resolvedAPK == "" {
		resolvedAPK = detectAPKPath()
	}

	eng, err := audio.NewEngine(audio.Config{
		Backend:    *backend,
		NodeName:   *nodeName,
		NodeDesc:   *nodeDesc,
		SampleRate: uint32(*sampleRate),
		Quantum:    uint32(*quantum),
		TargetMs:   uint32(*targetMs),
	})
	if err != nil {
		fmt.Fprintf(os.Stderr, "Error: %v\n", err)
		os.Exit(1)
	}
	defer eng.Close()

	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer stop()

	recv := netio.NewReceiver(eng, *udpPort, *tcpPort, *discPort, *webPort)

	lanIP := netio.PreferredLANIP()
	printBanner(eng, lanIP, *udpPort, *tcpPort, *webPort, *noWeb, *noQR, resolvedAPK)

	errCh := make(chan error, 2)
	go func() {
		errCh <- recv.Start(ctx)
	}()

	if !*noWeb {
		go func() {
			if err := recv.ServeWeb(ctx, web.StaticFS(), *webPort, resolvedAPK); err != nil {
				errCh <- err
			}
		}()
	}

	// Live terminal VU meter + latency telemetry
	go runStatusLoop(ctx, eng, recv)

	select {
	case <-ctx.Done():
		fmt.Printf("\nShutting down LowMic virtual microphone...\n")
	case err := <-errCh:
		if err != nil {
			fmt.Fprintf(os.Stderr, "\nServer error: %v\n", err)
			os.Exit(1)
		}
	}
}

func detectAPKPath() string {
	candidates := []string{
		"dist/lowmic-android.apk",
		"android/app/build/outputs/apk/debug/app-debug.apk",
	}
	if exe, err := os.Executable(); err == nil {
		dir := filepath.Dir(exe)
		candidates = append(candidates,
			filepath.Join(dir, "dist/lowmic-android.apk"),
			filepath.Join(dir, "lowmic-android.apk"),
		)
	}
	for _, p := range candidates {
		if st, err := os.Stat(p); err == nil && !st.IsDir() {
			return p
		}
	}
	return ""
}

func printBanner(eng *audio.Engine, lanIP string, udpPort, tcpPort, webPort int, noWeb, noQR bool, apkPath string) {
	fmt.Println("============================================================")
	fmt.Println("  LowMic — Ultra-Low-Latency Linux Virtual Microphone")
	fmt.Println("============================================================")
	fmt.Printf("  Audio Driver  : %s\n", eng.BackendName())
	fmt.Printf("  Virtual Mic   : LowMic Virtual Microphone (%d Hz, quantum %d)\n", eng.SampleRate(), eng.Quantum())
	fmt.Printf("  Android Wi-Fi : %s (UDP :%d, auto-discovery ON)\n", lanIP, udpPort)
	fmt.Printf("  Android USB   : adb reverse tcp:%d tcp:%d\n", tcpPort, tcpPort)
	if !noWeb {
		webURL := fmt.Sprintf("https://%s:%d", lanIP, webPort)
		fmt.Printf("  Web / APK URL : %s\n", webURL)
		if apkPath != "" {
			fmt.Printf("  Direct APK    : %s/lowmic.apk\n", webURL)
		}
		if !noQR {
			qrURL := webURL
			if apkPath != "" {
				qrURL = webURL + "/lowmic.apk"
				fmt.Println("\n  Scan QR on Android to download the APK directly:")
			} else {
				fmt.Println("\n  Scan QR on phone to open Web fallback client:")
			}
			printQR(qrURL)
		}
	}
	fmt.Println("------------------------------------------------------------")
	fmt.Println("  Select 'LowMic Virtual Microphone' as your input in Discord,")
	fmt.Println("  OBS, Zoom, Chrome, or System Sound Settings. Press Ctrl+C to quit.")
	fmt.Println("------------------------------------------------------------")
}

func printQR(text string) {
	if _, err := exec.LookPath("qrencode"); err != nil {
		return
	}
	out, err := exec.Command("qrencode", "-t", "ANSIUTF8", "-m", "1", text).Output()
	if err != nil {
		return
	}
	for _, line := range strings.Split(strings.TrimRight(string(out), "\n"), "\n") {
		fmt.Println("  " + line)
	}
}

func runStatusLoop(ctx context.Context, eng *audio.Engine, recv *netio.Receiver) {
	ticker := time.NewTicker(120 * time.Millisecond)
	defer ticker.Stop()

	for {
		select {
		case <-ctx.Done():
			return
		case <-ticker.C:
			st := eng.Ring.Stats()
			cl := recv.ClientSnapshot()

			state := "WAIT"
			src := "No phone connected"
			if cl.Connected {
				state = "LIVE"
				src = fmt.Sprintf("%s (%s)", cl.Transport, cl.RemoteAddr)
			}
			rec := "standby"
			if st.OutputActive {
				rec = "REC"
			}

			bar := renderMeter(st.Peak, 18)
			fmt.Printf("\r\033[K  [%s|%s] %s | buf: %4.1fms | drops:%d/%d | %s",
				state, rec, bar, st.BufferMs, st.Overflows, st.Underruns, src)
		}
	}
}

func renderMeter(peak float32, width int) string {
	if peak < 0 {
		peak = 0
	}
	if peak > 1 {
		peak = 1
	}
	filled := int(peak * float32(width))
	if filled > width {
		filled = width
	}
	return "[" + strings.Repeat("#", filled) + strings.Repeat("-", width-filled) + "]"
}
