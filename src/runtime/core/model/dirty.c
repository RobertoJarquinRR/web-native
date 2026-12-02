/*
 * dirty.c - paint/layout invalidation flags.
 *
 * `dirty` requests a display-list rebuild; `needs_layout` also re-runs the
 * layout pass. Model mutations use wn_model_mark_dirty(); paint-only changes
 * use the public wn_core_mark_dirty().
 */
#include "model_internal.h"

void wn_model_mark_dirty(wn_core *c)
{
    c->dirty = 1;
    c->needs_layout = 1;
}

int wn_core_hierarchy_rebuilds(const wn_core *core)
{
    return core != NULL ? core->hierarchy_rebuilds : 0;
}

int wn_core_dirty(const wn_core *core)
{
    return core != NULL ? core->dirty : 0;
}

int wn_core_layout_passes(const wn_core *core)
{
    return core != NULL ? core->layout_passes : 0;
}

int wn_core_display_builds(const wn_core *core)
{
    return core != NULL ? core->display_builds : 0;
}

int wn_core_needs_layout(const wn_core *core)
{
    return core != NULL ? core->needs_layout : 0;
}

void wn_core_clear_dirty(wn_core *core)
{
    if (core != NULL) {
        core->dirty = 0;
    }
}

int wn_core_media_dirty(const wn_core *core)
{
    return core != NULL ? core->media_dirty : 0;
}

void wn_core_mark_dirty(wn_core *core)
{
    if (core != NULL) {
        core->dirty = 1;
    }
}
