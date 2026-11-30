/*
 * model_internal.h - private surface of the core node model.
 *
 * The model owns the parallel node arrays, slot lifetimes (handles), names and
 * classes, dirty flags and interaction state. The public core API in
 * wn_core.c keeps the geometry, style and structural entry points on top; no
 * definition here is exported from the engine.
 */
#ifndef WN_MODEL_INTERNAL_H
#define WN_MODEL_INTERNAL_H

#include "core/wn_core_internal.h"

/* Bounds-checked slot access used by the other core units. Both return NULL
 * for a dead handle or an out-of-range index. */
const UiNode *wn_model_node_at(const wn_core *c, int node);
UiNode *wn_model_node_mut(wn_core *c, int node);

/* Slot arena: grow on demand, allocate a slot (bumping its generation),
 * recycle one and release every payload a slot owns. */
int wn_model_arena_reserve(wn_core *c, int minimum);
int wn_model_arena_alloc(wn_core *c);
void wn_model_arena_release(wn_core *c, int node);
void wn_model_free_payload(wn_core *c, int node);
/* Pre-order node ids of a live subtree; the caller sizes `out` for the whole
 * arena (node_count). */
void wn_model_collect_subtree(wn_core *c, int node, int *out, int *count);

/* O(1) child-list maintenance. build_hierarchy() (layout.c) is the initial
 * O(n) pass; every runtime mutation uses these links. */
void wn_model_link_child(wn_core *c, int parent, int child);
void wn_model_unlink_child(wn_core *c, int child);

/* Marks the page dirty and requests a layout pass (geometry/style/model
 * changes). wn_core_mark_dirty() only flags paint. */
void wn_model_mark_dirty(wn_core *c);

#endif /* WN_MODEL_INTERNAL_H */
