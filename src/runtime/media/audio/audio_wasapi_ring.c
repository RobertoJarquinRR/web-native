/*
 * audio_wasapi_ring.c - the sink's 200 ms device-format ring (E5b).
 *
 * Pure byte copies in frames, plus the gain and silence fill used by the
 * render thread. The sink owns the critical section; these helpers are
 * lock-free and must be called with it held (read/write) or on the render
 * thread after the copy (gain/silence).
 */
#include <string.h>

#include "audio_wasapi_internal.h"

int32_t wn_wasapi_ring_write(WnWasapiRing *ring, const unsigned char *bytes,
                             int32_t frames, int32_t frame_bytes)
{
    int32_t first;
    int32_t tail;
    if (ring == NULL || bytes == NULL || frames <= 0 ||
        frames > ring->capacity) {
        return 0;
    }
    first = ring->capacity - (ring->head + ring->count) % ring->capacity;
    if (first > frames) {
        first = frames;
    }
    tail = (ring->head + ring->count) % ring->capacity;
    memcpy(ring->data + (size_t)tail * (size_t)frame_bytes, bytes,
           (size_t)first * (size_t)frame_bytes);
    if (frames > first) {
        memcpy(ring->data, bytes + (size_t)first * (size_t)frame_bytes,
               (size_t)(frames - first) * (size_t)frame_bytes);
    }
    ring->count += frames;
    return frames;
}

int32_t wn_wasapi_ring_read(WnWasapiRing *ring, unsigned char *bytes,
                            int32_t frames, int32_t frame_bytes)
{
    int32_t first;
    if (ring == NULL || bytes == NULL || frames <= 0) {
        return 0;
    }
    if (frames > ring->count) {
        frames = ring->count;
    }
    first = ring->capacity - ring->head;
    if (first > frames) {
        first = frames;
    }
    memcpy(bytes, ring->data + (size_t)ring->head * (size_t)frame_bytes,
           (size_t)first * (size_t)frame_bytes);
    if (frames > first) {
        memcpy(bytes + (size_t)first * (size_t)frame_bytes, ring->data,
               (size_t)(frames - first) * (size_t)frame_bytes);
    }
    ring->head = (ring->head + frames) % ring->capacity;
    ring->count -= frames;
    return frames;
}

void wn_wasapi_apply_gain(unsigned char *data, UINT32 frames, int32_t channels,
                          int is_float, float gain)
{
    UINT32 i;
    UINT32 samples = frames * (UINT32)channels;
    if (data == NULL || gain >= 0.999f) {
        return;
    }
    if (is_float) {
        float *f = (float *)(void *)data;
        for (i = 0; i < samples; ++i) {
            f[i] *= gain;
        }
    } else {
        int16_t *pcm = (int16_t *)(void *)data;
        for (i = 0; i < samples; ++i) {
            float v = (float)pcm[i] * gain;
            pcm[i] = (int16_t)(v >= 0.0f ? v + 0.5f : v - 0.5f);
        }
    }
}

void wn_wasapi_silence(unsigned char *data, UINT32 frames, int32_t channels,
                       int32_t bytes_per_sample)
{
    if (data == NULL) {
        return;
    }
    memset(data, 0, (size_t)frames * (size_t)channels *
                        (size_t)bytes_per_sample);
}
