/*
 * wn_media.h - internal media host: provider registry, sinks and media_null.
 *
 * Not part of the public contract. The provider ABI itself lives in
 * include/webnative_media.h; this header declares the engine-side registry,
 * its deterministic ordering, the always-present null provider and the
 * internal video sink vtable. The session driver lives in media/media_core.c
 * and runs inline on the UI thread in E4.
 */
#ifndef WN_MEDIA_INTERNAL_H
#define WN_MEDIA_INTERNAL_H

#include <stdint.h>

#include "webnative_media.h"

#if defined(__cplusplus)
extern "C" {
#endif

#define WN_MEDIA_PRIORITY_USER     1000
#define WN_MEDIA_PRIORITY_PLUGIN    500
#define WN_MEDIA_PRIORITY_COMPILED  100
#define WN_MEDIA_PRIORITY_NULL        0

/* Sink ABI (docs/media-v1.md §3.3). Sinks are internal: the host never
 * implements them and no GPU type crosses the public ABI. */
#define WN_MEDIA_SINK_ABI 1u

typedef struct wn_media_upload_stats {
    uint32_t struct_size;
    uint32_t uploads;
    uint32_t imports;
    uint32_t dropped;
    double   last_upload_ms;
    /* E5a1 texture ring: slots allocated once, then reused every frame. */
    uint32_t textures_created;
    uint32_t textures_reused;
    uint32_t ring_slots;
} wn_media_upload_stats;

typedef struct wn_video_sink_ops {
    uint32_t struct_size;
    uint32_t abi_version;              /* WN_MEDIA_SINK_ABI */
    const char *name;
    uint32_t (*formats)(void *context);        /* mask of wn_pixel_format */
    uint32_t (*native_kind)(void *context);    /* WN_NATIVE_*; 0 = CPU only */
    int (*device)(void *context, void **out_device);
    wn_media_status (*upload)(void *context, const wn_video_frame *frame,
                              uint64_t *out_texture);
    wn_media_status (*import_native)(void *context, void *native_texture,
                                     uint32_t slice, const wn_video_frame *desc,
                                     uint64_t *out_texture);
    void (*release_texture)(void *context, uint64_t texture);
    void (*stats)(void *context, wn_media_upload_stats *out);
} wn_video_sink_ops;

typedef struct wn_media_registry wn_media_registry;

/* Creates an empty, provider-agnostic registry with media_null already
 * present as the last, non-removable entry. The product adds compiled
 * providers through media_composition.h. */
wn_media_registry *wn_media_registry_create(void);
/* Destroys the registry. Explicit providers have their `destroy` callback
 * invoked; media_null is internal and never removable. */
void wn_media_registry_destroy(wn_media_registry *registry);

/* Validates the vtable (see docs/media-v1.md §3.4) and copies it. Returns 0 on
 * success, -1 for a bad argument/vtable, -2 for out of memory. Registering the
 * same ops/context twice is rejected. */
int wn_media_registry_add(wn_media_registry *registry,
                          const wn_media_provider_ops *ops, void *context,
                          int32_t priority);
/* Removes an explicit registration. Returns 0 on success, 1 when not found and
 * media_null can never be removed, -1 for a bad argument. */
int wn_media_registry_remove(wn_media_registry *registry,
                             const wn_media_provider_ops *ops, void *context);

/* Loads a dynamic provider (WN_MEDIA_PROVIDER_QUERY) and registers it at
 * WN_MEDIA_PRIORITY_PLUGIN. The path must come from the host or the plugin
 * allowlist, never from a document. Returns 0 on success, a negative value on
 * failure with wn_last_error() set. */
int wn_media_registry_load(wn_media_registry *registry, const char *dll_path);

/* Combined capabilities of the chain (media_null contributes zero). */
void wn_media_registry_query(const wn_media_registry *registry,
                             wn_media_caps *out);

/* Chain size includes media_null. Entry indexes are the deterministic order:
 * descending priority, registration order for ties, media_null last. */
int wn_media_registry_count(const wn_media_registry *registry);
const wn_media_provider_ops *wn_media_registry_at(
    const wn_media_registry *registry, int index, void **context,
    int32_t *priority);
/* 1 when the entry is the built-in null provider. */
int wn_media_registry_is_null(const wn_media_registry *registry, int index);

/* The built-in provider. Always present, caps empty, probe/open return
 * WN_MEDIA_UNSUPPORTED_CONTAINER, so it never matches a file. */
const wn_media_provider_ops *wn_media_null_ops(void);
void *wn_media_null_context(void);

/* ------------------------------------------------- E5a1 diagnostics */
/* Internal (not public ABI) playback metrics for the benchmark harness and the
 * media suites. `presented`/`dropped` are node lifetime counters; the rest
 * describe the current session. Timings are wall-clock milliseconds measured
 * around the real provider/sink calls, never estimated. */
typedef struct wn_media_metrics {
    uint32_t struct_size;
    int32_t  queue_depth;        /* frames waiting in the ring right now */
    int32_t  queue_capacity;     /* ring slots for this session (memory cap) */
    int32_t  presented;          /* frames uploaded to the sink */
    int32_t  decoded;            /* frames produced by receive_video */
    int32_t  dropped;            /* frames discarded (late/superseded) */
    int32_t  seek_count;         /* completed seeks (first frame presented) */
    int32_t  buffering_count;    /* PLAYING -> BUFFERING transitions */
    int32_t  hardware_decode;    /* provider reports an accelerated session */
    double   decode_ms_last, decode_ms_worst;
    double   upload_ms_last, upload_ms_worst;
    double   seek_ms_last, seek_ms_worst;
    double   first_frame_ms;     /* OPENING -> first presented frame */
    /* E5c: D3D11VA import path. native_imports counts frames imported from a
     * decoder surface (no CPU readback); import_ms_* measures the sink call. */
    int32_t  native_imports;
    double   import_ms_last, import_ms_worst;
} wn_media_metrics;

struct wn_core;

/* Fills `out` from the node's live session. Returns 0 on success. */
int wn_core_media_metrics(const struct wn_core *core, int node,
                          wn_media_metrics *out);

/* Provider diagnostics without an ABI change: the MF provider publishes
 * whether its last open negotiated DXVA (1) or software (0). Diagnostic only:
 * the session driver samples it when OPENED is applied so stats/logs can show
 * which path decoded the file. */
void wn_media_diag_set_hardware(int hardware);
int wn_media_diag_hardware(void);

/* ===================================================================== E5b
 * Audio output (internal, not public ABI).
 *
 * The sink is a platform device writer; the session owns one per live
 * <video> node and drives it only from the media thread (write/flush/close),
 * while gain, pause, state and clock are safe to query or set from the UI
 * thread. The engine resamples/remixes to the device mix format before
 * write(); the sink always receives interleaved float32. A build or machine
 * without a sink keeps playing video silently and reports WN_AUDIO_UNAVAILABLE
 * through wn_core_media_audio_info(). */
#define WN_MEDIA_AUDIO_SINK_ABI 1u

typedef struct wn_audio_sink_ops {
    uint32_t struct_size;
    uint32_t abi_version;              /* WN_MEDIA_AUDIO_SINK_ABI */
    const char *name;
    /* Opens the default device. The requested values are advisory (the
     * device mix format wins); format() reports what write() must produce. */
    int (*open)(void *context, int32_t sample_rate, int32_t channels,
                uint32_t sample_format, uint32_t channel_mask);
    /* Negotiated sink format: interleaved float32 at rate/channels. */
    void (*format)(void *context, int32_t *rate, int32_t *channels,
                   uint32_t *sample_format, uint32_t *channel_mask);
    /* Copies interleaved float32 into the device ring. May block while the
     * ring is full (bounded by the ring capacity, never the UI thread). */
    int (*write)(void *context, const wn_audio_frame *frame);
    int (*pause)(void *context, int paused);
    /* Drops queued audio and re-anchors the audible clock on the next write. */
    int (*flush)(void *context);
    int (*set_gain)(void *context, float gain);   /* 0..1, next buffer */
    /* Audible position in the stream timeline, or -1 before the first write. */
    int64_t (*clock_us)(void *context);
    int64_t (*latency_us)(void *context);
    int (*state)(void *context);                  /* WN_AUDIO_SINK_* */
    void (*close)(void *context);                 /* frees the context */
} wn_audio_sink_ops;

#define WN_AUDIO_SINK_OK          0
#define WN_AUDIO_SINK_UNDERRUN    1
#define WN_AUDIO_SINK_DEVICE_LOST 2
#define WN_AUDIO_SINK_ERROR       3

/* Typed engine-side audio state (reported internally; no public ABI change). */
typedef enum wn_audio_state {
    WN_AUDIO_UNAVAILABLE = 0,  /* no stream, no backend/device: silent video */
    WN_AUDIO_READY = 1,        /* sink open, no frame written yet */
    WN_AUDIO_PLAYING = 2,      /* sink open and the device is running */
    WN_AUDIO_PAUSED = 3,       /* sink open, device stopped */
    WN_AUDIO_DEVICE_LOST = 4,  /* device invalidated; reopening */
    WN_AUDIO_FAILED = 5        /* gave up; session continues silently */
} wn_audio_state;

/* One per-session device backend. create() allocates the sink context and
 * returns its ops; the ops' close() owns and frees that context. */
typedef struct wn_audio_backend {
    uint32_t struct_size;
    const char *name;
    int (*create)(const wn_audio_sink_ops **out_ops, void **out_context);
} wn_audio_backend;

/* Deterministic linear resampler + channel remap, integer-exact positions.
 * Source: interleaved s16 or f32 at src_rate/src_channels. Destination:
 * interleaved float32 at dst_rate/dst_channels. State is carried across
 * calls, so a stream is continuous sample-block to sample-block. */
typedef struct wn_audio_converter {
    int32_t src_rate;
    int32_t src_channels;
    int32_t dst_rate;
    int32_t dst_channels;
    uint32_t src_format;      /* wn_sample_format */
    uint64_t out_index;       /* output frames produced since init */
    uint64_t src_base;        /* global source index of the next buffer */
    float prev[8];            /* previous source frame, dest channels */
    int32_t have_prev;
} wn_audio_converter;

void wn_media_audio_converter_init(wn_audio_converter *c, int32_t src_rate,
                                   int32_t src_channels, uint32_t src_format,
                                   int32_t dst_rate, int32_t dst_channels);
/* Maximum frames wn_media_audio_convert() can emit for src_frames. */
int32_t wn_media_audio_converter_capacity(const wn_audio_converter *c,
                                          int32_t src_frames);
/* Returns the number of destination frames written (<= dst_capacity). */
int32_t wn_media_audio_convert(wn_audio_converter *c, const void *src,
                               int32_t src_frames, float *dst,
                               int32_t dst_capacity);

/* Internal audio report for diagnostics and the media suites. */
typedef struct wn_media_audio_info {
    uint32_t struct_size;
    int32_t  present;          /* the open file declares an audio stream */
    int32_t  state;            /* wn_audio_state */
    int32_t  source_rate, source_channels;
    uint32_t source_format;    /* wn_sample_format of decoder output */
    int32_t  device_rate, device_channels;
    uint32_t device_format;    /* wn_sample_format accepted by write() */
    int64_t  latency_us;
    int64_t  clock_us;         /* last audible clock, -1 before the first write */
    int32_t  underruns;
    int32_t  resyncs;          /* sustained A/V drift beyond the bound */
    int32_t  device_changes;   /* LOST events reported to the host */
    int64_t  max_drift_us;     /* max |presented pts - audio clock| */
    int32_t  opened;           /* sink open (1) or not (0) */
    int32_t  muted;            /* gain forced to zero */
} wn_media_audio_info;

struct wn_core;
int wn_core_media_audio_info(const struct wn_core *core, int node,
                             wn_media_audio_info *out);
/* Installed by the compiled composition (media_composition.c). NULL keeps
 * every session silent and on the virtual clock. */
const wn_audio_backend *wn_media_core_audio_backend(const struct wn_core *core);
void wn_media_core_set_audio_backend(struct wn_core *core,
                                     const wn_audio_backend *backend);

#if defined(__cplusplus)
}
#endif

#endif /* WN_MEDIA_INTERNAL_H */
