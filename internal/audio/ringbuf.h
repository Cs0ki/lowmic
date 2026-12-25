#ifndef LOWMIC_RINGBUF_H
#define LOWMIC_RINGBUF_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
#include <atomic>
#define LOWMIC_ATOMIC(T) std::atomic<T>
extern "C" {
#else
#include <stdatomic.h>
#define LOWMIC_ATOMIC(T) _Atomic T
#endif

/* Power-of-two capacity: 65536 mono float samples (~1.36s at 48kHz) */
#define LOWMIC_RING_CAP      65536
#define LOWMIC_RING_MASK     (LOWMIC_RING_CAP - 1)

/* Dedicated lock-free TTS overlay buffer: 524288 samples (~10.9s at 48kHz) */
#define LOWMIC_TTS_CAP       524288
#define LOWMIC_TTS_MASK      (LOWMIC_TTS_CAP - 1)

/* Dedicated lock-free Media/YouTube overlay buffer: 131072 samples (~2.7s at 48kHz) */
#define LOWMIC_MEDIA_CAP     131072
#define LOWMIC_MEDIA_MASK    (LOWMIC_MEDIA_CAP - 1)

typedef struct {
    float buf[LOWMIC_RING_CAP];

    /* Monotonic 64-bit indices */
    LOWMIC_ATOMIC(uint64_t) write_pos;
    LOWMIC_ATOMIC(uint64_t) read_pos;

    /* TTS overlay ring buffer (always at out_rate, e.g. 48000 Hz) */
    float tts_buf[LOWMIC_TTS_CAP];
    LOWMIC_ATOMIC(uint64_t) tts_write_pos;
    LOWMIC_ATOMIC(uint64_t) tts_read_pos;
    LOWMIC_ATOMIC(float)    tts_gain;

    /* Media / YouTube overlay ring buffer (always at out_rate, e.g. 48000 Hz) */
    float media_buf[LOWMIC_MEDIA_CAP];
    LOWMIC_ATOMIC(uint64_t) media_write_pos;
    LOWMIC_ATOMIC(uint64_t) media_read_pos;
    LOWMIC_ATOMIC(float)    media_gain;

    /* Configuration (written by control thread, read by RT thread) */
    LOWMIC_ATOMIC(uint32_t) out_rate;       /* PipeWire output rate (e.g. 48000) */
    LOWMIC_ATOMIC(uint32_t) in_rate;        /* Client input rate (e.g. 48000 or 44100) */
    LOWMIC_ATOMIC(uint32_t) target_samples; /* Target jitter buffer depth in input samples */
    LOWMIC_ATOMIC(uint32_t) max_samples;    /* Hard ceiling before smooth skip */

    /* Real-time DSP controls */
    LOWMIC_ATOMIC(int)      muted;          /* 0 or 1 */
    LOWMIC_ATOMIC(float)    gain;           /* linear gain (e.g. 1.0 = 100%) */
    LOWMIC_ATOMIC(float)    gate_thresh;    /* linear amplitude threshold (0.0 = off) */

    /* Telemetry */
    LOWMIC_ATOMIC(uint64_t) underruns;
    LOWMIC_ATOMIC(uint64_t) overflows;
    LOWMIC_ATOMIC(uint64_t) total_in_samples;
    LOWMIC_ATOMIC(uint64_t) total_out_samples;
    LOWMIC_ATOMIC(uint32_t) last_fill_samples;
    LOWMIC_ATOMIC(float)    peak_level;     /* 0.0 .. 1.0 */
    LOWMIC_ATOMIC(float)    rms_level;      /* 0.0 .. 1.0 */
    LOWMIC_ATOMIC(int64_t)  last_pull_ns;   /* monotonic ns of last PipeWire pull */
    LOWMIC_ATOMIC(int64_t)  last_push_ns;   /* monotonic ns of last network push */

    /* Consumer-only state (only touched by RT pull thread) */
    double frac_pos;
    double avg_fill;
    float  gate_env;
    float  last_sample;
    bool   in_underrun;
    bool   primed;
} lowmic_ring_t;

typedef struct {
    float    buf_ms;
    float    peak;
    float    rms;
    uint64_t underruns;
    uint64_t overflows;
    uint64_t total_in_samples;
    uint64_t tts_queued_samples;
    uint64_t media_queued_samples;
    int      pw_active;
} lowmic_stats_t;

lowmic_ring_t *lowmic_ring_alloc(uint32_t out_rate, uint32_t target_ms);
void           lowmic_ring_free(lowmic_ring_t *r);

void     lowmic_ring_init(lowmic_ring_t *r, uint32_t out_rate, uint32_t target_ms);
void     lowmic_ring_reset(lowmic_ring_t *r);
void     lowmic_ring_set_in_rate(lowmic_ring_t *r, uint32_t in_rate);
void     lowmic_ring_set_target_ms(lowmic_ring_t *r, uint32_t target_ms);
void     lowmic_ring_set_dsp(lowmic_ring_t *r, float gain, float gate_db, int muted);

/* Producer (network thread): pushes Int16 PCM mono samples */
void     lowmic_ring_push_i16(lowmic_ring_t *r, const int16_t *pcm, size_t count);

/* TTS overlay producer: pushes Float32 mono samples at out_rate (48kHz) */
size_t   lowmic_ring_push_tts_f32(lowmic_ring_t *r, const float *samples, size_t count);
void     lowmic_ring_clear_tts(lowmic_ring_t *r);
void     lowmic_ring_set_tts_gain(lowmic_ring_t *r, float gain);
uint64_t lowmic_ring_tts_queued(const lowmic_ring_t *r);

/* Media / YouTube overlay producer: pushes Float32 mono samples at out_rate (48kHz) */
size_t   lowmic_ring_push_media_f32(lowmic_ring_t *r, const float *samples, size_t count);
void     lowmic_ring_clear_media(lowmic_ring_t *r);
void     lowmic_ring_set_media_gain(lowmic_ring_t *r, float gain);
uint64_t lowmic_ring_media_queued(const lowmic_ring_t *r);

/* Consumer (PipeWire RT thread): pulls Float32 mono samples with drift compensation + TTS/Media mix */
void     lowmic_ring_pull_f32(lowmic_ring_t *r, float *out, size_t frames);

/* Query current telemetry safely from C or C++ */
void     lowmic_ring_get_stats(const lowmic_ring_t *r, lowmic_stats_t *out);
float    lowmic_ring_latency_ms(const lowmic_ring_t *r);
int      lowmic_ring_is_pw_active(const lowmic_ring_t *r);

#ifdef __cplusplus
}
#endif

#endif /* LOWMIC_RINGBUF_H */
