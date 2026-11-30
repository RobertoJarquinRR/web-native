/*
 * media_composition.c - compiled providers of the product media chain.
 *
 * Media Foundation is built into the engine but the registry must not know it:
 * this unit adds every compiled provider at WN_MEDIA_PRIORITY_COMPILED, below
 * host/plugin registrations and above the always-present media_null. A missing
 * decoder is never fatal; media_null remains the fallback that reports the
 * typed "unsupported container" error.
 */
#include "media_composition.h"

#include "wn_media.h"

#if defined(WN_MEDIA_MF) && WN_MEDIA_MF
#  include "media/media_mf.h"
#endif
#if defined(_WIN32)
#  include "media/audio/audio_wasapi.h"
#endif

int wn_media_composition_apply(wn_core *core)
{
    if (core == NULL) {
        return -1;
    }
#if defined(WN_MEDIA_MF) && WN_MEDIA_MF
    (void)wn_core_register_media_provider(core, wn_media_mf_ops(),
                                          wn_media_mf_context(),
                                          WN_MEDIA_PRIORITY_COMPILED);
#endif
    /* E5b: the audio sink is a compiled capability, like the decoder. The
     * session stays silent (and on the virtual clock) when it is NULL. */
#if defined(_WIN32)
    wn_media_core_set_audio_backend(core, wn_media_audio_wasapi_backend());
#endif
    return 0;
}
