package netio

import (
	"context"
	"encoding/binary"
	"encoding/json"
	"fmt"
	"io"
	"net"
	"os"
	"sync"
	"sync/atomic"
	"time"

	"lowmic/internal/audio"
)

// ClientState tracks the currently connected phone / sender for the live status UI.
type ClientState struct {
	Connected  bool
	Transport  string // "Wi-Fi UDP", "USB TCP", "WebSocket"
	RemoteAddr string
	SampleRate uint32
	Packets    uint64
	LastSeen   time.Time
}

// Receiver manages the UDP audio listener, USB raw TCP listener, and LAN discovery responder.
type Receiver struct {
	engine       *audio.Engine
	udpPort      int
	tcpPort      int
	discoverPort int
	webPort      int

	mu            sync.Mutex
	client        ClientState
	lastUDPSeq    uint32
	hasUDPSeq     bool
	udpPackets    atomic.Uint64
	tcpPackets    atomic.Uint64
	wsPackets     atomic.Uint64
}

// NewReceiver creates a multi-transport low-latency audio receiver.
func NewReceiver(engine *audio.Engine, udpPort, tcpPort, discoverPort, webPort int) *Receiver {
	return &Receiver{
		engine:       engine,
		udpPort:      udpPort,
		tcpPort:      tcpPort,
		discoverPort: discoverPort,
		webPort:      webPort,
	}
}

// ClientSnapshot returns the current active client state.
func (r *Receiver) ClientSnapshot() ClientState {
	r.mu.Lock()
	defer r.mu.Unlock()
	st := r.client
	if st.Connected && time.Since(st.LastSeen) > 3*time.Second {
		st.Connected = false
	}
	return st
}

func (r *Receiver) markActive(transport, addr string, sampleRate uint32, packets uint64) {
	r.mu.Lock()
	r.client.Connected = true
	r.client.Transport = transport
	r.client.RemoteAddr = addr
	if sampleRate > 0 {
		r.client.SampleRate = sampleRate
	}
	r.client.Packets = packets
	r.client.LastSeen = time.Now()
	r.mu.Unlock()
}

func (r *Receiver) markDisconnected(addr string) {
	r.mu.Lock()
	if r.client.RemoteAddr == addr {
		r.client.Connected = false
		r.hasUDPSeq = false
	}
	r.mu.Unlock()
	r.engine.Ring.Reset()
}

// Start launches UDP audio, USB TCP audio, and LAN UDP discovery listeners until ctx is cancelled.
func (r *Receiver) Start(ctx context.Context) error {
	var wg sync.WaitGroup
	errCh := make(chan error, 3)

	// 1. UDP Audio Receiver
	udpConn, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4zero, Port: r.udpPort})
	if err != nil {
		return fmt.Errorf("listen UDP :%d failed: %w", r.udpPort, err)
	}
	_ = udpConn.SetReadBuffer(256 * 1024)

	// 2. USB / Wired Raw TCP Receiver (for adb reverse tcp:8445 tcp:8445)
	tcpLn, err := net.ListenTCP("tcp", &net.TCPAddr{IP: net.IPv4zero, Port: r.tcpPort})
	if err != nil {
		_ = udpConn.Close()
		return fmt.Errorf("listen TCP :%d failed: %w", r.tcpPort, err)
	}

	// 3. LAN Auto-Discovery Responder (optional — warn but don't fail if port busy)
	discConn, discErr := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4zero, Port: r.discoverPort})

	go func() {
		<-ctx.Done()
		_ = udpConn.Close()
		_ = tcpLn.Close()
		if discConn != nil {
			_ = discConn.Close()
		}
	}()

	wg.Add(1)
	go func() {
		defer wg.Done()
		r.serveUDP(ctx, udpConn)
	}()

	wg.Add(1)
	go func() {
		defer wg.Done()
		r.serveTCP(ctx, tcpLn)
	}()

	if discErr == nil && discConn != nil {
		wg.Add(1)
		go func() {
			defer wg.Done()
			r.serveDiscovery(ctx, discConn)
		}()
	}

	select {
	case err := <-errCh:
		return err
	case <-ctx.Done():
		wg.Wait()
		return nil
	}
}

func (r *Receiver) serveUDP(ctx context.Context, conn *net.UDPConn) {
	buf := make([]byte, 8192)
	var currentRate uint32

	for {
		n, addr, err := conn.ReadFromUDP(buf)
		if err != nil {
			if ctx.Err() != nil {
				return
			}
			continue
		}
		hdr, payload, err := ParsePacket(buf[:n])
		if err != nil {
			continue
		}

		switch hdr.Type {
		case TypeAudioPCM16:
			// Discard clearly stale out-of-order UDP packets (handles wraparound safely via int32 diff)
			r.mu.Lock()
			if r.hasUDPSeq && r.client.RemoteAddr == addr.String() {
				diff := int32(hdr.Seq - r.lastUDPSeq)
				if diff <= 0 && diff > -1000 {
					r.mu.Unlock()
					continue
				}
			}
			r.lastUDPSeq = hdr.Seq
			r.hasUDPSeq = true
			r.mu.Unlock()

			if hdr.SampleRate >= 8000 && hdr.SampleRate <= 192000 && hdr.SampleRate != currentRate {
				currentRate = hdr.SampleRate
				r.engine.Ring.SetInputRate(currentRate)
			}
			r.engine.Ring.PushPCM16Bytes(payload)
			pkts := r.udpPackets.Add(1)
			r.markActive("Wi-Fi UDP", addr.String(), currentRate, pkts)

		case TypePing:
			if len(payload) >= 8 {
				ts := binary.LittleEndian.Uint64(payload[:8])
				st := r.engine.Ring.Stats()
				pong := BuildPong(ts, st.BufferMs, uint32(st.Overflows+st.Underruns), st.OutputActive)
				_, _ = conn.WriteToUDP(pong, addr)
			}

		case TypeConfig:
			if cfg, err := ParseConfig(payload); err == nil {
				if cfg.SampleRate >= 8000 && cfg.SampleRate <= 192000 {
					currentRate = cfg.SampleRate
					r.engine.Ring.SetInputRate(currentRate)
				}
				r.engine.ApplyConfig(cfg.Preset, cfg.Gain, cfg.GateDB, cfg.Muted)
			}

		case TypeBye:
			r.markDisconnected(addr.String())
		}
	}
}

func (r *Receiver) serveTCP(ctx context.Context, ln *net.TCPListener) {
	for {
		conn, err := ln.AcceptTCP()
		if err != nil {
			if ctx.Err() != nil {
				return
			}
			continue
		}
		_ = conn.SetNoDelay(true)
		_ = conn.SetReadBuffer(16384)
		_ = conn.SetWriteBuffer(16384)
		go r.handleTCPClient(ctx, conn)
	}
}

func (r *Receiver) handleTCPClient(ctx context.Context, conn *net.TCPConn) {
	defer conn.Close()
	addr := conn.RemoteAddr().String()
	defer r.markDisconnected(addr)

	go func() {
		<-ctx.Done()
		_ = conn.Close()
	}()

	lenBuf := make([]byte, 2)
	pktBuf := make([]byte, 16384)
	var currentRate uint32
	var writeMu sync.Mutex

	for {
		if _, err := io.ReadFull(conn, lenBuf); err != nil {
			return
		}
		pktLen := int(binary.LittleEndian.Uint16(lenBuf))
		if pktLen < HeaderSize || pktLen > len(pktBuf) {
			return
		}
		if _, err := io.ReadFull(conn, pktBuf[:pktLen]); err != nil {
			return
		}

		hdr, payload, err := ParsePacket(pktBuf[:pktLen])
		if err != nil {
			continue
		}

		switch hdr.Type {
		case TypeAudioPCM16:
			if hdr.SampleRate >= 8000 && hdr.SampleRate <= 192000 && hdr.SampleRate != currentRate {
				currentRate = hdr.SampleRate
				r.engine.Ring.SetInputRate(currentRate)
			}
			r.engine.Ring.PushPCM16Bytes(payload)
			pkts := r.tcpPackets.Add(1)
			r.markActive("USB TCP", addr, currentRate, pkts)

		case TypePing:
			if len(payload) >= 8 {
				ts := binary.LittleEndian.Uint64(payload[:8])
				st := r.engine.Ring.Stats()
				pong := BuildPong(ts, st.BufferMs, uint32(st.Overflows+st.Underruns), st.OutputActive)
				frame := make([]byte, 2+len(pong))
				binary.LittleEndian.PutUint16(frame[:2], uint16(len(pong)))
				copy(frame[2:], pong)
				writeMu.Lock()
				_, _ = conn.Write(frame)
				writeMu.Unlock()
			}

		case TypeConfig:
			if cfg, err := ParseConfig(payload); err == nil {
				if cfg.SampleRate >= 8000 && cfg.SampleRate <= 192000 {
					currentRate = cfg.SampleRate
					r.engine.Ring.SetInputRate(currentRate)
				}
				r.engine.ApplyConfig(cfg.Preset, cfg.Gain, cfg.GateDB, cfg.Muted)
			}

		case TypeBye:
			return
		}
	}
}

func (r *Receiver) serveDiscovery(ctx context.Context, conn *net.UDPConn) {
	hostname, _ := os.Hostname()
	if hostname == "" {
		hostname = "Linux PC"
	}
	resp := DiscoverResponse{
		App:        "lowmic",
		Version:    1,
		Host:       hostname,
		UDPPort:    r.udpPort,
		TCPPort:    r.tcpPort,
		WebPort:    r.webPort,
		SampleRate: r.engine.SampleRate(),
	}
	respBytes, _ := json.Marshal(resp)

	buf := make([]byte, 512)
	for {
		n, addr, err := conn.ReadFromUDP(buf)
		if err != nil {
			if ctx.Err() != nil {
				return
			}
			continue
		}
		if string(buf[:n]) == DiscoverMagic {
			_, _ = conn.WriteToUDP(respBytes, addr)
		}
	}
}

// LocalIPs returns non-loopback IPv4 LAN addresses on this machine.
func LocalIPs() []string {
	var ips []string
	ifaces, err := net.Interfaces()
	if err != nil {
		return ips
	}
	for _, iface := range ifaces {
		if iface.Flags&net.FlagUp == 0 || iface.Flags&net.FlagLoopback != 0 {
			continue
		}
		addrs, err := iface.Addrs()
		if err != nil {
			continue
		}
		for _, a := range addrs {
			if ipnet, ok := a.(*net.IPNet); ok && ipnet.IP.To4() != nil {
				ips = append(ips, ipnet.IP.String())
			}
		}
	}
	return ips
}

// PreferredLANIP picks the most likely primary LAN IPv4 address.
func PreferredLANIP() string {
	// Ask the kernel routing table which local IP reaches the default gateway (no packets sent)
	conn, err := net.Dial("udp4", "1.1.1.1:80")
	if err == nil {
		defer conn.Close()
		if addr, ok := conn.LocalAddr().(*net.UDPAddr); ok && addr.IP != nil {
			return addr.IP.String()
		}
	}
	ips := LocalIPs()
	if len(ips) > 0 {
		return ips[0]
	}
	return "127.0.0.1"
}
