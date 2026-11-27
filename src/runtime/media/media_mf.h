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

/* Built-in provider vtable. Registered at WN_MEDIA_PRIORITY_COMPILED by
 * wn_media_registry_create() when the build defines WN_MEDIA_MF=1. */
const wn_media_provider_ops *wn_media_mf_ops(void);
void *wn_media_mf_context(void);

/* Cheap preflight for tools/tests: 1 when the platform can start Media
 * Foundation on this thread; does not prove a codec is installed. */
int wn_media_mf_available(void);

#if defined(__cplusplus)
}
#endif

#endif /* WN_MEDIA_MF_H */
