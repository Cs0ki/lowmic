package audio

/*
#cgo CFLAGS: -I/usr/include/pipewire-0.3 -I/usr/include/spa-0.2 -D_REENTRANT
#cgo LDFLAGS: -lpipewire-0.3 -lm
#include "ringbuf.h"
#include "pipewire.h"
#include <stdlib.h>
*/
import "C"
import (
	"errors"
	"unsafe"
)

// RingBuffer wraps the C lock-free single-producer/single-consumer audio ring buffer.
type RingBuffer struct {
	c *C.lowmic_ring_t
}

// NewRingBuffer allocates and initializes a lock-free ring buffer.
func NewRingBuffer(outRate, targetMs uint32) *RingBuffer {
	r := (*C.lowmic_ring_t)(C.malloc(C.sizeof_lowmic_ring_t))
	C.lowmic_ring_init(r, C.uint32_t(outRate), C.uint32_t(targetMs))
	return &RingBuffer{c: r}
}

// Close frees the underlying C ring buffer memory.
func (r *RingBuffer) Close() {
	if r != nil && r.c != nil {
		C.free(unsafe.Pointer(r.c))
		r.c = nil
	}
}

// Reset empties buffered audio and resets drift tracking.
func (r *RingBuffer) Reset() {
	if r != nil && r.c != nil {
		C.lowmic_ring_reset(r.c)
	}
}

// SetInputRate informs the adaptive resampler of the client's actual sample rate (e.g. 44100 or 48000).
func (r *RingBuffer) SetInputRate(rate uint32) {
	if r != nil && r.c != nil {
		C.lowmic_ring_set_in_rate(r.c, C.uint32_t(rate))
	}
}

// SetTargetLatencyMs configures the target jitter buffer depth in milliseconds.
func (r *RingBuffer) SetTargetLatencyMs(ms uint32) {
	if r != nil && r.c != nil {
		C.lowmic_ring_set_target_ms(r.c, C.uint32_t(ms))
	}
}

// SetDSP updates gain (linear, e.g. 1.0), noise gate threshold in dBFS (<= -90 disables), and mute state.
func (r *RingBuffer) SetDSP(gain float32, gateDB float32, muted bool) {
	if r != nil && r.c != nil {
		m := C.int(0)
		if muted {
			m = 1
		}
		C.lowmic_ring_set_dsp(r.c, C.float(gain), C.float(gateDB), m)
	}
}

// PushPCM16Bytes pushes raw little-endian Int16 mono PCM bytes into the ring buffer.
func (r *RingBuffer) PushPCM16Bytes(b []byte) {
	if r == nil || r.c == nil || len(b) < 2 {
		return
	}
	count := len(b) / 2
	ptr := (*C.int16_t)(unsafe.Pointer(&b[0]))
	C.lowmic_ring_push_i16(r.c, ptr, C.size_t(count))
}

// PushPCM16 pushes Int16 mono PCM samples into the ring buffer.
func (r *RingBuffer) PushPCM16(samples []int16) {
	if r == nil || r.c == nil || len(samples) == 0 {
		return
	}
	ptr := (*C.int16_t)(unsafe.Pointer(&samples[0]))
	C.lowmic_ring_push_i16(r.c, ptr, C.size_t(len(samples)))
}

// PullFloat32 pulls resampled Float32 mono frames (used by PulseAudio backend and tests).
func (r *RingBuffer) PullFloat32(out []float32) {
	if r == nil || r.c == nil || len(out) == 0 {
		return
	}
	ptr := (*C.float)(unsafe.Pointer(&out[0]))
	C.lowmic_ring_pull_f32(r.c, ptr, C.size_t(len(out)))
}

// RingStats holds a snapshot of real-time audio telemetry.
type RingStats struct {
	BufferMs       float32 `json:"bufMs"`
	Peak           float32 `json:"peak"`
	RMS            float32 `json:"rms"`
	Underruns      uint64  `json:"underruns"`
	Overflows      uint64  `json:"drops"`
	TotalInSamples uint64  `json:"totalIn"`
	OutputActive   bool    `json:"pwActive"`
}

// Stats returns a lock-free telemetry snapshot.
func (r *RingBuffer) Stats() RingStats {
	if r == nil || r.c == nil {
		return RingStats{}
	}
	return RingStats{
		BufferMs:       float32(C.lowmic_ring_latency_ms(r.c)),
		Peak:           float32(r.c.peak_level),
		RMS:            float32(r.c.rms_level),
		Underruns:      uint64(r.c.underruns),
		Overflows:      uint64(r.c.overflows),
		TotalInSamples: uint64(r.c.total_in_samples),
		OutputActive:   C.lowmic_ring_is_pw_active(r.c) != 0,
	}
}

// PipeWireBackend exposes the ring buffer as a native PipeWire Audio/Source virtual microphone.
type PipeWireBackend struct {
	pw *C.lowmic_pw_t
}

// StartPipeWire creates and connects the native PipeWire virtual microphone.
func StartPipeWire(ring *RingBuffer, nodeName, nodeDesc string, sampleRate, quantum uint32) (*PipeWireBackend, error) {
	cName := C.CString(nodeName)
	cDesc := C.CString(nodeDesc)
	defer C.free(unsafe.Pointer(cName))
	defer C.free(unsafe.Pointer(cDesc))

	var errBuf [256]C.char
	pw := C.lowmic_pw_start(
		ring.c,
		cName,
		cDesc,
		C.uint32_t(sampleRate),
		C.uint32_t(quantum),
		&errBuf[0],
		C.size_t(len(errBuf)),
	)
	if pw == nil {
		return nil, errors.New(C.GoString(&errBuf[0]))
	}
	return &PipeWireBackend{pw: pw}, nil
}

// Close destroys the PipeWire stream and removes the virtual microphone cleanly.
func (p *PipeWireBackend) Close() error {
	if p != nil && p.pw != nil {
		C.lowmic_pw_stop(p.pw)
		p.pw = nil
	}
	return nil
}

// Name returns the backend identifier.
func (p *PipeWireBackend) Name() string {
	return "pipewire (native Audio/Source)"
}
