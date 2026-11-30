/*
 * audio_wasapi.h - WASAPI shared-mode sink backend (E5b).
 *
 * Returns NULL on non-Windows builds; the composition installs the pointer in
 * the core so every session can create its own sink instance.
 */
#ifndef WN_MEDIA_AUDIO_WASAPI_H
#define WN_MEDIA_AUDIO_WASAPI_H

#include "wn_media.h"

const wn_audio_backend *wn_media_audio_wasapi_backend(void);

#endif /* WN_MEDIA_AUDIO_WASAPI_H */
