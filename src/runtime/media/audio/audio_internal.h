/*
 * audio_internal.h - session-side E5b audio glue (internal).
 *
 * Declares the functions the session engine calls to feed, clock and tear
 * down one audio sink per <video> node. The platform sink itself is a
 * wn_audio_sink_ops vtable supplied by a wn_audio_backend (WASAPI in
 * audio_wasapi.c); nothing here is public ABI.
 */
#ifndef WN_MEDIA_AUDIO_INTERNAL_H
#define WN_MEDIA_AUDIO_INTERNAL_H

#include <stddef.h>
#include <stdint.h>

#include "wn_media.h"
#include "wn_media_session.h"

struct wn_core;

/* Copies the open intent into the session before the provider is opened.
 * The enabled flag also decides the WN_MEDIA_OPEN_AUDIO_* flag. */
void wn_media_audio_begin(struct wn_core *core, WnMediaSession *s, int enabled,
                          int muted);

/* Stores the provider stream info after OPENED (rate/channels/index). */
void wn_media_audio_apply_info(WnMediaSession *s, const wn_media_info *info);

/* Appends "; audio 48000 Hz, 2 ch (aac)" or "; no audio" to an event
 * detail. detail is the caller's existing buffer. */
void wn_media_audio_detail(const WnMediaSession *s, const wn_media_info *info,
                           char *detail, size_t detail_cap);

/* Media thread: opens the sink lazily on the first frame, resamples and
 * writes. Returns frames written, 0 when the frame was dropped, -1 when the
 * sink is closed (the caller still releases the lease). */
int wn_media_audio_write(WnMediaSession *s, const wn_audio_frame *frame);

/* Media thread / inline: decode one audio packet, receive every frame and
 * write it through the resampler. Returns 0 on success, 1 when the provider
 * asked to retry (AGAIN) and -1 on a terminal provider error (*status). */
int wn_media_audio_decode_packet(WnMediaSession *s,
                                 const wn_media_packet *packet,
                                 int *out_status);

/* Media thread: closes and reopens after a loss; bounded retries. */
void wn_media_audio_recover(WnMediaSession *s, int64_t now_us);

/* UI thread: polls state, emits LOST/RESTORED, tracks master transitions and
 * the sustained drift counter. Safe on every tick. */
void wn_media_audio_tick(struct wn_core *core, int node, WnMediaNode *m,
                         WnMediaSession *s, int64_t now_us);

/* UI thread: applies the effective gain (muted wins) to the running sink and
 * remembers it for the next open. */
void wn_media_audio_set_gain(struct wn_core *core, WnMediaNode *m,
                             WnMediaSession *s);

void wn_media_audio_play(WnMediaSession *s, int playing);
void wn_media_audio_flush(WnMediaSession *s);
void wn_media_audio_close(WnMediaSession *s);

/* Clock seam used by clock.c and the video scheduler. */
int wn_media_audio_master(const WnMediaSession *s);
int64_t wn_media_audio_clock(const WnMediaSession *s);

#endif /* WN_MEDIA_AUDIO_INTERNAL_H */
