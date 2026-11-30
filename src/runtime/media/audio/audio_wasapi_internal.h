/*
 * audio_wasapi_internal.h - device-change notification client (E5b).
 *
 * Kept in its own unit so audio_wasapi.c stays under the file-size cap and
 * the COM callback object never sees the sink internals: a single on_lost
 * callback is all the sink exposes.
 */
#ifndef WN_MEDIA_AUDIO_WASAPI_INTERNAL_H
#define WN_MEDIA_AUDIO_WASAPI_INTERNAL_H

#if defined(_WIN32)

#include <windows.h>

#include <mmdeviceapi.h>
#include <propidl.h>
#include <stdint.h>

typedef struct WnWasapiNotify WnWasapiNotify;

/* SPSC byte ring in device-frame units. The caller owns the lock. */
typedef struct {
    unsigned char *data;
    int32_t capacity;   /* frames per channel */
    int32_t head;
    int32_t count;
} WnWasapiRing;

int32_t wn_wasapi_ring_write(WnWasapiRing *ring, const unsigned char *bytes,
                             int32_t frames, int32_t frame_bytes);
int32_t wn_wasapi_ring_read(WnWasapiRing *ring, unsigned char *bytes,
                            int32_t frames, int32_t frame_bytes);
/* Applies gain and writes silence in the device mix format. */
void wn_wasapi_apply_gain(unsigned char *data, UINT32 frames, int32_t channels,
                          int is_float, float gain);
void wn_wasapi_silence(unsigned char *data, UINT32 frames, int32_t channels,
                       int32_t bytes_per_sample);

WnWasapiNotify *wn_wasapi_notify_create(void (*on_lost)(void *context),
                                        void *context);
/* Unregisters from the enumerator (if registered) and frees the object. */
void wn_wasapi_notify_destroy(WnWasapiNotify *notify,
                              IMMDeviceEnumerator *enumerator);
int wn_wasapi_notify_register(WnWasapiNotify *notify,
                              IMMDeviceEnumerator *enumerator);
void wn_wasapi_notify_unregister(WnWasapiNotify *notify,
                                 IMMDeviceEnumerator *enumerator);

#endif /* _WIN32 */

#endif /* WN_MEDIA_AUDIO_WASAPI_INTERNAL_H */
