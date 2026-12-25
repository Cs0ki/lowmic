package netio

import (
	"context"
	"crypto/tls"
	"encoding/json"
	"fmt"
	"io/fs"
	"net"
	"net/http"
	"os"
	"path/filepath"
	"time"
)

type wsControlMsg struct {
	Type       string   `json:"type"`
	SampleRate uint32   `json:"sampleRate,omitempty"`
	Preset     string   `json:"preset,omitempty"`
	Gain       *float32 `json:"gain,omitempty"`
	GateDB     *float32 `json:"gateDb,omitempty"`
	Muted      *bool    `json:"muted,omitempty"`
	T          int64    `json:"t,omitempty"`
}

type wsPongMsg struct {
	Type      string  `json:"type"`
	T         int64   `json:"t"`
	BufMs     float32 `json:"bufMs"`
	Drops     uint64  `json:"drops"`
	Underruns uint64  `json:"underruns"`
	PWActive  bool    `json:"pwActive"`
}

// noDelayListener wraps a TCP listener to set TCP_NODELAY on every accepted connection.
type noDelayListener struct {
	*net.TCPListener
}

func (l *noDelayListener) Accept() (net.Conn, error) {
	tc, err := l.AcceptTCP()
	if err != nil {
		return nil, err
	}
	_ = tc.SetNoDelay(true)
	_ = tc.SetKeepAlive(true)
	_ = tc.SetKeepAlivePeriod(15 * time.Second)
	return tc, nil
}

// ServeWeb runs the embedded HTTPS web client (plus optional /lowmic.apk download) until ctx is cancelled.
func (r *Receiver) ServeWeb(ctx context.Context, staticFS fs.FS, httpsPort int, apkPath string) error {
	mux := http.NewServeMux()
	mux.HandleFunc("/ws", r.handleWS)
	mux.HandleFunc("/api/info", func(w http.ResponseWriter, req *http.Request) {
		hostname, _ := os.Hostname()
		w.Header().Set("Content-Type", "application/json")
		hasAPK := false
		if apkPath != "" {
			if st, err := os.Stat(apkPath); err == nil && !st.IsDir() {
				hasAPK = true
			}
		}
		_ = json.NewEncoder(w).Encode(map[string]any{
			"host":       hostname,
			"udpPort":    r.udpPort,
			"tcpPort":    r.tcpPort,
			"sampleRate": r.engine.SampleRate(),
			"hasApk":     hasAPK,
		})
	})

	if apkPath != "" {
		mux.HandleFunc("/lowmic.apk", func(w http.ResponseWriter, req *http.Request) {
			if _, err := os.Stat(apkPath); err != nil {
				http.NotFound(w, req)
				return
			}
			w.Header().Set("Content-Type", "application/vnd.android.package-archive")
			w.Header().Set("Content-Disposition", fmt.Sprintf(`attachment; filename="%s"`, filepath.Base(apkPath)))
			http.ServeFile(w, req, apkPath)
		})
	}

	mux.Handle("/", http.FileServer(http.FS(staticFS)))

	cert, err := LoadOrCreateSelfSignedCert("", LocalIPs())
	if err != nil {
		return fmt.Errorf("generate TLS cert: %w", err)
	}

	rawLn, err := net.ListenTCP("tcp", &net.TCPAddr{IP: net.IPv4zero, Port: httpsPort})
	if err != nil {
		return fmt.Errorf("listen HTTPS :%d failed: %w", httpsPort, err)
	}

	tlsCfg := &tls.Config{
		Certificates: []tls.Certificate{cert},
		MinVersion:   tls.VersionTLS12,
	}
	tlsLn := tls.NewListener(&noDelayListener{rawLn}, tlsCfg)

	srv := &http.Server{
		Handler:           mux,
		ReadHeaderTimeout: 10 * time.Second,
	}

	go func() {
		<-ctx.Done()
		shutCtx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
		defer cancel()
		_ = srv.Shutdown(shutCtx)
	}()

	err = srv.Serve(tlsLn)
	if err == http.ErrServerClosed {
		return nil
	}
	return err
}

func (r *Receiver) handleWS(w http.ResponseWriter, req *http.Request) {
	ws, err := UpgradeWebSocket(w, req)
	if err != nil {
		http.Error(w, err.Error(), http.StatusBadRequest)
		return
	}
	defer ws.Close()

	addr := req.RemoteAddr
	defer r.markDisconnected(addr)

	readBuf := make([]byte, 16384)
	var currentRate uint32 = 48000

	for {
		op, payload, err := ws.ReadMessage(readBuf)
		if err != nil {
			return
		}

		switch op {
		case 0x2: // Binary PCM16 frame: [4-byte seq LE][PCM16 LE]
			if len(payload) <= 4 {
				continue
			}
			r.engine.Ring.PushPCM16Bytes(payload[4:])
			pkts := r.wsPackets.Add(1)
			r.markActive("WebSocket", addr, currentRate, pkts)

		case 0x1: // JSON control
			var msg wsControlMsg
			if err := json.Unmarshal(payload, &msg); err != nil {
				continue
			}
			switch msg.Type {
			case "hello":
				if msg.SampleRate >= 8000 && msg.SampleRate <= 192000 {
					currentRate = msg.SampleRate
					r.engine.Ring.SetInputRate(currentRate)
				}
				r.engine.ApplyConfig(msg.Preset, msg.Gain, msg.GateDB, msg.Muted)
			case "config":
				r.engine.ApplyConfig(msg.Preset, msg.Gain, msg.GateDB, msg.Muted)
			case "ping":
				st := r.engine.Ring.Stats()
				resp, _ := json.Marshal(wsPongMsg{
					Type:      "pong",
					T:         msg.T,
					BufMs:     st.BufferMs,
					Drops:     st.Overflows,
					Underruns: st.Underruns,
					PWActive:  st.OutputActive,
				})
				_ = ws.WriteText(resp)
			}
		}
	}
}
