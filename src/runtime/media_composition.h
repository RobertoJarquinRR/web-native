/*
 * media_composition.h - product provider composition.
 *
 * The registry (media/media_registry.c) only knows the provider contract: it
 * orders entries, validates the handshake and keeps media_null last. Which
 * compiled providers a build starts with is a product decision, so it lives
 * here instead of inside the registry.
 */
#ifndef WN_MEDIA_COMPOSITION_H
#define WN_MEDIA_COMPOSITION_H

#include "wn_core.h"

#if defined(__cplusplus)
extern "C" {
#endif

/* Registers the compiled providers on `core`'s chain at
 * WN_MEDIA_PRIORITY_COMPILED. Host and plugin providers still outrank them and
 * media_null stays the terminator. Returns 0 when the composition ran
 * (including a build with no compiled provider) and -1 for a NULL core. A
 * provider that cannot be added is not fatal: the chain keeps media_null. */
int wn_media_composition_apply(wn_core *core);

#if defined(__cplusplus)
}
#endif

#endif /* WN_MEDIA_COMPOSITION_H */
