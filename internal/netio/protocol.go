package netio

import (
	"encoding/binary"
	"encoding/json"
	"errors"
	"math"
)

const (
	Magic0 byte = 'L'
	Magic1 byte = 'M'

	HeaderSize = 12

	TypeAudioPCM16 byte = 0x01
	TypePing       byte = 0x02
	TypePong       byte = 0x03
	TypeConfig     byte = 0x04
	TypeBye        byte = 0x05

	FlagMuted byte = 0x01

	DiscoverMagic = "LOWMIC_DISCOVER_V1"
)

// PacketHeader is the 12-byte little-endian binary header shared by UDP and USB-TCP transports.
type PacketHeader struct {
	Type       byte
	Flags      byte
	SampleRate uint32
	Seq        uint32
}

// ConfigPayload carries live DSP & preset updates from the Android or Web client.
type ConfigPayload struct {
	Preset     string   `json:"preset,omitempty"`
	Gain       *float32 `json:"gain,omitempty"`
	GateDB     *float32 `json:"gateDb,omitempty"`
	Muted      *bool    `json:"muted,omitempty"`
	SampleRate uint32   `json:"sampleRate,omitempty"`
}

// DiscoverResponse is sent in reply to a LAN UDP broadcast from the Android app.
type DiscoverResponse struct {
	App        string `json:"app"`
	Version    int    `json:"version"`
	Host       string `json:"host"`
	UDPPort    int    `json:"udpPort"`
	TCPPort    int    `json:"tcpPort"`
	WebPort    int    `json:"webPort"`
	SampleRate uint32 `json:"sampleRate"`
}

var ErrInvalidPacket = errors.New("invalid lowmic packet")

// ParsePacket validates the 12-byte header and returns the header and payload slice.
func ParsePacket(data []byte) (PacketHeader, []byte, error) {
	if len(data) < HeaderSize || data[0] != Magic0 || data[1] != Magic1 {
		return PacketHeader{}, nil, ErrInvalidPacket
	}
	h := PacketHeader{
		Type:       data[2],
		Flags:      data[3],
		SampleRate: binary.LittleEndian.Uint32(data[4:8]),
		Seq:        binary.LittleEndian.Uint32(data[8:12]),
	}
	return h, data[HeaderSize:], nil
}

// EncodeHeader writes the 12-byte header into dst (must be len >= 12).
func EncodeHeader(dst []byte, h PacketHeader) {
	dst[0] = Magic0
	dst[1] = Magic1
	dst[2] = h.Type
	dst[3] = h.Flags
	binary.LittleEndian.PutUint32(dst[4:8], h.SampleRate)
	binary.LittleEndian.PutUint32(dst[8:12], h.Seq)
}

// BuildPong creates a binary PONG packet echoing the 8-byte client timestamp plus server telemetry.
func BuildPong(clientTS uint64, bufMs float32, drops uint32, pwActive bool) []byte {
	out := make([]byte, HeaderSize+17)
	EncodeHeader(out, PacketHeader{Type: TypePong})
	binary.LittleEndian.PutUint64(out[HeaderSize:HeaderSize+8], clientTS)
	binary.LittleEndian.PutUint32(out[HeaderSize+8:HeaderSize+12], math.Float32bits(bufMs))
	binary.LittleEndian.PutUint32(out[HeaderSize+12:HeaderSize+16], drops)
	if pwActive {
		out[HeaderSize+16] = 1
	}
	return out
}

// ParseConfig decodes a JSON CONFIG payload.
func ParseConfig(payload []byte) (ConfigPayload, error) {
	var c ConfigPayload
	err := json.Unmarshal(payload, &c)
	return c, err
}
