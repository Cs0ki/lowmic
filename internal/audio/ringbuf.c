#include "ringbuf.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int64_t monotonic_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
}

static inline float soft_limit(float x) {
    const float knee = 0.85f;
    float ax = fabsf(x);
    if (ax <= knee) {
        return x;
    }
    float sign = (x < 0.0f) ? -1.0f : 1.0f;
    float excess = (ax - knee) / (1.0f - knee);
    return sign * (knee + (1.0f - knee) * tanhf(excess));
}

lowmic_ring_t *lowmic_ring_alloc(uint32_t out_rate, uint32_t target_ms) {
    lowmic_ring_t *r = (lowmic_ring_t *)calloc(1, sizeof(*r));
    if (r) {
        lowmic_ring_init(r, out_rate, target_ms);
    }
    return r;
}

void lowmic_ring_free(lowmic_ring_t *r) {
    free(r);
}

void lowmic_ring_init(lowmic_ring_t *r, uint32_t out_rate, uint32_t target_ms) {
    memset(r, 0, sizeof(*r));
    if (out_rate == 0) out_rate = 48000;
    atomic_store(&r->out_rate, out_rate);
    atomic_store(&r->in_rate, out_rate);
    atomic_store(&r->gain, 1.0f);
    atomic_store(&r->tts_gain, 1.0f);
    atomic_store(&r->media_gain, 0.8f);
    atomic_store(&r->gate_thresh, 0.0f);
    atomic_store(&r->muted, 0);
    lowmic_ring_set_target_ms(r, target_ms);
    r->gate_env = 1.0f;
}

void lowmic_ring_reset(lowmic_ring_t *r) {
    uint64_t w = atomic_load_explicit(&r->write_pos, memory_order_acquire);
    atomic_store_explicit(&r->read_pos, w, memory_order_release);
    atomic_store_explicit(&r->last_fill_samples, 0, memory_order_relaxed);
    r->frac_pos = 0.0;
    r->avg_fill = 0.0;
    r->last_sample = 0.0f;
    r->in_underrun = false;
    r->primed = false;
}

void lowmic_ring_set_in_rate(lowmic_ring_t *r, uint32_t in_rate) {
    if (in_rate < 8000 || in_rate > 192000) return;
    atomic_store_explicit(&r->in_rate, in_rate, memory_order_relaxed);
    uint32_t cur_target = atomic_load_explicit(&r->target_samples, memory_order_relaxed);
    uint32_t out_rate = atomic_load_explicit(&r->out_rate, memory_order_relaxed);
    if (out_rate > 0 && cur_target > 0) {
        uint32_t ms = (uint32_t)(((uint64_t)cur_target * 1000ULL) / out_rate);
        if (ms < 6) ms = 6;
        lowmic_ring_set_target_ms(r, ms);
    }
}

void lowmic_ring_set_target_ms(lowmic_ring_t *r, uint32_t target_ms) {
    if (target_ms < 6) target_ms = 6;
    if (target_ms > 150) target_ms = 150;
    uint32_t rate = atomic_load_explicit(&r->in_rate, memory_order_relaxed);
    if (rate == 0) rate = 48000;
    uint32_t target = (rate * target_ms) / 1000;
    uint32_t max_s = (target * 22) / 10 + 512;
    if (max_s < target + 512) max_s = target + 512;
    if (max_s > LOWMIC_RING_CAP / 2) max_s = LOWMIC_RING_CAP / 2;

    atomic_store_explicit(&r->target_samples, target, memory_order_relaxed);
    atomic_store_explicit(&r->max_samples, max_s, memory_order_relaxed);
}

void lowmic_ring_set_dsp(lowmic_ring_t *r, float gain, float gate_db, int muted) {
    if (gain < 0.0f) gain = 0.0f;
    if (gain > 4.0f) gain = 4.0f;
    float thresh = 0.0f;
    if (gate_db > -89.0f && gate_db <= 0.0f) {
        thresh = powf(10.0f, gate_db / 20.0f);
    }
    atomic_store_explicit(&r->gain, gain, memory_order_relaxed);
    atomic_store_explicit(&r->gate_thresh, thresh, memory_order_relaxed);
    atomic_store_explicit(&r->muted, muted ? 1 : 0, memory_order_relaxed);
}

void lowmic_ring_set_tts_gain(lowmic_ring_t *r, float gain) {
    if (gain < 0.0f) gain = 0.0f;
    if (gain > 3.0f) gain = 3.0f;
    atomic_store_explicit(&r->tts_gain, gain, memory_order_relaxed);
}

void lowmic_ring_clear_tts(lowmic_ring_t *r) {
    uint64_t tw = atomic_load_explicit(&r->tts_write_pos, memory_order_acquire);
    atomic_store_explicit(&r->tts_read_pos, tw, memory_order_release);
}

uint64_t lowmic_ring_tts_queued(const lowmic_ring_t *r) {
    uint64_t tw = atomic_load_explicit(&r->tts_write_pos, memory_order_acquire);
    uint64_t tr = atomic_load_explicit(&r->tts_read_pos, memory_order_acquire);
    return (tw > tr) ? (tw - tr) : 0;
}

size_t lowmic_ring_push_tts_f32(lowmic_ring_t *r, const float *samples, size_t count) {
    if (!r || !samples || count == 0) return 0;
    uint64_t tw = atomic_load_explicit(&r->tts_write_pos, memory_order_relaxed);
    uint64_t tr = atomic_load_explicit(&r->tts_read_pos, memory_order_acquire);
    uint64_t used = (tw > tr) ? (tw - tr) : 0;
    uint64_t free_space = (used < (LOWMIC_TTS_CAP - 1024)) ? ((LOWMIC_TTS_CAP - 1024) - used) : 0;
    if (count > free_space) {
        count = (size_t)free_space;
    }
    for (size_t i = 0; i < count; i++) {
        r->tts_buf[(tw + i) & LOWMIC_TTS_MASK] = samples[i];
    }
    atomic_store_explicit(&r->tts_write_pos, tw + count, memory_order_release);
    return count;
}

void lowmic_ring_set_media_gain(lowmic_ring_t *r, float gain) {
    if (gain < 0.0f) gain = 0.0f;
    if (gain > 3.0f) gain = 3.0f;
    atomic_store_explicit(&r->media_gain, gain, memory_order_relaxed);
}

void lowmic_ring_clear_media(lowmic_ring_t *r) {
    uint64_t mw = atomic_load_explicit(&r->media_write_pos, memory_order_acquire);
    atomic_store_explicit(&r->media_read_pos, mw, memory_order_release);
}

uint64_t lowmic_ring_media_queued(const lowmic_ring_t *r) {
    uint64_t mw = atomic_load_explicit(&r->media_write_pos, memory_order_acquire);
    uint64_t mr = atomic_load_explicit(&r->media_read_pos, memory_order_acquire);
    return (mw > mr) ? (mw - mr) : 0;
}

size_t lowmic_ring_push_media_f32(lowmic_ring_t *r, const float *samples, size_t count) {
    if (!r || !samples || count == 0) return 0;
    uint64_t mw = atomic_load_explicit(&r->media_write_pos, memory_order_relaxed);
    uint64_t mr = atomic_load_explicit(&r->media_read_pos, memory_order_acquire);
    uint64_t used = (mw > mr) ? (mw - mr) : 0;
    /* Keep media ring fresh if PipeWire isn't currently pulling */
    int64_t now = monotonic_ns();
    int64_t last_pull = atomic_load_explicit(&r->last_pull_ns, memory_order_relaxed);
    if (used > 4800 && (now - last_pull) > 150000000LL) {
        uint64_t new_mr = (mw > 2048) ? (mw - 2048) : mw;
        atomic_store_explicit(&r->media_read_pos, new_mr, memory_order_release);
        mr = new_mr;
        used = (mw > mr) ? (mw - mr) : 0;
    }

    uint64_t free_space = (used < (LOWMIC_MEDIA_CAP - 1024)) ? ((LOWMIC_MEDIA_CAP - 1024) - used) : 0;
    if (count > free_space) {
        count = (size_t)free_space;
    }
    for (size_t i = 0; i < count; i++) {
        r->media_buf[(mw + i) & LOWMIC_MEDIA_MASK] = samples[i];
    }
    atomic_store_explicit(&r->media_write_pos, mw + count, memory_order_release);
    return count;
}

void lowmic_ring_push_i16(lowmic_ring_t *r, const int16_t *pcm, size_t count) {
    if (!pcm || count == 0) return;

    int64_t now = monotonic_ns();
    atomic_store_explicit(&r->last_push_ns, now, memory_order_relaxed);

    float gain = atomic_load_explicit(&r->gain, memory_order_relaxed);
    int muted = atomic_load_explicit(&r->muted, memory_order_relaxed);

    uint64_t w = atomic_load_explicit(&r->write_pos, memory_order_relaxed);
    uint64_t rd = atomic_load_explicit(&r->read_pos, memory_order_acquire);

    uint32_t max_s = atomic_load_explicit(&r->max_samples, memory_order_relaxed);
    uint32_t target = atomic_load_explicit(&r->target_samples, memory_order_relaxed);

    float peak = 0.0f;
    double sum_sq = 0.0;

    const float scale = 1.0f / 32768.0f;
    for (size_t i = 0; i < count; i++) {
        float s = (float)pcm[i] * scale;
        if (muted) {
            s = 0.0f;
        } else {
            s = soft_limit(s * gain);
        }
        float a = fabsf(s);
        if (a > peak) peak = a;
        sum_sq += (double)s * (double)s;

        r->buf[(w + i) & LOWMIC_RING_MASK] = s;
    }

    uint64_t new_w = w + count;

    if (new_w > rd && (new_w - rd) > (uint64_t)(LOWMIC_RING_CAP - 1024)) {
        uint64_t new_rd = new_w - target;
        atomic_store_explicit(&r->read_pos, new_rd, memory_order_release);
        atomic_fetch_add_explicit(&r->overflows, 1, memory_order_relaxed);
    } else if (new_w > rd && (new_w - rd) > (uint64_t)max_s) {
        int64_t last_pull = atomic_load_explicit(&r->last_pull_ns, memory_order_relaxed);
        if (now - last_pull > 150000000LL) {
            uint64_t new_rd = new_w - target;
            atomic_store_explicit(&r->read_pos, new_rd, memory_order_release);
        }
    }

    atomic_store_explicit(&r->write_pos, new_w, memory_order_release);
    atomic_fetch_add_explicit(&r->total_in_samples, count, memory_order_relaxed);

    float rms = (float)sqrt(sum_sq / (double)count);
    float prev_peak = atomic_load_explicit(&r->peak_level, memory_order_relaxed);
    float smoothed_peak = (peak > prev_peak) ? peak : (prev_peak * 0.85f + peak * 0.15f);
    atomic_store_explicit(&r->peak_level, smoothed_peak, memory_order_relaxed);
    atomic_store_explicit(&r->rms_level, rms, memory_order_relaxed);
}

static void mix_overlays(lowmic_ring_t *r, float *out, size_t frames) {
    bool mixed_any = false;
    float mix_peak = 0.0f;

    /* 1. Mix TTS overlay */
    uint64_t tw = atomic_load_explicit(&r->tts_write_pos, memory_order_acquire);
    uint64_t tr = atomic_load_explicit(&r->tts_read_pos, memory_order_relaxed);
    if (tw > tr) {
        uint64_t avail = tw - tr;
        size_t n = (avail < frames) ? (size_t)avail : frames;
        float tts_gain = atomic_load_explicit(&r->tts_gain, memory_order_relaxed);
        for (size_t i = 0; i < n; i++) {
            float ts = r->tts_buf[(tr + i) & LOWMIC_TTS_MASK] * tts_gain;
            float m = soft_limit(out[i] + ts);
            out[i] = m;
            float a = fabsf(m);
            if (a > mix_peak) mix_peak = a;
        }
        atomic_store_explicit(&r->tts_read_pos, tr + n, memory_order_release);
        mixed_any = true;
    }

    /* 2. Mix Media / YouTube overlay */
    uint64_t mw = atomic_load_explicit(&r->media_write_pos, memory_order_acquire);
    uint64_t mr = atomic_load_explicit(&r->media_read_pos, memory_order_relaxed);
    if (mw > mr) {
        uint64_t avail = mw - mr;
        /* Trim excess media lag if backlog exceeds 250ms */
        if (avail > 12000) {
            mr = mw - 2048;
            avail = 2048;
        }
        size_t n = (avail < frames) ? (size_t)avail : frames;
        float media_gain = atomic_load_explicit(&r->media_gain, memory_order_relaxed);
        for (size_t i = 0; i < n; i++) {
            float ms = r->media_buf[(mr + i) & LOWMIC_MEDIA_MASK] * media_gain;
            float m = soft_limit(out[i] + ms);
            out[i] = m;
            float a = fabsf(m);
            if (a > mix_peak) mix_peak = a;
        }
        atomic_store_explicit(&r->media_read_pos, mr + n, memory_order_release);
        mixed_any = true;
    }

    if (mixed_any) {
        float prev_peak = atomic_load_explicit(&r->peak_level, memory_order_relaxed);
        float smoothed = (mix_peak > prev_peak) ? mix_peak : (prev_peak * 0.85f + mix_peak * 0.15f);
        atomic_store_explicit(&r->peak_level, smoothed, memory_order_relaxed);
    } else {
        int64_t now = monotonic_ns();
        int64_t last_push = atomic_load_explicit(&r->last_push_ns, memory_order_relaxed);
        if (now - last_push > 150000000LL) {
            float prev = atomic_load_explicit(&r->peak_level, memory_order_relaxed);
            atomic_store_explicit(&r->peak_level, prev * 0.82f, memory_order_relaxed);
        }
    }
}

void lowmic_ring_pull_f32(lowmic_ring_t *r, float *out, size_t frames) {
    if (!out || frames == 0) return;

    int64_t now = monotonic_ns();
    atomic_store_explicit(&r->last_pull_ns, now, memory_order_relaxed);
    atomic_fetch_add_explicit(&r->total_out_samples, frames, memory_order_relaxed);

    uint64_t w = atomic_load_explicit(&r->write_pos, memory_order_acquire);
    uint64_t rd = atomic_load_explicit(&r->read_pos, memory_order_relaxed);

    uint32_t in_rate = atomic_load_explicit(&r->in_rate, memory_order_relaxed);
    uint32_t out_rate = atomic_load_explicit(&r->out_rate, memory_order_relaxed);
    uint32_t target = atomic_load_explicit(&r->target_samples, memory_order_relaxed);
    uint32_t max_s = atomic_load_explicit(&r->max_samples, memory_order_relaxed);
    float gate_thresh = atomic_load_explicit(&r->gate_thresh, memory_order_relaxed);

    if (in_rate == 0) in_rate = 48000;
    if (out_rate == 0) out_rate = 48000;

    uint64_t avail = (w > rd) ? (w - rd) : 0;
    atomic_store_explicit(&r->last_fill_samples, (uint32_t)avail, memory_order_relaxed);

    if (!r->primed) {
        uint32_t prime_level = (target * 6) / 10;
        if (prime_level < 128) prime_level = 128;
        if (avail < prime_level) {
            memset(out, 0, frames * sizeof(float));
            r->last_sample = 0.0f;
            mix_overlays(r, out, frames);
            return;
        }
        r->primed = true;
        r->in_underrun = false;
        r->avg_fill = (double)avail;
        r->frac_pos = 0.0;
    }

    bool do_crossfade = false;
    float xfade_buf[64];
    size_t xfade_len = 0;

    if (avail > (uint64_t)max_s) {
        xfade_len = (frames < 64) ? frames : 64;
        for (size_t i = 0; i < xfade_len; i++) {
            xfade_buf[i] = r->buf[(rd + i) & LOWMIC_RING_MASK];
        }
        rd = w - target;
        avail = target;
        r->frac_pos = 0.0;
        r->avg_fill = (double)target;
        do_crossfade = true;
        atomic_fetch_add_explicit(&r->overflows, 1, memory_order_relaxed);
    }

    r->avg_fill = r->avg_fill * 0.96 + (double)avail * 0.04;

    double base_step = (double)in_rate / (double)out_rate;
    double err = r->avg_fill - (double)target;
    double deadband = (double)target * 0.12;
    if (deadband < 64.0) deadband = 64.0;

    double adj = 0.0;
    if (err > deadband) {
        adj = (err - deadband) * 0.000004;
        if (adj > 0.0035) adj = 0.0035;
    } else if (err < -deadband) {
        adj = (err + deadband) * 0.000004;
        if (adj < -0.0035) adj = -0.0035;
    }

    double step = base_step * (1.0 + adj);

    const float attack_coeff = 1.0f - expf(-1.0f / (0.003f * (float)out_rate));
    const float release_coeff = 1.0f - expf(-1.0f / (0.080f * (float)out_rate));

    size_t produced = 0;
    double pos = r->frac_pos;

    while (produced < frames) {
        uint64_t idx = (uint64_t)pos;
        if (idx + 1 >= avail) {
            if (!r->in_underrun) {
                atomic_fetch_add_explicit(&r->underruns, 1, memory_order_relaxed);
                r->in_underrun = true;
            }
            float start_val = r->last_sample;
            size_t rem = frames - produced;
            size_t fade_n = (rem < 32) ? rem : 32;
            for (size_t k = 0; k < fade_n; k++) {
                float t = 1.0f - ((float)(k + 1) / (float)fade_n);
                out[produced + k] = start_val * t;
            }
            if (rem > fade_n) {
                memset(&out[produced + fade_n], 0, (rem - fade_n) * sizeof(float));
            }
            r->last_sample = 0.0f;
            r->primed = false;
            rd += avail;
            r->frac_pos = 0.0;
            atomic_store_explicit(&r->read_pos, rd, memory_order_release);
            mix_overlays(r, out, frames);
            return;
        }

        double frac = pos - (double)idx;
        float s0 = r->buf[(rd + idx) & LOWMIC_RING_MASK];
        float s1 = r->buf[(rd + idx + 1) & LOWMIC_RING_MASK];
        float s = s0 + (s1 - s0) * (float)frac;

        if (do_crossfade && produced < xfade_len) {
            float alpha = (float)produced / (float)xfade_len;
            s = xfade_buf[produced] * (1.0f - alpha) + s * alpha;
        }

        if (gate_thresh > 0.0f) {
            float target_env = (fabsf(s) >= gate_thresh) ? 1.0f : 0.0f;
            float coeff = (target_env > r->gate_env) ? attack_coeff : release_coeff;
            r->gate_env += (target_env - r->gate_env) * coeff;
            s *= r->gate_env;
        } else {
            r->gate_env = 1.0f;
        }

        out[produced] = s;
        r->last_sample = s;
        produced++;
        pos += step;
    }

    uint64_t consumed = (uint64_t)pos;
    r->frac_pos = pos - (double)consumed;
    rd += consumed;
    if (rd > w) rd = w;
    atomic_store_explicit(&r->read_pos, rd, memory_order_release);

    mix_overlays(r, out, frames);
}

float lowmic_ring_latency_ms(const lowmic_ring_t *r) {
    uint32_t rate = atomic_load_explicit(&r->in_rate, memory_order_relaxed);
    if (rate == 0) rate = 48000;
    uint64_t w = atomic_load_explicit(&r->write_pos, memory_order_acquire);
    uint64_t rd = atomic_load_explicit(&r->read_pos, memory_order_acquire);
    uint64_t avail = (w > rd) ? (w - rd) : 0;
    return (float)((double)avail * 1000.0 / (double)rate);
}

int lowmic_ring_is_pw_active(const lowmic_ring_t *r) {
    int64_t last_pull = atomic_load_explicit(&r->last_pull_ns, memory_order_relaxed);
    if (last_pull == 0) return 0;
    return (monotonic_ns() - last_pull) < 200000000LL ? 1 : 0;
}

void lowmic_ring_get_stats(const lowmic_ring_t *r, lowmic_stats_t *out) {
    if (!r || !out) return;
    out->buf_ms = lowmic_ring_latency_ms(r);
    out->peak = atomic_load_explicit(&r->peak_level, memory_order_relaxed);
    out->rms = atomic_load_explicit(&r->rms_level, memory_order_relaxed);
    out->underruns = atomic_load_explicit(&r->underruns, memory_order_relaxed);
    out->overflows = atomic_load_explicit(&r->overflows, memory_order_relaxed);
    out->total_in_samples = atomic_load_explicit(&r->total_in_samples, memory_order_relaxed);
    out->tts_queued_samples = lowmic_ring_tts_queued(r);
    out->media_queued_samples = lowmic_ring_media_queued(r);
    out->pw_active = lowmic_ring_is_pw_active(r);
}
