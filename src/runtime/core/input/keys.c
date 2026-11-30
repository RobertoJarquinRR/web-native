/*
 * keys.c - key and text-codepoint dispatch for the focused input.
 *
 * A printable codepoint replaces the selection and inserts at the caret; a key
 * maps to caret movement, selection extension or deletion. Both entry points
 * reject a disabled input and defer to an active IME composition, which owns
 * the text until it commits.
 */

#include "core/input_internal.h"

int wn_core_input_char(wn_core *core, uint32_t codepoint,
                       int *value_changed, int *visual_changed)
{
    int node;
    int cursor;
    int length;
    if (value_changed != NULL) {
        *value_changed = 0;
    }
    if (visual_changed != NULL) {
        *visual_changed = 0;
    }
    if (core == NULL || (codepoint < 0x20u && codepoint != (uint32_t)'\t') ||
        codepoint > 0x10FFFFu || (codepoint >= 0xD800u && codepoint <= 0xDFFFu)) {
        return -1;
    }
    node = core->input_focus;
    if (input_record(core, node) == NULL || core->input_value == NULL ||
        core->input_value[node] == NULL) {
        return -1;
    }
    /* A disabled node/ancestor rejects edits even if a state bit or focus
     * leaked through another path. */
    if (wn_core_node_disabled(core, node)) {
        return -1;
    }
    /* While an IME composition is active the platform owns the text; a stray
     * WM_CHAR for a composing key must not insert. */
    if (core->ime_node >= 0) {
        return node;
    }
    /* A final WM_CHAR that repeats the just-committed composition text is
     * dropped here, so commit-insert + WM_CHAR cannot insert twice. */
    if (input_ime_swallow_char(core, codepoint)) {
        return node;
    }
    if (input_has_selection(core, node)) {
        int start;
        int end;
        input_selection_bounds(core, node, &start, &end);
        input_delete_range(core, node, start, end);
    }
    length = input_length(core, node);
    cursor = core->input_cursor[node];
    if (cursor < 0) {
        cursor = 0;
    }
    if (cursor > length) {
        cursor = length;
    }
    /* A full field consumes the key without changing the value so the host
     * does not beep. */
    if (input_insert_codepoint(core, node, codepoint, &cursor)) {
        core->input_cursor[node] = cursor;
        core->input_anchor[node] = -1;
        input_blink_reset(core);
        core->dirty = 1;
        if (value_changed != NULL) {
            *value_changed = 1;
        }
        if (visual_changed != NULL) {
            *visual_changed = 1;
        }
    }
    return node;
}

int wn_core_input_key(wn_core *core, int key, uint32_t modifiers,
                      int *value_changed, int *visual_changed)
{
    const WnInputRecord *record;
    int node;
    int len;
    int cursor;
    int extend = (modifiers & WN_KEY_MOD_SHIFT) != 0u;
    if (value_changed != NULL) {
        *value_changed = 0;
    }
    if (visual_changed != NULL) {
        *visual_changed = 0;
    }
    if (core == NULL) {
        return -1;
    }
    node = core->input_focus;
    record = input_record(core, node);
    if (record == NULL || core->input_value == NULL || core->input_value[node] == NULL) {
        return -1;
    }
    if (wn_core_node_disabled(core, node)) {
        return -1;
    }
    /* While composing, the IME consumes editing keys. Escape cancels the
     * composition (and keeps the focus) instead of blurring the input. */
    if (core->ime_node >= 0) {
        if (key == WN_KEY_ESCAPE) {
            input_ime_cancel(core);
            core->dirty = 1;
            if (visual_changed != NULL) {
                *visual_changed = 1;
            }
            input_ime_caret_sync(core);
        }
        return node;
    }
    /* A real key event means the post-commit WM_CHAR window is over. */
    input_ime_swallow_clear(core);
    len = input_length(core, node);
    cursor = core->input_cursor[node];
    switch (key) {
    case WN_KEY_ESCAPE:
        wn_core_blur_input(core);
        if (visual_changed != NULL) {
            *visual_changed = 1;
        }
        return node;
    case WN_KEY_LEFT:
        if (!extend && input_has_selection(core, node)) {
            int start;
            int end;
            input_selection_bounds(core, node, &start, &end);
            input_move_cursor(core, node, start, 0);
            (void)end;
        } else {
            input_move_cursor(core, node, cursor - 1, extend);
        }
        core->dirty = 1;
        if (visual_changed != NULL) {
            *visual_changed = 1;
        }
        return node;
    case WN_KEY_RIGHT:
        if (!extend && input_has_selection(core, node)) {
            int start;
            int end;
            input_selection_bounds(core, node, &start, &end);
            input_move_cursor(core, node, end, 0);
            (void)start;
        } else {
            input_move_cursor(core, node, cursor + 1, extend);
        }
        core->dirty = 1;
        if (visual_changed != NULL) {
            *visual_changed = 1;
        }
        return node;
    case WN_KEY_HOME:
        input_move_cursor(core, node, 0, extend);
        core->dirty = 1;
        if (visual_changed != NULL) {
            *visual_changed = 1;
        }
        return node;
    case WN_KEY_END:
        input_move_cursor(core, node, len, extend);
        core->dirty = 1;
        if (visual_changed != NULL) {
            *visual_changed = 1;
        }
        return node;
    case WN_KEY_BACKSPACE:
        if (input_has_selection(core, node)) {
            int start;
            int end;
            input_selection_bounds(core, node, &start, &end);
            input_delete_range(core, node, start, end);
        } else if (cursor > 0) {
            input_delete_range(core, node, cursor - 1, cursor);
        } else {
            return node;
        }
        core->dirty = 1;
        if (value_changed != NULL) {
            *value_changed = 1;
        }
        if (visual_changed != NULL) {
            *visual_changed = 1;
        }
        return node;
    case WN_KEY_DELETE:
        if (input_has_selection(core, node)) {
            int start;
            int end;
            input_selection_bounds(core, node, &start, &end);
            input_delete_range(core, node, start, end);
        } else if (cursor < len) {
            input_delete_range(core, node, cursor, cursor + 1);
        } else {
            return node;
        }
        core->dirty = 1;
        if (value_changed != NULL) {
            *value_changed = 1;
        }
        if (visual_changed != NULL) {
            *visual_changed = 1;
        }
        return node;
    default:
        return -1;
    }
}
