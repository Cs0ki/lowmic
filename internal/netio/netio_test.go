package netio

import (
	"context"
	"encoding/binary"
	"encoding/json"
	"math"
	"net"
	"testing"
	"time"

	"lowmic/internal/audio"
)

func TestProtocolEncodeParse(t *testing.T) {
	pkt := make([]byte, HeaderSize+8)
	EncodeHeader(pkt, PacketHeader{
		Type:       TypeAudioPCM16,
		Flags:      0,
		SampleRate: 48000,
		Seq:        42,
	})
	binary.LittleEndian.PutUint16(pkt[HeaderSize:], uint16(1234))

	h, payload, err := ParsePacket(pkt)
	if err != nil {
		t.Fatalf("ParsePacket failed: %v", err)
	}
	if h.Type != TypeAudioPCM16 || h.SampleRate != 48000 || h.Seq != 42 {
		t.Fatalf("unexpected header: %+v", h)
	}
	if len(payload) != 8 || binary.LittleEndian.Uint16(payload) != 1234 {
		t.Fatalf("unexpected payload")
	}

	pong := BuildPong(987654321, 12.5, 3, true)
	ph, pp, err := ParsePacket(pong)
	if err != nil || ph.Type != TypePong || len(pp) != 17 {
		t.Fatalf("invalid pong packet: %v %+v len=%d", err, ph, len(pp))
	}
	if binary.LittleEndian.Uint64(pp[:8]) != 987654321 {
		t.Fatalf("pong timestamp mismatch")
	}
	if math.Float32frombits(binary.LittleEndian.Uint32(pp[8:12])) != 12.5 {
		t.Fatalf("pong bufMs mismatch")
	}
	if pp[16] != 1 {
		t.Fatalf("pong pwActive mismatch")
	}
}

func TestUDPAndUSBTCPReceivers(t *testing.T) {
	eng, err := audio.NewEngine(audio.Config{
		Backend:    "mock",
		SampleRate: 48000,
		TargetMs:   15,
	})
	if err != nil {
		t.Fatalf("NewEngine mock failed: %v", err)
	}
	defer eng.Close()

	// Pick free ports by using high ephemeral range
	const udpPort = 18444
	const tcpPort = 18445
	const discPort = 18446

	recv := NewReceiver(eng, udpPort, tcpPort, discPort, 18443)
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()

	go func() { _ = recv.Start(ctx) }()
	time.Sleep(100 * time.Millisecond)

	// 1. Test LAN UDP Discovery
	dconn, err := net.DialUDP("udp4", nil, &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1), Port: discPort})
	if err != nil {
		t.Fatalf("dial discovery failed: %v", err)
	}
	defer dconn.Close()
	_ = dconn.SetDeadline(time.Now().Add(2 * time.Second))
	_, _ = dconn.Write([]byte(DiscoverMagic))
	buf := make([]byte, 512)
	n, err := dconn.Read(buf)
	if err != nil {
		t.Fatalf("discovery read failed: %v", err)
	}
	var dr DiscoverResponse
	if err := json.Unmarshal(buf[:n], &dr); err != nil {
		t.Fatalf("discovery json invalid: %v", err)
	}
	if dr.App != "lowmic" || dr.UDPPort != udpPort || dr.TCPPort != tcpPort {
		t.Fatalf("unexpected discovery response: %+v", dr)
	}

	// 2. Test UDP Audio Packet + Ping/Pong
	uconn, err := net.DialUDP("udp4", nil, &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1), Port: udpPort})
	if err != nil {
		t.Fatalf("dial udp failed: %v", err)
	}
	defer uconn.Close()

	// Send 512 samples of non-zero PCM over UDP
	pkt := make([]byte, HeaderSize+512*2)
	EncodeHeader(pkt, PacketHeader{Type: TypeAudioPCM16, SampleRate: 48000, Seq: 1})
	for i := 0; i < 512; i++ {
		binary.LittleEndian.PutUint16(pkt[HeaderSize+i*2:], uint16(int16(10000)))
	}
	_, _ = uconn.Write(pkt)

	// Send PING
	ping := make([]byte, HeaderSize+8)
	EncodeHeader(ping, PacketHeader{Type: TypePing, Seq: 2})
	binary.LittleEndian.PutUint64(ping[HeaderSize:], 123456)
	_, _ = uconn.Write(ping)

	_ = uconn.SetReadDeadline(time.Now().Add(2 * time.Second))
	pn, err := uconn.Read(buf)
	if err != nil {
		t.Fatalf("udp pong read failed: %v", err)
	}
	ph, pp, err := ParsePacket(buf[:pn])
	if err != nil || ph.Type != TypePong || binary.LittleEndian.Uint64(pp[:8]) != 123456 {
		t.Fatalf("unexpected udp pong: err=%v hdr=%+v", err, ph)
	}

	st := eng.Ring.Stats()
	if st.TotalInSamples < 512 {
		t.Fatalf("expected >=512 samples ingested via UDP, got %d", st.TotalInSamples)
	}

	// 3. Test USB TCP Audio Stream
	tconn, err := net.DialTimeout("tcp", "127.0.0.1:18445", 2*time.Second)
	if err != nil {
		t.Fatalf("dial tcp failed: %v", err)
	}
	defer tconn.Close()

	frame := make([]byte, 2+len(pkt))
	binary.LittleEndian.PutUint16(frame[:2], uint16(len(pkt)))
	copy(frame[2:], pkt)
	if _, err := tconn.Write(frame); err != nil {
		t.Fatalf("tcp write failed: %v", err)
	}
	time.Sleep(50 * time.Millisecond)

	st2 := eng.Ring.Stats()
	if st2.TotalInSamples < 1024 {
		t.Fatalf("expected >=1024 samples after USB TCP send, got %d", st2.TotalInSamples)
	}
}
