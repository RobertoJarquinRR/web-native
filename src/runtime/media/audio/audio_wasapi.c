/*
 * audio_wasapi.c - WASAPI shared-mode, event-driven audio sink (E5b).
 *
 * One sink instance per media session. The device is opened in the engine mix
 * format (GetMixFormat), with the shared-mode engine period (typically 10 ms
 * at 48 kHz; the measured buffer/latency are reported by the open log and by
 * wn_core_media_audio_info). A render thread waits on the WASAPI event, copies
 * from a 200 ms ring into the device buffer and applies the current gain.
 * write() blocks the media thread while the ring is full, never the UI.
 *
 * Device changes: an IMMNotificationClient sets a lost flag; the render loop
 * also turns AUDCLNT_E_DEVICE_INVALIDATED into the same flag. The session
 * closes and reopens the sink (bounded retries) and emits AUDIO_DEVICE_LOST /
 * AUDIO_DEVICE_RESTORED from the UI thread.
 *
 * Only ole32 is required: the COM GUIDs used here are the documented WASAPI
 * constants, declared locally so no extra import library is linked.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "audio_internal.h"
#include "audio_wasapi.h"
#include "audio_wasapi_internal.h"

#if !defined(_WIN32)
const wn_audio_backend *wn_media_audio_wasapi_backend(void)
{
    return NULL;
}
#else

#include <windows.h>

#include <audioclient.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <propidl.h>

/* Documented COM identifiers (mmdeviceapi.h/audioclient.h), declared locally
 * to avoid pulling GUID symbols from uuid.lib/mmdevapi.lib. */
static const GUID wn_clsid_mmdevice_enumerator = {
    0xBCDE0395, 0xE52F, 0x467C,
    { 0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E }
};
static const GUID wn_iid_mmdevice_enumerator = {
    0xA95664D2, 0x9614, 0x4F35,
    { 0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6 }
};
static const GUID wn_iid_audio_client = {
    0x1CB9AD4C, 0xDBFA, 0x4C32,
    { 0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2 }
};
static const GUID wn_iid_audio_render_client = {
    0xF294ACFC, 0x3146, 0x4483,
    { 0xA7, 0xBF, 0xAD, 0xDC, 0xA7, 0xC2, 0x60, 0xE2 }
};
static const GUID wn_iid_audio_clock = {
    0xCD63314F, 0x3FBA, 0x4A1B,
    { 0x81, 0x2C, 0xEF, 0x96, 0x35, 0x87, 0x28, 0xE7 }
};
static const GUID wn_ks_subtype_float = {
    0x00000003, 0x0000, 0x0010,
    { 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 }
};
static const GUID wn_ks_subtype_pcm = {
    0x00000001, 0x0000, 0x0010,
    { 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 }
};

typedef struct WnWasapiSink WnWasapiSink;

struct WnWasapiSink {
    const wn_audio_sink_ops *ops;
    int com_owned;
    IMMDeviceEnumerator *enumerator;
    IMMDevice *device;
    IAudioClient *client;
    IAudioRenderClient *render;
    IAudioClock *clock;
    WAVEFORMATEX *mix;
    HANDLE event;
    HANDLE thread;
    CRITICAL_SECTION lock;
    CONDITION_VARIABLE cond;
    WnWasapiNotify *notify;

    volatile LONG stop;
    volatile LONG lost;
    volatile LONG state;
    volatile LONG paused;
    volatile LONG pause_hint;
    volatile LONG pause_dirty;
    volatile LONG flush_request;
    volatile LONG gain_bits;
    /* The audible clock is sampled on the render thread (the COM owner) and
     * read by the UI as a plain atomic. COM interfaces must not cross
     * apartments: an STA UI thread never calls GetPosition. */
    volatile LONGLONG clock_cache;

    int32_t rate;
    int32_t channels;
    int32_t bytes_per_sample;
    int32_t is_float;
    uint32_t mask;
    UINT32 buffer_frames;
    int64_t latency_us;

    WnWasapiRing ring;

    UINT64 anchor_pos;
    UINT64 clock_freq;
    int64_t anchor_pts_us;
    volatile LONG anchor_valid;
    int32_t underruns;
};

static float gain_load(WnWasapiSink *s)
{
    LONG bits = InterlockedCompareExchange(&s->gain_bits, 0, 0);
    float value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

static void gain_store(WnWasapiSink *s, float value)
{
    LONG bits;
    memcpy(&bits, &value, sizeof(bits));
    InterlockedExchange(&s->gain_bits, bits);
}

static void wasapi_mark_lost(WnWasapiSink *s)
{
    InterlockedExchange(&s->lost, 1);
    InterlockedExchange(&s->state, (LONG)WN_AUDIO_SINK_DEVICE_LOST);
}

static void wasapi_notify_lost(void *context)
{
    if (context != NULL) {
        wasapi_mark_lost((WnWasapiSink *)context);
    }
}

static void wasapi_update_clock(WnWasapiSink *s)
{
    UINT64 position = 0;
    int64_t value;
    if (s->clock == NULL ||
        !InterlockedCompareExchange(&s->anchor_valid, 1, 1)) {
        return;
    }
    if (FAILED(s->clock->lpVtbl->GetPosition(s->clock, &position, NULL))) {
        return;
    }
    if (position < s->anchor_pos) {
        position = s->anchor_pos;
    }
    value = s->anchor_pts_us +
            (int64_t)((position - s->anchor_pos) * 1000000u / s->clock_freq);
    InterlockedExchange64(&s->clock_cache, (LONGLONG)value);
}

/* Applies pending control requests on the render thread (the COM owner). */
static void wasapi_apply_controls(WnWasapiSink *s)
{
    if (InterlockedExchange(&s->flush_request, 0)) {
        LONG paused = InterlockedCompareExchange(&s->paused, 0, 0);
        (void)s->client->lpVtbl->Stop(s->client);
        (void)s->client->lpVtbl->Reset(s->client);
        EnterCriticalSection(&s->lock);
        s->ring.count = 0;
        s->ring.head = 0;
        InterlockedExchange(&s->anchor_valid, 0);
        WakeAllConditionVariable(&s->cond);
        LeaveCriticalSection(&s->lock);
        InterlockedExchange64(&s->clock_cache, -1);
        if (!paused) {
            (void)s->client->lpVtbl->Start(s->client);
        }
    }
    if (InterlockedExchange(&s->pause_dirty, 0)) {
        LONG paused = InterlockedCompareExchange(&s->pause_hint, 0, 0);
        if (paused) {
            (void)s->client->lpVtbl->Stop(s->client);
        } else {
            (void)s->client->lpVtbl->Start(s->client);
        }
        InterlockedExchange(&s->paused, paused);
        if (paused) {
            wasapi_update_clock(s);
        }
    }
}

static int wasapi_render_once(WnWasapiSink *s)
{
    UINT32 padding = 0;
    UINT32 available;
    BYTE *data = NULL;
    int32_t frames;
    int32_t copied = 0;
    HRESULT hr;

    if (s->client == NULL || s->render == NULL) {
        return -1;
    }
    hr = s->client->lpVtbl->GetCurrentPadding(s->client, &padding);
    if (FAILED(hr)) {
        return -1;
    }
    if (padding >= s->buffer_frames) {
        return 0;
    }
    available = s->buffer_frames - padding;
    hr = s->render->lpVtbl->GetBuffer(s->render, available, &data);
    if (FAILED(hr) || data == NULL) {
        return -1;
    }
    EnterCriticalSection(&s->lock);
    frames = s->ring.count < (int32_t)available ? s->ring.count
                                                : (int32_t)available;
    if (frames > 0) {
        copied = wn_wasapi_ring_read(&s->ring, data, frames,
                                     s->channels * s->bytes_per_sample);
    }
    if (s->ring.count < (int32_t)available && copied == 0) {
        s->underruns += 1;
    }
    WakeAllConditionVariable(&s->cond);
    LeaveCriticalSection(&s->lock);
    if (copied < (int32_t)available) {
        wn_wasapi_silence(data + (size_t)copied * (size_t)s->channels *
                                     (size_t)s->bytes_per_sample,
                          available - (UINT32)copied, s->channels,
                          s->bytes_per_sample);
    }
    wn_wasapi_apply_gain(data, available, s->channels, s->is_float,
                         gain_load(s));
    hr = s->render->lpVtbl->ReleaseBuffer(s->render, available, 0);
    if (FAILED(hr)) {
        return -1;
    }
    return 0;
}

static DWORD WINAPI wasapi_thread_main(LPVOID argument)
{
    WnWasapiSink *s = (WnWasapiSink *)argument;
    HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    int com = SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE;
    for (;;) {
        DWORD wait;
        if (InterlockedCompareExchange(&s->stop, 1, 1)) {
            break;
        }
        if (InterlockedCompareExchange(&s->lost, 1, 1)) {
            break;
        }
        wasapi_apply_controls(s);
        wait = WaitForSingleObject(s->event, 100);
        if (wait == WAIT_OBJECT_0) {
            if (InterlockedCompareExchange(&s->paused, 0, 0) == 0) {
                if (wasapi_render_once(s) != 0) {
                    wasapi_mark_lost(s);
                    break;
                }
            }
            wasapi_update_clock(s);
        }
    }
    if (com) {
        CoUninitialize();
    }
    return 0;
}

/* ------------------------------------------------------------- sink ops */

static int wasapi_open(void *context, int32_t sample_rate, int32_t channels,
                       uint32_t sample_format, uint32_t channel_mask)
{
    WnWasapiSink *s = (WnWasapiSink *)context;
    HRESULT hr;
    WAVEFORMATEX *mix = NULL;
    int32_t bytes_per_sample = 0;
    int32_t is_float = 0;
    UINT32 buffer_frames = 0;
    REFERENCE_TIME latency = 0;
    int32_t ring_capacity;

    (void)sample_rate;
    (void)channels;
    (void)sample_format;
    (void)channel_mask;
    if (s == NULL) {
        return -1;
    }
    hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (SUCCEEDED(hr)) {
        s->com_owned = 1;
    } else if (hr != RPC_E_CHANGED_MODE) {
        return -1;
    }
    hr = CoCreateInstance(&wn_clsid_mmdevice_enumerator, NULL, CLSCTX_ALL,
                          &wn_iid_mmdevice_enumerator,
                          (void **)&s->enumerator);
    if (FAILED(hr) || s->enumerator == NULL) {
        goto fail;
    }
    hr = s->enumerator->lpVtbl->GetDefaultAudioEndpoint(
        s->enumerator, eRender, eConsole, &s->device);
    if (FAILED(hr) || s->device == NULL) {
        goto fail;
    }
    hr = s->device->lpVtbl->Activate(s->device, &wn_iid_audio_client,
                                     CLSCTX_ALL, NULL, (void **)&s->client);
    if (FAILED(hr) || s->client == NULL) {
        goto fail;
    }
    hr = s->client->lpVtbl->GetMixFormat(s->client, &mix);
    if (FAILED(hr) || mix == NULL) {
        goto fail;
    }
    s->rate = (int32_t)mix->nSamplesPerSec;
    s->channels = (int32_t)mix->nChannels;
    s->mask = 0;
    if (mix->wFormatTag == WAVE_FORMAT_IEEE_FLOAT &&
        mix->wBitsPerSample == 32) {
        is_float = 1;
        bytes_per_sample = 4;
    } else if (mix->wFormatTag == WAVE_FORMAT_PCM &&
               mix->wBitsPerSample == 16) {
        is_float = 0;
        bytes_per_sample = 2;
    } else if (mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
               mix->cbSize >= sizeof(WAVEFORMATEXTENSIBLE) -
                                 sizeof(WAVEFORMATEX)) {
        WAVEFORMATEXTENSIBLE *ext = (WAVEFORMATEXTENSIBLE *)(void *)mix;
        s->mask = ext->dwChannelMask;
        if (IsEqualGUID(&ext->SubFormat, &wn_ks_subtype_float) &&
            mix->wBitsPerSample == 32) {
            is_float = 1;
            bytes_per_sample = 4;
        } else if (IsEqualGUID(&ext->SubFormat, &wn_ks_subtype_pcm) &&
                   mix->wBitsPerSample == 16) {
            is_float = 0;
            bytes_per_sample = 2;
        }
    }
    if (s->rate < 8000 || s->channels < 1 || s->channels > 8 ||
        bytes_per_sample == 0) {
        CoTaskMemFree(mix);
        goto fail;
    }
    s->mix = mix;
    s->bytes_per_sample = bytes_per_sample;
    s->is_float = is_float;
    s->event = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (s->event == NULL) {
        goto fail;
    }
    /* Shared mode with the engine default period (typically 10 ms). The
     * event callback flag makes the render loop wait instead of polling. */
    hr = s->client->lpVtbl->Initialize(
        s->client, AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
        0, 0, mix, NULL);
    if (FAILED(hr)) {
        goto fail;
    }
    hr = s->client->lpVtbl->SetEventHandle(s->client, s->event);
    if (FAILED(hr)) {
        goto fail;
    }
    hr = s->client->lpVtbl->GetBufferSize(s->client, &buffer_frames);
    if (FAILED(hr) || buffer_frames == 0) {
        goto fail;
    }
    s->buffer_frames = buffer_frames;
    hr = s->client->lpVtbl->GetService(s->client, &wn_iid_audio_render_client,
                                       (void **)&s->render);
    if (FAILED(hr) || s->render == NULL) {
        goto fail;
    }
    hr = s->client->lpVtbl->GetService(s->client, &wn_iid_audio_clock,
                                       (void **)&s->clock);
    if (FAILED(hr) || s->clock == NULL) {
        goto fail;
    }
    (void)s->clock->lpVtbl->GetFrequency(s->clock, &s->clock_freq);
    if (s->clock_freq == 0) {
        s->clock_freq = (UINT64)s->rate;
    }
    if (SUCCEEDED(s->client->lpVtbl->GetStreamLatency(s->client, &latency)) &&
        latency > 0) {
        s->latency_us = (int64_t)(latency / 10);
    } else {
        s->latency_us = (int64_t)buffer_frames * 1000000 / s->rate;
    }
    ring_capacity = s->rate / 5; /* 200 ms */
    if (ring_capacity < 2048) {
        ring_capacity = 2048;
    }
    if (ring_capacity > 65536) {
        ring_capacity = 65536;
    }
    s->ring.data = (unsigned char *)calloc(
        (size_t)ring_capacity * (size_t)s->channels *
            (size_t)s->bytes_per_sample,
        1);
    if (s->ring.data == NULL) {
        goto fail;
    }
    s->ring.capacity = ring_capacity;
    s->ring.head = 0;
    s->ring.count = 0;
    s->anchor_valid = 0;
    InterlockedExchange64(&s->clock_cache, -1);
    s->notify = wn_wasapi_notify_create(wasapi_notify_lost, s);
    if (s->notify != NULL &&
        wn_wasapi_notify_register(s->notify, s->enumerator) != 0) {
        wn_wasapi_notify_destroy(s->notify, s->enumerator);
        s->notify = NULL;
    }
    s->thread = CreateThread(NULL, 0, wasapi_thread_main, s, 0, NULL);
    if (s->thread == NULL) {
        goto fail;
    }
    InterlockedExchange(&s->stop, 0);
    InterlockedExchange(&s->lost, 0);
    InterlockedExchange(&s->state, (LONG)WN_AUDIO_SINK_OK);
    /* Not started here: the session's pause(0) request starts the device on
     * the render thread, so no COM call ever comes from the UI thread. */
    InterlockedExchange(&s->paused, 1);
    InterlockedExchange(&s->pause_hint, 1);
    InterlockedExchange(&s->pause_dirty, 0);
    return 0;

fail:
    {
        DWORD wait;
        InterlockedExchange(&s->stop, 1);
        if (s->event != NULL) {
            SetEvent(s->event);
        }
        if (s->thread != NULL) {
            wait = WaitForSingleObject(s->thread, 2000);
            (void)wait;
            CloseHandle(s->thread);
            s->thread = NULL;
        }
    }
    if (s->notify != NULL) {
        wn_wasapi_notify_destroy(s->notify, s->enumerator);
        s->notify = NULL;
    }
    if (s->client != NULL) {
        (void)s->client->lpVtbl->Stop(s->client);
    }
    if (s->clock != NULL) {
        s->clock->lpVtbl->Release(s->clock);
        s->clock = NULL;
    }
    if (s->render != NULL) {
        s->render->lpVtbl->Release(s->render);
        s->render = NULL;
    }
    if (s->client != NULL) {
        s->client->lpVtbl->Release(s->client);
        s->client = NULL;
    }
    if (s->device != NULL) {
        s->device->lpVtbl->Release(s->device);
        s->device = NULL;
    }
    if (s->enumerator != NULL) {
        s->enumerator->lpVtbl->Release(s->enumerator);
        s->enumerator = NULL;
    }
    if (s->mix != NULL) {
        CoTaskMemFree(s->mix);
        s->mix = NULL;
    }
    if (s->event != NULL) {
        CloseHandle(s->event);
        s->event = NULL;
    }
    free(s->ring.data);
    s->ring.data = NULL;
    s->ring.capacity = 0;
    if (s->com_owned) {
        CoUninitialize();
        s->com_owned = 0;
    }
    return -1;
}

static void wasapi_format(void *context, int32_t *rate, int32_t *channels,
                          uint32_t *sample_format, uint32_t *channel_mask)
{
    WnWasapiSink *s = (WnWasapiSink *)context;
    if (rate != NULL) {
        *rate = s != NULL ? s->rate : 0;
    }
    if (channels != NULL) {
        *channels = s != NULL ? s->channels : 0;
    }
    if (sample_format != NULL) {
        *sample_format = WN_SAMPLE_F32;
    }
    if (channel_mask != NULL) {
        *channel_mask = s != NULL ? s->mask : 0;
    }
}

static int wasapi_write(void *context, const wn_audio_frame *frame)
{
    WnWasapiSink *s = (WnWasapiSink *)context;
    const unsigned char *bytes;
    int32_t frames;
    if (s == NULL || frame == NULL || frame->data == NULL ||
        frame->frame_count <= 0 || s->ring.data == NULL) {
        return -1;
    }
    if (frame->sample_format != WN_SAMPLE_F32 ||
        frame->sample_rate != s->rate || frame->channels != s->channels) {
        return -1;
    }
    frames = frame->frame_count;
    if (frames > s->ring.capacity) {
        return 0;
    }
    if (InterlockedCompareExchange(&s->pause_hint, 0, 0)) {
        return 0; /* paused: drop instead of blocking the media thread */
    }
    bytes = (const unsigned char *)frame->data;
    EnterCriticalSection(&s->lock);
    while (s->ring.count + frames > s->ring.capacity) {
        if (InterlockedCompareExchange(&s->stop, 1, 1) ||
            InterlockedCompareExchange(&s->lost, 1, 1)) {
            LeaveCriticalSection(&s->lock);
            return -1;
        }
        SleepConditionVariableCS(&s->cond, &s->lock, 50);
    }
    if (s->ring.count + frames > s->ring.capacity) {
        LeaveCriticalSection(&s->lock);
        return 0;
    }
    wn_wasapi_ring_write(&s->ring, bytes, frames,
                         s->channels * s->bytes_per_sample);
    if (!InterlockedCompareExchange(&s->anchor_valid, 1, 1)) {
        UINT64 position = 0;
        if (s->clock != NULL) {
            (void)s->clock->lpVtbl->GetPosition(s->clock, &position, NULL);
        }
        s->anchor_pos = position;
        s->anchor_pts_us = frame->pts_us;
        InterlockedExchange(&s->anchor_valid, 1);
        InterlockedExchange64(&s->clock_cache, (LONGLONG)frame->pts_us);
    }
    LeaveCriticalSection(&s->lock);
    return 0;
}

static int wasapi_pause(void *context, int paused)
{
    WnWasapiSink *s = (WnWasapiSink *)context;
    if (s == NULL) {
        return -1;
    }
    /* Any thread may call this: only atomics. The render thread performs the
     * actual Stop/Start, so a UI apartment never touches the COM client. */
    InterlockedExchange(&s->pause_hint, paused ? 1 : 0);
    InterlockedExchange(&s->pause_dirty, 1);
    if (s->event != NULL) {
        SetEvent(s->event);
    }
    return 0;
}

static int wasapi_flush(void *context)
{
    WnWasapiSink *s = (WnWasapiSink *)context;
    if (s == NULL) {
        return -1;
    }
    /* See pause(): the render thread owns Stop/Reset/Start. */
    InterlockedExchange(&s->flush_request, 1);
    if (s->event != NULL) {
        SetEvent(s->event);
    }
    return 0;
}

static int wasapi_set_gain(void *context, float gain)
{
    WnWasapiSink *s = (WnWasapiSink *)context;
    if (s == NULL) {
        return -1;
    }
    if (gain < 0.0f) {
        gain = 0.0f;
    }
    if (gain > 1.0f) {
        gain = 1.0f;
    }
    gain_store(s, gain);
    return 0;
}

static int64_t wasapi_clock_us(void *context)
{
    WnWasapiSink *s = (WnWasapiSink *)context;
    if (s == NULL) {
        return -1;
    }
    return (int64_t)InterlockedCompareExchange64(&s->clock_cache, 0, 0);
}

static int64_t wasapi_latency_us(void *context)
{
    WnWasapiSink *s = (WnWasapiSink *)context;
    return s != NULL ? s->latency_us : 0;
}

static int wasapi_state(void *context)
{
    WnWasapiSink *s = (WnWasapiSink *)context;
    if (s == NULL) {
        return WN_AUDIO_SINK_ERROR;
    }
    if (InterlockedCompareExchange(&s->lost, 1, 1)) {
        return WN_AUDIO_SINK_DEVICE_LOST;
    }
    return (int)InterlockedCompareExchange(&s->state, 0, 0);
}

static void wasapi_close(void *context)
{
    WnWasapiSink *s = (WnWasapiSink *)context;
    DWORD wait;
    if (s == NULL) {
        return;
    }
    InterlockedExchange(&s->stop, 1);
    if (s->event != NULL) {
        SetEvent(s->event);
    }
    EnterCriticalSection(&s->lock);
    WakeAllConditionVariable(&s->cond);
    LeaveCriticalSection(&s->lock);
    if (s->thread != NULL) {
        wait = WaitForSingleObject(s->thread, 2000);
        (void)wait;
        CloseHandle(s->thread);
        s->thread = NULL;
    }
    if (s->notify != NULL) {
        wn_wasapi_notify_destroy(s->notify, s->enumerator);
        s->notify = NULL;
    }
    if (s->client != NULL) {
        (void)s->client->lpVtbl->Stop(s->client);
    }
    if (s->clock != NULL) {
        s->clock->lpVtbl->Release(s->clock);
        s->clock = NULL;
    }
    if (s->render != NULL) {
        s->render->lpVtbl->Release(s->render);
        s->render = NULL;
    }
    if (s->client != NULL) {
        s->client->lpVtbl->Release(s->client);
        s->client = NULL;
    }
    if (s->device != NULL) {
        s->device->lpVtbl->Release(s->device);
        s->device = NULL;
    }
    if (s->enumerator != NULL) {
        s->enumerator->lpVtbl->Release(s->enumerator);
        s->enumerator = NULL;
    }
    if (s->mix != NULL) {
        CoTaskMemFree(s->mix);
        s->mix = NULL;
    }
    if (s->event != NULL) {
        CloseHandle(s->event);
        s->event = NULL;
    }
    free(s->ring.data);
    s->ring.data = NULL;
    DeleteCriticalSection(&s->lock);
    if (s->com_owned) {
        CoUninitialize();
        s->com_owned = 0;
    }
    free(s);
}

static const wn_audio_sink_ops g_wasapi_ops = {
    (uint32_t)sizeof(wn_audio_sink_ops),
    WN_MEDIA_AUDIO_SINK_ABI,
    "wasapi-shared",
    wasapi_open,
    wasapi_format,
    wasapi_write,
    wasapi_pause,
    wasapi_flush,
    wasapi_set_gain,
    wasapi_clock_us,
    wasapi_latency_us,
    wasapi_state,
    wasapi_close
};

static int wasapi_create(const wn_audio_sink_ops **out_ops, void **out_context)
{
    WnWasapiSink *s;
    if (out_ops == NULL || out_context == NULL) {
        return -1;
    }
    s = (WnWasapiSink *)calloc(1, sizeof(*s));
    if (s == NULL) {
        return -1;
    }
    s->ops = &g_wasapi_ops;
    InitializeCriticalSection(&s->lock);
    InitializeConditionVariable(&s->cond);
    gain_store(s, 1.0f);
    *out_ops = &g_wasapi_ops;
    *out_context = s;
    return 0;
}

static const wn_audio_backend g_wasapi_backend = {
    (uint32_t)sizeof(wn_audio_backend),
    "wasapi",
    wasapi_create
};

const wn_audio_backend *wn_media_audio_wasapi_backend(void)
{
    return &g_wasapi_backend;
}

#endif /* _WIN32 */
