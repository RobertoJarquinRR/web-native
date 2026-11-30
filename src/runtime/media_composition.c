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
    return 0;
}
