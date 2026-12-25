package audio

import (
	"fmt"
	"sync"
)

// Backend is an active virtual microphone output driver.
type Backend interface {
	Name() string
	Close() error
}

// Config configures the audio engine and virtual microphone.
type Config struct {
	Backend    string // "auto", "pipewire", "pulse", "mock"
	NodeName   string
	NodeDesc   string
	SampleRate uint32
	Quantum    uint32
	TargetMs   uint32
}

// Preset maps user-friendly latency presets to jitter buffer targets (ms).
func PresetToMs(preset string) uint32 {
	switch preset {
	case "turbo", "ultra":
		return 10
	case "balanced", "low":
		return 20
	case "stable":
		return 40
	default:
		return 20
	}
}

// Engine coordinates the lock-free ring buffer and the Linux virtual microphone backend.
type Engine struct {
	Ring    *RingBuffer
	backend Backend
	cfg     Config

	mu     sync.Mutex
	gain   float32
	gateDB float32
	muted  bool
	preset string
}

type mockBackend struct{}

func (m *mockBackend) Name() string { return "mock (dry-run, no audio output)" }
func (m *mockBackend) Close() error { return nil }

// NewEngine initializes the audio ring buffer and creates the Linux virtual microphone.
func NewEngine(cfg Config) (*Engine, error) {
	if cfg.SampleRate == 0 {
		cfg.SampleRate = 48000
	}
	if cfg.Quantum == 0 {
		cfg.Quantum = 256
	}
	if cfg.TargetMs == 0 {
		cfg.TargetMs = 20
	}
	if cfg.NodeName == "" {
		cfg.NodeName = "lowmic_virtual_mic"
	}
	if cfg.NodeDesc == "" {
		cfg.NodeDesc = "LowMic Virtual Microphone"
	}
	if cfg.Backend == "" {
		cfg.Backend = "auto"
	}

	ring := NewRingBuffer(cfg.SampleRate, cfg.TargetMs)

	var backend Backend
	var err error

	switch cfg.Backend {
	case "pipewire":
		backend, err = StartPipeWire(ring, cfg.NodeName, cfg.NodeDesc, cfg.SampleRate, cfg.Quantum)
	case "pulse":
		backend, err = StartPulse(ring, cfg.NodeName, cfg.NodeDesc, cfg.SampleRate)
	case "mock":
		backend = &mockBackend{}
	case "auto":
		var pwErr error
		backend, pwErr = StartPipeWire(ring, cfg.NodeName, cfg.NodeDesc, cfg.SampleRate, cfg.Quantum)
		if pwErr != nil {
			var paErr error
			backend, paErr = StartPulse(ring, cfg.NodeName, cfg.NodeDesc, cfg.SampleRate)
			if paErr != nil {
				ring.Close()
				return nil, fmt.Errorf("failed to start virtual microphone:\n  PipeWire: %v\n  PulseAudio: %v", pwErr, paErr)
			}
		}
	default:
		ring.Close()
		return nil, fmt.Errorf("unknown audio backend %q (use auto, pipewire, pulse, or mock)", cfg.Backend)
	}

	if err != nil {
		ring.Close()
		return nil, err
	}

	return &Engine{
		Ring:    ring,
		backend: backend,
		cfg:     cfg,
		gain:    1.0,
		gateDB:  -96.0,
		muted:   false,
		preset:  "balanced",
	}, nil
}

// BackendName returns a human-readable description of the active Linux audio driver.
func (e *Engine) BackendName() string {
	if e.backend == nil {
		return "none"
	}
	return e.backend.Name()
}

// SampleRate returns the virtual microphone's output sample rate.
func (e *Engine) SampleRate() uint32 {
	return e.cfg.SampleRate
}

// Quantum returns the requested PipeWire quantum size in samples.
func (e *Engine) Quantum() uint32 {
	return e.cfg.Quantum
}

// ApplyConfig updates DSP parameters and latency preset atomically.
func (e *Engine) ApplyConfig(preset string, gain *float32, gateDB *float32, muted *bool) {
	e.mu.Lock()
	defer e.mu.Unlock()

	if preset != "" {
		e.preset = preset
		e.Ring.SetTargetLatencyMs(PresetToMs(preset))
	}
	if gain != nil {
		e.gain = *gain
	}
	if gateDB != nil {
		e.gateDB = *gateDB
	}
	if muted != nil {
		e.muted = *muted
	}
	e.Ring.SetDSP(e.gain, e.gateDB, e.muted)
}

// Close tears down the virtual microphone and frees ring buffer memory.
func (e *Engine) Close() error {
	var err error
	if e.backend != nil {
		err = e.backend.Close()
		e.backend = nil
	}
	if e.Ring != nil {
		e.Ring.Close()
		e.Ring = nil
	}
	return err
}
