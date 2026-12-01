/*
 * size_override.c - ABI v8 additive percentage size override.
 *
 * Kept apart from wn_core.c (builtin document, lifecycle, px overrides) so the
 * geometry entry points each own a unit. The declaration stays in wn_core.h
 * beside wn_core_set_size: the ABI layer calls it through the view seam and
 * must not include the core-private wn_core_internal.h.
 */
#include "core/model/model_internal.h"
#include "wn_core_internal.h"

#include <math.h>

/* ABI v8 (additive): runtime percentage size override. The percentage is
 * resolved by layout against the same basis a compiled `width: %` uses (the
 * containing block's content box), so a window resize re-resolves it with no
 * host call. WN_AUTO restores the compiled px/percentage pair of that axis;
 * any other negative value and every non-finite value are rejected.
 *
 * Zero is legal and means a zero-sized axis. The blob/layout contract uses
 * width_pct == 0 as "no percentage" (a compiled `0%` behaves that way too), so
 * an explicit 0% is stored as the 0 px size it resolves to: the geometry is
 * identical and no blob or layout rule has to change. */
int wn_core_set_size_pct(wn_core *core, int node, float width_pct,
                         float height_pct)
{
    UiNode *n;
    const WnNodeBase *base;
    if (core == NULL || !wn_core_node_is_alive(core, node)) {
        return -1;
    }
    if (!isfinite(width_pct) || !isfinite(height_pct)) {
        return -1;
    }
    if ((width_pct < 0.0f && width_pct != WN_AUTO) ||
        (height_pct < 0.0f && height_pct != WN_AUTO)) {
        return -1;
    }
    n = &core->nodes[node];
    base = &core->base[node];
    /* Blob v10: a compiled calc() px offset only travels with its percentage
     * lane; an explicit host percentage restores that lane and drops the
     * offset (WN_AUTO brings the compiled pair back). */
    n->calc_flags &= (unsigned char)
        (0xFFu ^ (WN_BLOB_CALC_WIDTH | WN_BLOB_CALC_HEIGHT));
    if (width_pct == WN_AUTO) {
        n->width = base->width;
        n->width_pct = base->width_pct;
        n->calc_flags |= base->calc_flags & WN_BLOB_CALC_WIDTH;
    } else if (width_pct == 0.0f) {
        n->width = 0.0f;
        n->width_pct = 0.0f;
    } else {
        n->width = -1.0f;
        n->width_pct = width_pct;
    }
    if (height_pct == WN_AUTO) {
        n->height = base->height;
        n->height_pct = base->height_pct;
        n->calc_flags |= base->calc_flags & WN_BLOB_CALC_HEIGHT;
    } else if (height_pct == 0.0f) {
        n->height = 0.0f;
        n->height_pct = 0.0f;
    } else {
        n->height = -1.0f;
        n->height_pct = height_pct;
    }
    wn_model_mark_dirty(core);
    return 0;
}
