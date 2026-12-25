#ifndef LOWMIC_PIPEWIRE_H
#define LOWMIC_PIPEWIRE_H

#include "ringbuf.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct lowmic_pw lowmic_pw_t;

/* Creates and connects a native PipeWire Audio/Source virtual microphone.
 * Returns NULL on failure and writes a human-readable error into err_buf. */
lowmic_pw_t *lowmic_pw_start(lowmic_ring_t *ring,
                             const char *node_name,
                             const char *node_desc,
                             uint32_t sample_rate,
                             uint32_t quantum,
                             char *err_buf,
                             size_t err_cap);

/* Stops the PipeWire thread loop and destroys the virtual microphone cleanly. */
void lowmic_pw_stop(lowmic_pw_t *pw);

/* Returns 1 if stream is currently streaming or paused (healthy), 0 if errored/unconnected. */
int lowmic_pw_is_healthy(const lowmic_pw_t *pw);

#ifdef __cplusplus
}
#endif

#endif /* LOWMIC_PIPEWIRE_H */
