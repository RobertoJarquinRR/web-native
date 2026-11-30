/*
 * media_mf.h - internal Media Foundation provider (Windows, E5a).
 *
 * The provider decodes the first video stream to RGB32 and hands the session
 * driver RGBA8 frames through the normal provider vtable. It never touches the
 * public ABI and never links a third-party decoder. Audio is not implemented in
 * E5a: the audio stream is deselected and ignored.
 */
#ifndef WN_MEDIA_MF_H
#define WN_MEDIA_MF_H

#include "webnative_media.h"

#if defined(__cplusplus)
extern "C" {
#endif

/* Built-in provider vtable. Registered at WN_MEDIA_PRIORITY_COMPILED by the
 * product composition (media_composition.c) when the build defines
 * WN_MEDIA_MF=1. */
const wn_media_provider_ops *wn_media_mf_ops(void);
void *wn_media_mf_context(void);

/* Cheap preflight for tools/tests: 1 when the platform can start Media
 * Foundation on this thread; does not prove a codec is installed. */
int wn_media_mf_available(void);

/* E5a1 diagnostics (test/benchmark only, no ABI impact):
 *   hardware_active: last open negotiated the hardware path (DXVA requested and
 *                    the reader opened). Media Foundation does not expose the
 *                    chosen decoder through SourceReader, so the benchmark A/B
 *                    (WN_MEDIA_MF_SOFTWARE=1) is the authoritative evidence.
 *   fallback_count:  open-time or first-sample software fallbacks this process.
 *   pool_stats:      decoded-buffer allocations and reuses in the pool. */
int wn_media_mf_hardware_active(void);
int wn_media_mf_fallback_count(void);
void wn_media_mf_pool_stats(int *allocs, int *reuses);
/* E5c: the negotiated output format of the last open, as wn_pixel_format
 * (NV12/P010/BGRA8), for the benchmark report. No ABI impact. */
int wn_media_mf_output_format(void);
/* SourceReader ReadSample blocks for the actual decode+color conversion, so
 * this is the provider-side decode cost (distinct from the core's convert
 * step). Wall-clock milliseconds, last sample and worst since process start. */
void wn_media_mf_timing_stats(double *read_last_ms, double *read_worst_ms);

/* E5a.2 one-shot frame extraction (no session, no worker, no pool). Opens a
 * temporary SourceReader on the calling thread, seeks and decodes to the first
 * frame at/after position_us (or the last frame past EOF), scales to fit
 * max_width x max_height without upscaling, and returns a BGRA8 frame whose
 * single lease owns a malloc'ed buffer. Used by wn_media_snapshot_file(); not
 * part of the provider vtable, so the provider ABI does not change. */
wn_media_status wn_media_mf_snapshot_file(const char *path_utf8,
                                          int64_t position_us,
                                          int32_t max_width,
                                          int32_t max_height,
                                          wn_video_frame *out_frame);

/* Test/benchmark only: leases created by successful snapshots and leases
 * released. `created - released` is the live count; the suite asserts it
 * returns to its starting value. */
void wn_media_mf_snapshot_stats(int *created, int *released);

#if defined(__cplusplus)
}
#endif

#endif /* WN_MEDIA_MF_H */
