package audio

import (
	"math"
	"testing"
)

func TestRingBufferPassthroughAndLatency(t *testing.T) {
	ring := NewRingBuffer(48000, 15) // 15ms target = 720 samples
	defer ring.Close()

	// Push 1024 samples of a 1kHz sine wave
	in := make([]int16, 1024)
	for i := range in {
		v := math.Sin(2 * math.Pi * 1000 * float64(i) / 48000.0)
		in[i] = int16(v * 20000)
	}
	ring.PushPCM16(in)

	out := make([]float32, 256)
	ring.PullFloat32(out)

	// Verify signal energy is present and matches expected amplitude (~20000/32768 = 0.61)
	var maxAbs float32
	for _, s := range out {
		if a := float32(math.Abs(float64(s))); a > maxAbs {
			maxAbs = a
		}
	}
	if maxAbs < 0.55 || maxAbs > 0.65 {
		t.Fatalf("unexpected output peak amplitude: got %.3f, want ~0.61", maxAbs)
	}

	st := ring.Stats()
	if st.Underruns != 0 {
		t.Fatalf("unexpected underruns: %d", st.Underruns)
	}
	if st.BufferMs < 10 || st.BufferMs > 20 {
		t.Fatalf("unexpected buffer latency: %.2f ms", st.BufferMs)
	}
}

func TestRingBufferResample44100To48000(t *testing.T) {
	ring := NewRingBuffer(48000, 20)
	defer ring.Close()
	ring.SetInputRate(44100)

	// Simulate real-time streaming of a 440Hz sine wave at 44100Hz while PipeWire pulls at 48000Hz.
	const totalOut = 9600 // 200ms at 48000Hz -> should contain ~88 full cycles of 440Hz
	out := make([]float32, 0, totalOut)

	inIdx := 0
	pushChunk := func(n int) {
		in := make([]int16, n)
		for i := range in {
			v := math.Sin(2 * math.Pi * 440 * float64(inIdx) / 44100.0)
			in[i] = int16(v * 16384)
			inIdx++
		}
		ring.PushPCM16(in)
	}

	// Prime the 20ms jitter buffer (~882 samples at 44.1kHz)
	pushChunk(900)

	tmp := make([]float32, 256)
	var accIn float64
	for len(out) < totalOut {
		// 256 output samples at 48kHz corresponds to 256 * 44100 / 48000 = 235.2 input samples
		accIn += 256.0 * 44100.0 / 48000.0
		toPush := int(accIn)
		accIn -= float64(toPush)
		pushChunk(toPush)

		ring.PullFloat32(tmp)
		out = append(out, tmp...)
	}

	// Count upward zero-crossings to verify pitch accuracy (200ms of 440Hz = 88 cycles)
	crossings := 0
	for i := 1; i < len(out); i++ {
		if out[i-1] <= 0 && out[i] > 0 {
			crossings++
		}
	}
	if crossings < 85 || crossings > 91 {
		t.Fatalf("resampled frequency mismatch: got %d zero crossings in 200ms (expected ~88)", crossings)
	}
	st := ring.Stats()
	if st.Underruns != 0 || st.Overflows != 0 {
		t.Fatalf("expected clean streaming without drops: underruns=%d overflows=%d", st.Underruns, st.Overflows)
	}
}

func TestRingBufferOverflowPreventsLatencyDrift(t *testing.T) {
	ring := NewRingBuffer(48000, 15) // target = 720 samples, max ~ 2096
	defer ring.Close()

	// Simulate an initial pull so PipeWire is marked active
	tmp := make([]float32, 256)
	ring.PullFloat32(tmp)

	// Push 10,000 samples (~208ms burst)
	burst := make([]int16, 10000)
	for i := range burst {
		burst[i] = 10000
	}
	ring.PushPCM16(burst)

	// Next pull should trim the buffer right back near target (~15ms)
	ring.PullFloat32(tmp)
	st := ring.Stats()
	if st.Overflows == 0 {
		t.Fatalf("expected overflow trim to trigger")
	}
	if st.BufferMs > 20.0 {
		t.Fatalf("buffer latency failed to recover after burst: got %.2f ms", st.BufferMs)
	}
}

func TestRingBufferMuteAndSoftLimiter(t *testing.T) {
	ring := NewRingBuffer(48000, 10)
	defer ring.Close()

	// Test gain boost + soft limiter prevents harsh clipping beyond 1.0
	ring.SetDSP(3.0, -96.0, false)
	loud := make([]int16, 1024)
	for i := range loud {
		loud[i] = 30000
	}
	ring.PushPCM16(loud)

	out := make([]float32, 256)
	ring.PullFloat32(out)
	for i, s := range out {
		if s > 1.0 || s < -1.0 {
			t.Fatalf("sample %d exceeded [-1, 1]: %f", i, s)
		}
		if s < 0.85 {
			t.Fatalf("sample %d unexpectedly quiet under 3x gain: %f", i, s)
		}
	}

	// Test mute zeroes incoming audio
	ring.Reset()
	ring.SetDSP(1.0, -96.0, true)
	ring.PushPCM16(loud)
	ring.PullFloat32(out)
	for i, s := range out {
		if s != 0 {
			t.Fatalf("sample %d not muted: %f", i, s)
		}
	}
}

func TestRingBufferUnderrunFadeOut(t *testing.T) {
	ring := NewRingBuffer(48000, 10) // prime threshold ~ 288 samples
	defer ring.Close()

	// Push just enough to prime, then pull more than available
	in := make([]int16, 400)
	for i := range in {
		in[i] = 16384 // ~0.5
	}
	ring.PushPCM16(in)

	out := make([]float32, 512)
	ring.PullFloat32(out)

	st := ring.Stats()
	if st.Underruns != 1 {
		t.Fatalf("expected 1 underrun, got %d", st.Underruns)
	}
	// Last sample must be smoothly faded to 0
	if out[len(out)-1] != 0 {
		t.Fatalf("expected final sample after underrun fade to be 0, got %f", out[len(out)-1])
	}
}
