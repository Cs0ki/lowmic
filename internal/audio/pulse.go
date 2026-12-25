package audio

import (
	"encoding/binary"
	"fmt"
	"io"
	"math"
	"os/exec"
	"strings"
	"sync"
	"time"
)

// PulseBackend provides a PulseAudio fallback virtual microphone using pactl + pacat.
type PulseBackend struct {
	ring         *RingBuffer
	sampleRate   uint32
	sinkModID    string
	sourceModID  string
	pacatCmd     *exec.Cmd
	pacatStdin   io.WriteCloser
	stopCh       chan struct{}
	wg           sync.WaitGroup
	closeOnce    sync.Once
}

// StartPulse creates a virtual microphone via PulseAudio (module-null-sink + module-remap-source)
// and streams low-latency audio into it with pacat.
func StartPulse(ring *RingBuffer, nodeName, nodeDesc string, sampleRate uint32) (*PulseBackend, error) {
	if _, err := exec.LookPath("pactl"); err != nil {
		return nil, fmt.Errorf("pactl not found: %w", err)
	}
	if _, err := exec.LookPath("pacat"); err != nil {
		return nil, fmt.Errorf("pacat not found: %w", err)
	}

	sinkName := nodeName + "_sink"
	descArg := strings.ReplaceAll(nodeDesc, " ", `\ `)

	out, err := exec.Command(
		"pactl", "load-module", "module-null-sink",
		"sink_name="+sinkName,
		fmt.Sprintf("rate=%d", sampleRate),
		"channels=1",
		"sink_properties=device.description=LowMic_Internal_Sink",
	).CombinedOutput()
	if err != nil {
		return nil, fmt.Errorf("pactl module-null-sink failed: %s (%w)", strings.TrimSpace(string(out)), err)
	}
	sinkModID := strings.TrimSpace(string(out))

	out2, err := exec.Command(
		"pactl", "load-module", "module-remap-source",
		"master="+sinkName+".monitor",
		"source_name="+nodeName,
		fmt.Sprintf("rate=%d", sampleRate),
		"channels=1",
		"source_properties=device.description="+descArg,
	).CombinedOutput()
	if err != nil {
		_ = exec.Command("pactl", "unload-module", sinkModID).Run()
		return nil, fmt.Errorf("pactl module-remap-source failed: %s (%w)", strings.TrimSpace(string(out2)), err)
	}
	sourceModID := strings.TrimSpace(string(out2))

	cmd := exec.Command(
		"pacat",
		"--playback",
		"--device="+sinkName,
		"--format=float32le",
		fmt.Sprintf("--rate=%d", sampleRate),
		"--channels=1",
		"--latency-msec=8",
		"--process-time-msec=4",
		"--client-name=LowMic",
	)
	stdin, err := cmd.StdinPipe()
	if err != nil {
		_ = exec.Command("pactl", "unload-module", sourceModID).Run()
		_ = exec.Command("pactl", "unload-module", sinkModID).Run()
		return nil, fmt.Errorf("pacat stdin pipe failed: %w", err)
	}
	if err := cmd.Start(); err != nil {
		_ = exec.Command("pactl", "unload-module", sourceModID).Run()
		_ = exec.Command("pactl", "unload-module", sinkModID).Run()
		return nil, fmt.Errorf("pacat start failed: %w", err)
	}

	p := &PulseBackend{
		ring:        ring,
		sampleRate:  sampleRate,
		sinkModID:   sinkModID,
		sourceModID: sourceModID,
		pacatCmd:    cmd,
		pacatStdin:  stdin,
		stopCh:      make(chan struct{}),
	}

	p.wg.Add(1)
	go p.pumpLoop()

	return p, nil
}

func (p *PulseBackend) pumpLoop() {
	defer p.wg.Done()
	// 256 samples @ 48kHz = 5.33ms cadence
	const chunkFrames = 256
	interval := time.Duration(float64(chunkFrames) / float64(p.sampleRate) * float64(time.Second))
	ticker := time.NewTicker(interval)
	defer ticker.Stop()

	floats := make([]float32, chunkFrames)
	raw := make([]byte, chunkFrames*4)

	for {
		select {
		case <-p.stopCh:
			return
		case <-ticker.C:
			p.ring.PullFloat32(floats)
			for i, f := range floats {
				binary.LittleEndian.PutUint32(raw[i*4:], math.Float32bits(f))
			}
			if _, err := p.pacatStdin.Write(raw); err != nil {
				return
			}
		}
	}
}

// Close stops pacat and unloads the virtual PulseAudio modules.
func (p *PulseBackend) Close() error {
	p.closeOnce.Do(func() {
		close(p.stopCh)
		if p.pacatStdin != nil {
			_ = p.pacatStdin.Close()
		}
		p.wg.Wait()
		if p.pacatCmd != nil && p.pacatCmd.Process != nil {
			_ = p.pacatCmd.Process.Kill()
			_ = p.pacatCmd.Wait()
		}
		if p.sourceModID != "" {
			_ = exec.Command("pactl", "unload-module", p.sourceModID).Run()
		}
		if p.sinkModID != "" {
			_ = exec.Command("pactl", "unload-module", p.sinkModID).Run()
		}
	})
	return nil
}

// Name returns the backend identifier.
func (p *PulseBackend) Name() string {
	return "pulseaudio (pactl virtual mic)"
}
