package netio

import (
	"bufio"
	"crypto/sha1"
	"crypto/tls"
	"encoding/base64"
	"encoding/binary"
	"errors"
	"io"
	"net"
	"net/http"
	"strings"
	"sync"
)

const wsGUID = "258EAFA5-E914-47CE-95CA-C5AB0DC85B11"

// WSConn is a minimal, zero-dependency, low-latency RFC 6455 WebSocket connection.
type WSConn struct {
	conn net.Conn
	br   *bufio.Reader
	wmu  sync.Mutex
}

// UpgradeWebSocket performs the RFC 6455 handshake and disables Nagle's algorithm.
func UpgradeWebSocket(w http.ResponseWriter, r *http.Request) (*WSConn, error) {
	if !strings.EqualFold(r.Header.Get("Upgrade"), "websocket") {
		return nil, errors.New("missing Upgrade: websocket header")
	}
	key := strings.TrimSpace(r.Header.Get("Sec-WebSocket-Key"))
	if key == "" {
		return nil, errors.New("missing Sec-WebSocket-Key header")
	}

	hj, ok := w.(http.Hijacker)
	if !ok {
		return nil, errors.New("response writer does not support hijacking")
	}
	conn, rw, err := hj.Hijack()
	if err != nil {
		return nil, err
	}

	// Ensure TCP_NODELAY is set even under TLS
	if tc, ok := conn.(*net.TCPConn); ok {
		_ = tc.SetNoDelay(true)
	} else if tlsc, ok := conn.(*tls.Conn); ok {
		if tc, ok := tlsc.NetConn().(*net.TCPConn); ok {
			_ = tc.SetNoDelay(true)
		}
	}

	h := sha1.Sum([]byte(key + wsGUID))
	accept := base64.StdEncoding.EncodeToString(h[:])

	resp := "HTTP/1.1 101 Switching Protocols\r\n" +
		"Upgrade: websocket\r\n" +
		"Connection: Upgrade\r\n" +
		"Sec-WebSocket-Accept: " + accept + "\r\n\r\n"
	if _, err := rw.WriteString(resp); err != nil {
		_ = conn.Close()
		return nil, err
	}
	if err := rw.Flush(); err != nil {
		_ = conn.Close()
		return nil, err
	}

	return &WSConn{conn: conn, br: rw.Reader}, nil
}

// ReadMessage reads one complete WebSocket message (handling ping/pong and fragmentation).
// Returns opcode (1=text, 2=binary) and payload bytes.
func (ws *WSConn) ReadMessage(buf []byte) (byte, []byte, error) {
	var msgOp byte
	var out []byte

	for {
		var hdr [2]byte
		if _, err := io.ReadFull(ws.br, hdr[:]); err != nil {
			return 0, nil, err
		}

		fin := (hdr[0] & 0x80) != 0
		opcode := hdr[0] & 0x0F
		masked := (hdr[1] & 0x80) != 0
		plen := uint64(hdr[1] & 0x7F)

		if plen == 126 {
			var ext [2]byte
			if _, err := io.ReadFull(ws.br, ext[:]); err != nil {
				return 0, nil, err
			}
			plen = uint64(binary.BigEndian.Uint16(ext[:]))
		} else if plen == 127 {
			var ext [8]byte
			if _, err := io.ReadFull(ws.br, ext[:]); err != nil {
				return 0, nil, err
			}
			plen = binary.BigEndian.Uint64(ext[:])
		}

		if plen > 256*1024 {
			return 0, nil, errors.New("websocket frame too large")
		}

		var maskKey [4]byte
		if masked {
			if _, err := io.ReadFull(ws.br, maskKey[:]); err != nil {
				return 0, nil, err
			}
		}

		var payload []byte
		if int(plen) <= len(buf) && out == nil && fin && opcode != 0 {
			payload = buf[:plen]
		} else {
			payload = make([]byte, plen)
		}
		if plen > 0 {
			if _, err := io.ReadFull(ws.br, payload); err != nil {
				return 0, nil, err
			}
			if masked {
				for i := range payload {
					payload[i] ^= maskKey[i&3]
				}
			}
		}

		switch opcode {
		case 0x8: // Close
			_ = ws.WriteFrame(0x8, nil)
			return 0, nil, io.EOF
		case 0x9: // Ping
			_ = ws.WriteFrame(0xA, payload)
			continue
		case 0xA: // Pong
			continue
		case 0x1, 0x2:
			if fin && out == nil {
				return opcode, payload, nil
			}
			msgOp = opcode
			out = append(out, payload...)
		case 0x0: // Continuation
			out = append(out, payload...)
		}

		if fin && msgOp != 0 {
			return msgOp, out, nil
		}
	}
}

// WriteText sends a text frame safely across goroutines.
func (ws *WSConn) WriteText(b []byte) error {
	return ws.WriteFrame(0x1, b)
}

// WriteFrame writes an unmasked server-to-client WebSocket frame.
func (ws *WSConn) WriteFrame(opcode byte, payload []byte) error {
	ws.wmu.Lock()
	defer ws.wmu.Unlock()

	var hdr [10]byte
	hdr[0] = 0x80 | (opcode & 0x0F)
	n := len(payload)
	var hlen int
	switch {
	case n < 126:
		hdr[1] = byte(n)
		hlen = 2
	case n <= 65535:
		hdr[1] = 126
		binary.BigEndian.PutUint16(hdr[2:4], uint16(n))
		hlen = 4
	default:
		hdr[1] = 127
		binary.BigEndian.PutUint64(hdr[2:10], uint64(n))
		hlen = 10
	}

	if _, err := ws.conn.Write(hdr[:hlen]); err != nil {
		return err
	}
	if n > 0 {
		_, err := ws.conn.Write(payload)
		return err
	}
	return nil
}

// Close closes the underlying network connection.
func (ws *WSConn) Close() error {
	return ws.conn.Close()
}
