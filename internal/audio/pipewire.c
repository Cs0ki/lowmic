#include "pipewire.h"

#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
#include <spa/param/audio/raw.h>
#include <spa/pod/builder.h>

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct lowmic_pw {
    struct pw_thread_loop *loop;
    struct pw_stream      *stream;
    lowmic_ring_t         *ring;
    uint32_t               sample_rate;
    uint32_t               quantum;
    _Atomic int            healthy;
    _Atomic int            state_ready;
    _Atomic int            start_err;
    char                   err_msg[256];
};

static void on_state_changed(void *userdata,
                             enum pw_stream_state old,
                             enum pw_stream_state state,
                             const char *error) {
    (void)old;
    struct lowmic_pw *pw = (struct lowmic_pw *)userdata;

    if (state == PW_STREAM_STATE_ERROR) {
        atomic_store(&pw->healthy, 0);
        atomic_store(&pw->start_err, 1);
        if (error) {
            snprintf(pw->err_msg, sizeof(pw->err_msg), "PipeWire stream error: %s", error);
        } else {
            snprintf(pw->err_msg, sizeof(pw->err_msg), "PipeWire stream entered error state");
        }
        atomic_store(&pw->state_ready, 1);
        pw_thread_loop_signal(pw->loop, false);
    } else if (state == PW_STREAM_STATE_PAUSED || state == PW_STREAM_STATE_STREAMING) {
        atomic_store(&pw->healthy, 1);
        atomic_store(&pw->state_ready, 1);
        pw_thread_loop_signal(pw->loop, false);
    } else if (state == PW_STREAM_STATE_UNCONNECTED) {
        atomic_store(&pw->healthy, 0);
    }
}

static void on_process(void *userdata) {
    struct lowmic_pw *pw = (struct lowmic_pw *)userdata;
    struct pw_buffer *b = pw_stream_dequeue_buffer(pw->stream);
    if (b == NULL) {
        return;
    }

    struct spa_buffer *buf = b->buffer;
    float *dst = (float *)buf->datas[0].data;
    if (dst == NULL) {
        pw_stream_queue_buffer(pw->stream, b);
        return;
    }

    uint32_t max_frames = buf->datas[0].maxsize / sizeof(float);
    uint32_t n_frames = max_frames;

    /* Respect PipeWire's requested quantum size when provided */
    if (b->requested > 0 && b->requested < n_frames) {
        n_frames = (uint32_t)b->requested;
    } else if (pw->quantum > 0 && pw->quantum < n_frames) {
        n_frames = pw->quantum;
    }

    lowmic_ring_pull_f32(pw->ring, dst, n_frames);

    buf->datas[0].chunk->offset = 0;
    buf->datas[0].chunk->stride = sizeof(float);
    buf->datas[0].chunk->size = n_frames * sizeof(float);

    pw_stream_queue_buffer(pw->stream, b);
}

static const struct pw_stream_events stream_events = {
    PW_VERSION_STREAM_EVENTS,
    .state_changed = on_state_changed,
    .process = on_process,
};

lowmic_pw_t *lowmic_pw_start(lowmic_ring_t *ring,
                             const char *node_name,
                             const char *node_desc,
                             uint32_t sample_rate,
                             uint32_t quantum,
                             char *err_buf,
                             size_t err_cap) {
    static _Atomic int pw_inited = 0;
    if (!atomic_exchange(&pw_inited, 1)) {
        pw_init(NULL, NULL);
    }

    struct lowmic_pw *pw = (struct lowmic_pw *)calloc(1, sizeof(*pw));
    if (!pw) {
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "out of memory");
        return NULL;
    }

    pw->ring = ring;
    pw->sample_rate = sample_rate ? sample_rate : 48000;
    pw->quantum = quantum ? quantum : 256;

    pw->loop = pw_thread_loop_new("lowmic-pipewire", NULL);
    if (!pw->loop) {
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "failed to create PipeWire thread loop");
        free(pw);
        return NULL;
    }

    char latency_str[64];
    snprintf(latency_str, sizeof(latency_str), "%u/%u", pw->quantum, pw->sample_rate);

    struct pw_properties *props = pw_properties_new(
        PW_KEY_MEDIA_TYPE, "Audio",
        PW_KEY_MEDIA_CATEGORY, "Capture",
        PW_KEY_MEDIA_ROLE, "Communication",
        PW_KEY_MEDIA_CLASS, "Audio/Source",
        PW_KEY_NODE_NAME, node_name ? node_name : "lowmic_virtual_mic",
        PW_KEY_NODE_DESCRIPTION, node_desc ? node_desc : "LowMic Virtual Microphone",
        PW_KEY_NODE_NICK, "LowMic",
        PW_KEY_NODE_LATENCY, latency_str,
        PW_KEY_AUDIO_CHANNELS, "1",
        "audio.position", "MONO",
        NULL);

    pw_thread_loop_lock(pw->loop);

    pw->stream = pw_stream_new_simple(
        pw_thread_loop_get_loop(pw->loop),
        node_desc ? node_desc : "LowMic Virtual Microphone",
        props,
        &stream_events,
        pw);

    if (!pw->stream) {
        pw_thread_loop_unlock(pw->loop);
        pw_thread_loop_destroy(pw->loop);
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "failed to create PipeWire stream (is PipeWire running?)");
        free(pw);
        return NULL;
    }

    uint8_t pod_buf[1024];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(pod_buf, sizeof(pod_buf));
    const struct spa_pod *params[1];

    struct spa_audio_info_raw audio_info = {0};
    audio_info.format = SPA_AUDIO_FORMAT_F32;
    audio_info.channels = 1;
    audio_info.rate = pw->sample_rate;
    audio_info.position[0] = SPA_AUDIO_CHANNEL_MONO;

    params[0] = spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat, &audio_info);

    int res = pw_stream_connect(
        pw->stream,
        PW_DIRECTION_OUTPUT,
        PW_ID_ANY,
        PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS,
        params,
        1);

    if (res < 0) {
        pw_stream_destroy(pw->stream);
        pw_thread_loop_unlock(pw->loop);
        pw_thread_loop_destroy(pw->loop);
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "pw_stream_connect failed: %s", strerror(-res));
        free(pw);
        return NULL;
    }

    if (pw_thread_loop_start(pw->loop) < 0) {
        pw_stream_destroy(pw->stream);
        pw_thread_loop_unlock(pw->loop);
        pw_thread_loop_destroy(pw->loop);
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "failed to start PipeWire thread loop");
        free(pw);
        return NULL;
    }

    /* Wait up to 2 seconds for PipeWire to confirm connection */
    struct timespec abstime;
    pw_thread_loop_get_time(pw->loop, &abstime, 2 * SPA_NSEC_PER_SEC);
    while (!atomic_load(&pw->state_ready)) {
        if (pw_thread_loop_timed_wait_full(pw->loop, &abstime) != 0) {
            break;
        }
    }

    int err = atomic_load(&pw->start_err);
    int ok = atomic_load(&pw->healthy);
    char local_err[256];
    strncpy(local_err, pw->err_msg, sizeof(local_err) - 1);
    local_err[sizeof(local_err) - 1] = '\0';

    pw_thread_loop_unlock(pw->loop);

    if (err || !ok) {
        lowmic_pw_stop(pw);
        if (err_buf && err_cap) {
            if (local_err[0] != '\0') {
                snprintf(err_buf, err_cap, "%s", local_err);
            } else {
                snprintf(err_buf, err_cap, "timed out connecting to PipeWire daemon");
            }
        }
        return NULL;
    }

    return pw;
}

void lowmic_pw_stop(lowmic_pw_t *pw) {
    if (!pw) return;
    if (pw->loop) {
        pw_thread_loop_stop(pw->loop);
        if (pw->stream) {
            pw_stream_destroy(pw->stream);
            pw->stream = NULL;
        }
        pw_thread_loop_destroy(pw->loop);
        pw->loop = NULL;
    }
    free(pw);
}

int lowmic_pw_is_healthy(const lowmic_pw_t *pw) {
    if (!pw) return 0;
    return atomic_load(&pw->healthy);
}
