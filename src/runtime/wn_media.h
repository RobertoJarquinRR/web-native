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

#if defined(__cplusplus)
}
#endif

#endif /* WN_MEDIA_INTERNAL_H */
