/*
 * controls_internal.h - private seam of the native <video controls> bar.
 *
 * One responsibility per file: layout.c owns availability, the bar geometry and
 * the hit regions; state.c maps the live session record to the layout flags and
 * formats the time strings; paint.c owns the bar and icon primitives; input.c
 * owns pointer/keyboard routing, focus and drag. media_controls.h stays the
 * only surface the rest of the engine includes.
 *
 * Never exported from the engine and never installed under include/; only the
 * controls modules include it.
 */
#ifndef WN_MEDIA_CONTROLS_INTERNAL_H
#define WN_MEDIA_CONTROLS_INTERNAL_H

#include <stddef.h>

#include "media/media_controls.h"
#include "core/wn_core_internal.h"

/* state.c: session -> layout flags and the "position / duration" text. */
void wn_media_controls_state_apply(wn_core *core, int node,
                                   const wn_media_state_info *st,
                                   wn_media_controls_layout *out);
void time_strings(wn_core *core, int node, const wn_media_state_info *st,
                  char *out, size_t capacity);

/* layout.c: helpers shared with paint.c and input.c. */
const char *control_family(const wn_core *core, int node);
float clampf(float value, float low, float high);

#endif /* WN_MEDIA_CONTROLS_INTERNAL_H */
