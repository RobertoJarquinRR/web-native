/*
 * session_internal.h - private surface of the media session engine.
 *
 * Shared by media_core.c (the core-facing API) and the session modules in this
 * directory; never exported and never installed under include/. The records
 * come from wn_media_session.h. The functions below are the seams between the
 * parts and the wn_media_core_*() accessors are the only door to struct
 * wn_core, which only media_core.c includes.
 */
#ifndef WN_MEDIA_SESSION_INTERNAL_H
#define WN_MEDIA_SESSION_INTERNAL_H

#include <stddef.h>
#include <stdint.h>

#include "wn_core.h"
#include "wn_internal.h"
#include "wn_media_session.h"

/* 250 ms: at most four PROGRESS events per second of media time (3.8). */
#define WN_MEDIA_PROGRESS_US 250000
/* 6 decoded frames, drop the oldest (3.6). The byte budget lowers this for
 * large frames so a 4K session cannot pin 100+ MB per node. */
#define WN_MEDIA_VIDEO_QUEUE WN_MEDIA_VIDEO_RING
#define WN_MEDIA_QUEUE_BYTE_BUDGET ((size_t)64 * 1024 * 1024)
#define WN_MEDIA_QUEUE_MIN 2
/* Default vsync interval while the renderer does not publish one (3.7). */
#define WN_MEDIA_DEFAULT_VSYNC_US 16667
#define WN_MEDIA_MAX_DIM 4096
/* The worker decodes at most this far ahead of the presentation clock so a
 * fast decoder cannot race to EOF and drop every frame the UI still needs. */
#define WN_MEDIA_DECODE_LEAD_US 500000
/* close() budget before the worker is detached (3.6 rule 4). */
#define WN_MEDIA_CLOSE_WAIT_MS 500

/* ------------------------------------------------- core accessors (adapter) */
int wn_media_core_node_count(const wn_core *core);
WnMediaNode *wn_media_core_media(wn_core *core, int node);
const WnMediaNode *wn_media_core_media_const(const wn_core *core, int node);
int wn_media_core_autoplay(const wn_core *core, int node);
/* Blob preload intent without exposing the blob header to the engine. */
int wn_media_core_preload_auto(const wn_core *core, int node);
int wn_media_core_preload_metadata(const wn_core *core, int node);
const wn_video_sink_ops *wn_media_core_sink(const wn_core *core);
void *wn_media_core_sink_context(const wn_core *core);
/* E5b: optional audio backend installed by the view (NULL = silent video). */
const wn_audio_backend *wn_media_core_audio_backend(const wn_core *core);
void wn_media_core_set_audio_backend(wn_core *core,
                                     const wn_audio_backend *backend);
int wn_media_core_threads(const wn_core *core);
void wn_media_core_set_threads(wn_core *core, int enabled);
int wn_media_core_thread_leaks(const wn_core *core);
void wn_media_core_add_thread_leak(wn_core *core);
void wn_media_core_dirty(wn_core *core);
void wn_media_core_want_frame(wn_core *core);
void wn_media_core_need_layout(wn_core *core);
void wn_media_core_clock(const wn_core *core, int64_t (**now_us)(void *),
                         void **context);
void wn_media_core_set_clock(wn_core *core, int64_t (*now_us)(void *),
                             void *context);

/* ----------------------------------------------------- event ring (core) */
void wn_media_event_push(wn_core *core, int node, int type, int state,
                         int error, int64_t position_us, int64_t duration_us,
                         const char *detail);
void wn_media_event_purge(wn_core *core, int node);

/* ----------------------------------------------------------- node_media.c */
WnMediaNode *wn_media_node(wn_core *core, int node);
void wn_media_frame_release(WnMediaFrameSlot *slot);
void wn_media_release_texture(wn_core *core, WnMediaNode *m);
void wn_media_clear_queue_nolock(WnMediaSession *s);
void wn_media_clear_queue(WnMediaSession *s);
int wn_media_frame_count(WnMediaSession *s);
void wn_media_note_frame_bytes(WnMediaSession *s, const wn_video_frame *f);
void wn_media_apply_open_info(wn_core *core, int node, WnMediaNode *m,
                              const wn_media_info *info);
int wn_media_pump_decode(wn_core *core, int node, WnMediaNode *m,
                         WnMediaSession *s, int seeking);

/* --------------------------------------------------------------- clock.c */
int64_t wn_media_clock_us(const wn_core *core, WnMediaNode *m,
                          WnMediaSession *s, int64_t now_us);

/* -------------------------------------------------------------- worker.c */
void wn_media_lock(WnMediaSession *s);
void wn_media_unlock(WnMediaSession *s);
void wn_media_wake(WnMediaSession *s);
void wn_media_thread_want(WnMediaSession *s, const WnMediaNode *m,
                          int64_t clock_us);
int wn_media_thread_sync(wn_core *core, int node, WnMediaNode *m,
                         WnMediaSession *s, int64_t now_us);
void wn_media_thread_request_seek(WnMediaNode *m, WnMediaSession *s,
                                  int64_t target_us, int keep_state);

/* ------------------------------------------------------------- session.c */
void wn_media_session_destroy(wn_core *core, WnMediaNode *m);
void wn_media_node_reset(wn_core *core, WnMediaNode *m);
void wn_media_session_fail(wn_core *core, int node, WnMediaNode *m, int status,
                           const char *detail);
void wn_media_session_state_event(wn_core *core, int node, WnMediaNode *m);
void wn_media_session_start_playing(wn_core *core, int node, WnMediaNode *m,
                                    WnMediaSession *s, int64_t now_us);
int wn_media_open_chain_refs(const WnMediaProviderRef *refs, int count,
                             const char *src, int loop, WnMediaSession *s,
                             wn_media_info *info_out, char *detail,
                             size_t detail_cap, int *status_out);
void wn_media_begin_open(wn_core *core, int node, WnMediaNode *m);

#endif /* WN_MEDIA_SESSION_INTERNAL_H */
