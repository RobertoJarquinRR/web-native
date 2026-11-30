/*
 * text_edit.c - editing primitives, caret/selection movement and focus.
 *
 * A value edit rewrites the UTF-8 buffer in place; cursor and anchor are
 * codepoint indices. Every edit and caret move funnels through
 * input_blink_reset(), the single choke point that also re-syncs the platform
 * composition/candidate windows with the caret.
 */

#include <string.h>

#include "core/input_internal.h"
#include "wn_internal.h"

static int input_limit(const WnInputRecord *record)
{
    if (record != NULL && record->max_length > 0) {
        return record->max_length;
    }
    return WN_INPUT_MAX_BYTES;
}

/* start/end are codepoint indices; the buffer stays UTF-8. */
void input_delete_range(wn_core *c, int node, int start, int end)
{
    char *value = c->input_value != NULL ? c->input_value[node] : NULL;
    int length;
    int start_byte;
    int end_byte;
    if (value == NULL) {
        return;
    }
    length = utf8_count(value);
    if (start < 0) {
        start = 0;
    }
    if (end > length) {
        end = length;
    }
    if (start >= end) {
        return;
    }
    start_byte = utf8_offset(value, start);
    end_byte = utf8_offset(value, end);
    memmove(value + start_byte, value + end_byte, strlen(value + end_byte) + 1u);
    c->input_cursor[node] = start;
    c->input_anchor[node] = -1;
    input_blink_reset(c);
}

int input_insert_codepoint(wn_core *c, int node, uint32_t codepoint, int *cursor)
{
    char encoded[4];
    char *value = c->input_value != NULL ? c->input_value[node] : NULL;
    int encoded_length;
    int length;
    int limit;
    int byte_length;
    int byte_offset;
    if (value == NULL) {
        return 0;
    }
    encoded_length = utf8_encode(codepoint, encoded);
    if (encoded_length <= 0) {
        return 0;
    }
    length = utf8_count(value);
    limit = input_limit(input_record(c, node));
    if (length >= limit) {
        return 0;
    }
    byte_length = (int)strlen(value);
    if (byte_length + encoded_length > WN_INPUT_MAX_BYTES) {
        return 0;
    }
    byte_offset = utf8_offset(value, *cursor);
    memmove(value + byte_offset + encoded_length, value + byte_offset,
            (size_t)(byte_length - byte_offset) + 1u);
    memcpy(value + byte_offset, encoded, (size_t)encoded_length);
    *cursor = *cursor + 1;
    return 1;
}

void input_move_cursor(wn_core *c, int node, int position, int extend)
{
    int len = input_length(c, node);
    if (position < 0) {
        position = 0;
    }
    if (position > len) {
        position = len;
    }
    if (extend) {
        if (c->input_anchor[node] < 0) {
            c->input_anchor[node] = c->input_cursor[node];
        }
    } else {
        c->input_anchor[node] = -1;
    }
    c->input_cursor[node] = position;
    input_blink_reset(c);
}

static int input_caret_from_x(wn_core *c, int node, float pointer_x)
{
    const char *value = input_text(c, node);
    const wn_atlas_run *run = input_run(c, node, value);
    int count = utf8_count(value);
    int caret = count;
    float pen = input_content_rect(c, node).x - c->input_scroll[node];
    int i;
    for (i = 0; i < count; ++i) {
        float advance = (run != NULL && i < run->count) ? run->glyphs[i].advance : 0.0f;
        if (pointer_x < pen + advance * 0.5f) {
            caret = i;
            break;
        }
        pen += advance;
    }
    return caret;
}

void input_blink_reset(wn_core *c)
{
    c->caret_blink_ms = wn_now_ms();
    /* Every edit/caret move resets the blink; reuse that single choke point to
     * keep the platform composition/candidate windows on the caret. */
    input_ime_caret_sync(c);
}

int wn_core_caret_visible(const wn_core *core)
{
    double elapsed;
    if (core == NULL) {
        return 1;
    }
    elapsed = wn_now_ms() - core->caret_blink_ms;
    if (elapsed < 0.0) {
        elapsed = 0.0;
    }
    return (((long long)(elapsed / 530.0)) & 1LL) == 0;
}

/* Test hook: pin the blink epoch so on/off phases are deterministic. */
void wn_core_set_caret_epoch(wn_core *core, double ms)
{
    if (core != NULL) {
        core->caret_blink_ms = ms;
    }
}

void wn_core_input_drag_to(wn_core *core, int node, float pointer_x)
{
    if (core == NULL || input_record(core, node) == NULL) {
        return;
    }
    ensure_layout_for_hit(core);
    input_update_scroll(core, node);
    core->input_cursor[node] = input_caret_from_x(core, node, pointer_x);
    input_blink_reset(core);
    core->dirty = 1;
}

int wn_core_focus_input(wn_core *core, int node, float pointer_x)
{
    const WnInputRecord *record;
    if (core == NULL) {
        return -1;
    }
    record = input_record(core, node);
    if (record == NULL || wn_core_node_disabled(core, node)) {
        return -1;
    }
    /* A focus change means a pending post-commit WM_CHAR can no longer belong
     * to the old field; never let it be eaten in the new one. */
    input_ime_swallow_clear(core);
    ensure_layout_for_hit(core);
    if (core->input_focus >= 0) {
        if (core->input_focus != node) {
            /* Moving the focus ends the old composition and hands the platform
             * IME to the new input below. */
            wn_core_ime_abort(core);
            core->input_anchor[core->input_focus] = -1;
            core->state[core->input_focus] =
                WN_STATE_CLEAR(core->state[core->input_focus], WN_STATE_FOCUSED);
            core->state[core->input_focus] = WN_STATE_CLEAR(
                core->state[core->input_focus], WN_STATE_FOCUS_VISIBLE);
        } else {
            /* Re-focusing the same input drops a stale composition; the next
             * IME event rebuilds it. */
            input_ime_clear(core);
        }
    }
    core->input_focus = node;
    core->state[node] |= (unsigned char)WN_STATE_FOCUSED;
    /* Pointer focus: `:focus-visible` stays off. The programmatic entry point
     * sets it right after this call. */
    core->state[node] =
        WN_STATE_CLEAR(core->state[node], WN_STATE_FOCUS_VISIBLE);
    wn_core_refresh_focus_within(core);
    core->input_anchor[node] = -1;
    input_update_scroll(core, node);
    core->input_cursor[node] = input_caret_from_x(core, node, pointer_x);
    input_blink_reset(core);
    input_ime_focus(core);
    core->dirty = 1;
    /* A focus state can carry a font-weight; layout must re-measure. */
    core->needs_layout = 1;
    return node;
}

/* Programmatic focus: same editor state as a click, but the caret goes to the
 * end of the value and no selection survives. Emits no events. */
int wn_core_focus_input_at_end(wn_core *core, int node)
{
    if (core == NULL || input_record(core, node) == NULL) {
        return -1;
    }
    if (wn_core_focus_input(core, node, 3.0e38f) < 0) {
        return -1;
    }
    /* Programmatic/keyboard focus: CSS `:focus-visible` applies. */
    core->state[node] |= (unsigned char)WN_STATE_FOCUS_VISIBLE;
    wn_core_refresh_focus_within(core);
    core->input_cursor[node] = input_length(core, node);
    core->input_anchor[node] = -1;
    input_update_scroll(core, node);
    input_blink_reset(core);
    core->dirty = 1;
    return node;
}

int wn_core_blur_input(wn_core *core)
{
    int node;
    if (core == NULL) {
        return -1;
    }
    node = core->input_focus;
    if (node < 0) {
        return -1;
    }
    wn_core_ime_abort(core);
    core->input_anchor[node] = -1;
    core->state[node] = WN_STATE_CLEAR(core->state[node], WN_STATE_FOCUSED);
    core->state[node] = WN_STATE_CLEAR(core->state[node], WN_STATE_FOCUS_VISIBLE);
    core->input_focus = -1;
    wn_core_refresh_focus_within(core);
    core->dirty = 1;
    core->needs_layout = 1;
    return 0;
}

int wn_core_input_select_all(wn_core *core, int *visual_changed)
{
    int node;
    if (visual_changed != NULL) {
        *visual_changed = 0;
    }
    if (core == NULL) {
        return -1;
    }
    node = core->input_focus;
    if (input_record(core, node) == NULL) {
        return -1;
    }
    core->input_anchor[node] = 0;
    core->input_cursor[node] = input_length(core, node);
    input_blink_reset(core);
    core->dirty = 1;
    if (visual_changed != NULL) {
        *visual_changed = 1;
    }
    return node;
}

int wn_core_set_input_value(wn_core *core, int node, const char *text)
{
    const WnInputRecord *record;
    char *copy;
    int length = 0;
    int offset = 0;
    int limit;
    uint32_t codepoint;
    if (core == NULL || text == NULL) {
        return -1;
    }
    record = input_record(core, node);
    if (record == NULL || core->input_value == NULL) {
        return -1;
    }
    while (text[offset] != '\0') {
        int consumed = utf8_decode(text, offset, &codepoint);
        if (consumed <= 0 || (codepoint < 0x20u && codepoint != (uint32_t)'\t')) {
            return 1;
        }
        offset += consumed;
        ++length;
    }
    limit = input_limit(record);
    if (length > limit || (int)strlen(text) > WN_INPUT_MAX_BYTES) {
        return 2;
    }
    copy = input_alloc_value(text);
    if (copy == NULL) {
        return -1;
    }
    wn_free_(core->input_value[node]);
    core->input_value[node] = copy;
    core->input_cursor[node] = length;
    core->input_anchor[node] = -1;
    if (core->ime_node == node) {
        input_ime_clear(core);
        input_ime_swallow_clear(core);
    }
    input_blink_reset(core);
    core->dirty = 1;
    return 0;
}
