/*
 * clipboard.c - copy, cut and paste over the focused input selection.
 *
 * Copy reports the selection bytes; cut copies and then deletes the selection;
 * paste is single-line, dropping control characters and inserting every valid
 * UTF-8 codepoint that fits the field. The platform clipboard is the host's
 * concern: this module only moves text in and out of the editor.
 */

#include <string.h>

#include "core/input_internal.h"

int wn_core_input_copy(wn_core *core, char *out, int capacity)
{
    int node;
    int start;
    int end;
    int count;
    int start_byte;
    int end_byte;
    const char *value;
    if (core == NULL || out == NULL || capacity <= 0) {
        return -1;
    }
    node = core->input_focus;
    if (input_record(core, node) == NULL) {
        return -1;
    }
    out[0] = '\0';
    input_selection_bounds(core, node, &start, &end);
    if (start >= end) {
        return 0;
    }
    value = input_text(core, node);
    start_byte = utf8_offset(value, start);
    end_byte = utf8_offset(value, end);
    count = end_byte - start_byte;
    if (count >= capacity) {
        count = capacity - 1;
    }
    memcpy(out, value + start_byte, (size_t)count);
    out[count] = '\0';
    return count;
}

int wn_core_input_cut(wn_core *core, char *out, int capacity,
                      int *value_changed, int *visual_changed)
{
    int node;
    int copied;
    int start;
    int end;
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
    if (input_record(core, node) == NULL || wn_core_node_disabled(core, node)) {
        return -1;
    }
    copied = wn_core_input_copy(core, out, capacity);
    if (copied <= 0) {
        return copied;
    }
    node = core->input_focus;
    input_selection_bounds(core, node, &start, &end);
    input_delete_range(core, node, start, end);
    core->dirty = 1;
    if (value_changed != NULL) {
        *value_changed = 1;
    }
    if (visual_changed != NULL) {
        *visual_changed = 1;
    }
    return copied;
}

int wn_core_input_paste(wn_core *core, const char *text,
                        int *value_changed, int *visual_changed)
{
    int node;
    int length;
    int cursor;
    int inserted = 0;
    int deleted = 0;
    int offset;
    uint32_t codepoint;
    if (value_changed != NULL) {
        *value_changed = 0;
    }
    if (visual_changed != NULL) {
        *visual_changed = 0;
    }
    if (core == NULL || text == NULL) {
        return -1;
    }
    node = core->input_focus;
    if (input_record(core, node) == NULL || core->input_value == NULL ||
        core->input_value[node] == NULL) {
        return -1;
    }
    if (wn_core_node_disabled(core, node)) {
        return -1;
    }
    /* A programmatic paste ends an active composition on the same input. */
    if (core->ime_node == node) {
        input_ime_clear(core);
        input_ime_swallow_clear(core);
    }
    if (input_has_selection(core, node)) {
        int start;
        int end;
        input_selection_bounds(core, node, &start, &end);
        input_delete_range(core, node, start, end);
        deleted = 1;
    }
    length = input_length(core, node);
    cursor = core->input_cursor[node];
    if (cursor < 0) {
        cursor = 0;
    }
    if (cursor > length) {
        cursor = length;
    }
    /* Paste is single-line: control characters are dropped, any valid UTF-8
     * codepoint is inserted. */
    offset = 0;
    while (text[offset] != '\0') {
        int consumed = utf8_decode(text, offset, &codepoint);
        if (consumed <= 0) {
            ++offset;
            continue;
        }
        offset += consumed;
        if (codepoint < 0x20u && codepoint != (uint32_t)'\t') {
            continue;
        }
        if (input_insert_codepoint(core, node, codepoint, &cursor)) {
            ++inserted;
        }
    }
    if (inserted <= 0 && !deleted) {
        return node;
    }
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
    return node;
}
