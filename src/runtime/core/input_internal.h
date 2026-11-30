/*
 * input_internal.h - private surface of the core input modules.
 *
 * The input editor is one responsibility per file: state.c owns the compiled
 * records, the UTF-8 helpers, metrics and scroll; text_edit.c owns the edit
 * primitives, caret/selection movement, focus and blink; keys.c maps keys and
 * text codepoints; clipboard.c moves a selection in and out; ime.c owns the
 * composition state and its events; paint.c builds the text run, selection,
 * ring, caret and composition underline. input_record(), input_line_height(),
 * input_alloc_value() and the public wn_core_input_* entry points stay in
 * core/wn_core_internal.h and include/webnative.h.
 *
 * Never exported from the engine and never installed under include/; only the
 * input modules include it.
 */
#ifndef WN_INPUT_INTERNAL_H
#define WN_INPUT_INTERNAL_H

#include "core/wn_core_internal.h"

/* state.c: record text, codepoints, single-line metrics and editor scroll. */
const char *input_text(const wn_core *c, int node);
int utf8_decode(const char *text, int offset, uint32_t *out);
int utf8_count(const char *text);
int utf8_offset(const char *text, int index);
int utf8_encode(uint32_t cp, char out[4]);
int input_length(const wn_core *c, int node);
const wn_atlas_run *input_run(const wn_core *c, int node, const char *text);
float input_prefix_width(const wn_core *c, int node, const char *text, int upto);
int input_line_metrics(const wn_core *c, int node, float *ascent,
                       float *line_height);
wn_rect input_content_rect(const wn_core *c, int node);
int input_has_selection(const wn_core *c, int node);
void input_selection_bounds(const wn_core *c, int node, int *start, int *end);
void input_update_scroll(wn_core *c, int node);

/* text_edit.c: editing primitives and the single blink/sync choke point. */
void input_delete_range(wn_core *c, int node, int start, int end);
int input_insert_codepoint(wn_core *c, int node, uint32_t codepoint, int *cursor);
void input_move_cursor(wn_core *c, int node, int position, int extend);
void input_blink_reset(wn_core *c);

/* ime.c: composition state shared with editing, keys and clipboard. */
void input_ime_clear(wn_core *c);
void input_ime_swallow_clear(wn_core *c);
int input_ime_swallow_char(wn_core *c, uint32_t cp);
void input_ime_caret_sync(wn_core *c);
void input_ime_focus(wn_core *c);
void input_ime_cancel(wn_core *c);

#endif /* WN_INPUT_INTERNAL_H */
