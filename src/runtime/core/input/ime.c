/*
 * ime.c - platform IME composition state and event dispatch.
 *
 * One composition at a time, owned by the focused input. The value buffer is
 * not touched until commit: cancel only clears this state, so the value and the
 * selection are unchanged by construction. While active, the composition text
 * is painted at the caret origin (selection start when there is a selection,
 * otherwise the caret) with an underline; segments/styles come later.
 */

#include <string.h>

#include "core/input_internal.h"

static void input_caret_rect(wn_core *c, int node, wn_rect *out)
{
    wn_rect content = input_content_rect(c, node);
    int length = input_length(c, node);
    int cursor = c->input_cursor[node];
    float caret;
    float max_caret;
    if (cursor < 0) {
        cursor = 0;
    }
    if (cursor > length) {
        cursor = length;
    }
    caret = content.x + input_prefix_width(c, node, input_text(c, node), cursor) -
            c->input_scroll[node];
    max_caret = content.x + content.w - WN_INPUT_CARET_WIDTH;
    /* Same clamp as the painted caret. */
    if (caret < content.x) {
        caret = content.x;
    }
    if (caret > max_caret) {
        caret = max_caret;
    }
    out->x = caret;
    out->y = content.y;
    out->w = WN_INPUT_CARET_WIDTH;
    out->h = content.h;
}

static void input_ime_candidate_rect(const wn_rect *caret, wn_rect *out)
{
    out->x = caret->x;
    out->y = caret->y + caret->h;
    out->w = 0.0f;
    out->h = 0.0f;
}

void input_ime_clear(wn_core *c)
{
    c->ime_node = -1;
    c->ime_text[0] = '\0';
    c->ime_caret = 0;
}

void input_ime_swallow_clear(wn_core *c)
{
    c->ime_swallow[0] = '\0';
    c->ime_swallow_len = 0;
    c->ime_swallow_pos = 0;
}

/* 1 when `cp` repeats the next codepoint of the just-committed text. The
 * pending string is cleared on any mismatch so an unrelated keystroke is never
 * eaten. */
int input_ime_swallow_char(wn_core *c, uint32_t cp)
{
    char encoded[4];
    int length;
    if (c == NULL || c->ime_swallow_len <= c->ime_swallow_pos) {
        return 0;
    }
    length = utf8_encode(cp, encoded);
    if (length <= 0) {
        input_ime_swallow_clear(c);
        return 0;
    }
    if (c->ime_swallow_len - c->ime_swallow_pos >= length &&
        memcmp(c->ime_swallow + c->ime_swallow_pos, encoded, (size_t)length) == 0) {
        c->ime_swallow_pos += length;
        if (c->ime_swallow_pos >= c->ime_swallow_len) {
            input_ime_swallow_clear(c);
        }
        return 1;
    }
    input_ime_swallow_clear(c);
    return 0;
}

/* Copy a valid UTF-8 prefix that fits, never splitting a sequence. */
static int input_utf8_prefix_copy(char *dst, int capacity, const char *src)
{
    int offset = 0;
    int out = 0;
    uint32_t cp;
    if (dst == NULL || capacity <= 0) {
        return 0;
    }
    dst[0] = '\0';
    if (src == NULL) {
        return 0;
    }
    while (src[offset] != '\0') {
        int length = utf8_decode(src, offset, &cp);
        if (length <= 0) {
            ++offset;
            continue;
        }
        if (out + length >= capacity) {
            break;
        }
        memcpy(dst + out, src + offset, (size_t)length);
        out += length;
        offset += length;
    }
    dst[out] = '\0';
    return out;
}

void input_ime_caret_sync(wn_core *c)
{
    wn_rect caret;
    wn_rect candidate;
    if (c == NULL || c->ime_ops == NULL || c->input_focus < 0) {
        return;
    }
    ensure_layout_for_hit(c);
    input_update_scroll(c, c->input_focus);
    input_caret_rect(c, c->input_focus, &caret);
    if (c->ime_ops->set_caret_rect != NULL) {
        c->ime_ops->set_caret_rect(c->ime_context, &caret);
    }
    input_ime_candidate_rect(&caret, &candidate);
    if (c->ime_ops->set_candidate_rect != NULL) {
        c->ime_ops->set_candidate_rect(c->ime_context, &candidate);
    }
}

void input_ime_focus(wn_core *c)
{
    wn_rect caret;
    wn_rect candidate;
    if (c == NULL || c->ime_ops == NULL || c->input_focus < 0) {
        return;
    }
    ensure_layout_for_hit(c);
    input_update_scroll(c, c->input_focus);
    input_caret_rect(c, c->input_focus, &caret);
    if (c->ime_ops->focus != NULL) {
        c->ime_ops->focus(c->ime_context, &caret);
    }
    if (c->ime_ops->set_caret_rect != NULL) {
        c->ime_ops->set_caret_rect(c->ime_context, &caret);
    }
    input_ime_candidate_rect(&caret, &candidate);
    if (c->ime_ops->set_candidate_rect != NULL) {
        c->ime_ops->set_candidate_rect(c->ime_context, &candidate);
    }
}

void wn_core_set_ime(wn_core *core, const wn_ime_ops *ops, void *context)
{
    if (core == NULL) {
        return;
    }
    if (core->ime_ops != NULL &&
        (core->ime_ops != ops || core->ime_context != context) &&
        core->ime_ops->blur != NULL) {
        core->ime_ops->blur(core->ime_context);
    }
    input_ime_clear(core);
    input_ime_swallow_clear(core);
    core->ime_ops = ops;
    core->ime_context = context;
    if (ops != NULL && core->input_focus >= 0) {
        input_ime_focus(core);
    }
}

/* Escape while composing: the editor owns the cancel, so the platform gets a
 * chance to discard its preedit too (IMM32: ImmNotifyIME(CPS_CANCEL)). */
void input_ime_cancel(wn_core *c)
{
    input_ime_clear(c);
    if (c->ime_ops != NULL && c->ime_ops->cancel != NULL) {
        c->ime_ops->cancel(c->ime_context);
    }
}

void wn_core_ime_abort(wn_core *c)
{
    if (c == NULL) {
        return;
    }
    input_ime_clear(c);
    input_ime_swallow_clear(c);
    if (c->ime_ops != NULL && c->ime_ops->blur != NULL) {
        c->ime_ops->blur(c->ime_context);
    }
}

/* Recompute the platform caret/candidate boxes after resize, scroll or a
 * reflow. Called by the view once per frame while an input owns the focus; the
 * blink-reset choke point only covers edits and focus changes. */
void wn_core_ime_sync(wn_core *core)
{
    input_ime_caret_sync(core);
}

int wn_core_input_composition(const wn_core *core, const char **text, int *caret)
{
    if (core == NULL || core->ime_node < 0) {
        if (text != NULL) {
            *text = "";
        }
        if (caret != NULL) {
            *caret = 0;
        }
        return 0;
    }
    if (text != NULL) {
        *text = core->ime_text;
    }
    if (caret != NULL) {
        *caret = core->ime_caret;
    }
    return 1;
}

/* Insert every codepoint that fits (max_length/byte cap). Returns the count and
 * the source bytes that were inserted, so commit can remember exactly what a
 * following WM_CHAR would repeat. */
static int input_insert_utf8(wn_core *c, int node, const char *text,
                            int *consumed_bytes)
{
    int cursor = c->input_cursor[node];
    int length = input_length(c, node);
    int offset = 0;
    int inserted = 0;
    int consumed = 0;
    uint32_t cp;
    if (consumed_bytes != NULL) {
        *consumed_bytes = 0;
    }
    if (text == NULL) {
        return 0;
    }
    if (cursor < 0) {
        cursor = 0;
    }
    if (cursor > length) {
        cursor = length;
    }
    while (text[offset] != '\0') {
        int length_bytes = utf8_decode(text, offset, &cp);
        if (length_bytes <= 0) {
            ++offset;
            continue;
        }
        offset += length_bytes;
        if (cp < 0x20u && cp != (uint32_t)'\t') {
            continue;
        }
        if (!input_insert_codepoint(c, node, cp, &cursor)) {
            break;
        }
        ++inserted;
        consumed = offset;
    }
    if (inserted > 0) {
        c->input_cursor[node] = cursor;
        c->input_anchor[node] = -1;
        input_blink_reset(c);
        c->dirty = 1;
    }
    if (consumed_bytes != NULL) {
        *consumed_bytes = consumed;
    }
    return inserted;
}

int wn_core_input_ime(wn_core *core, int event_type, const char *text_utf8,
                      int caret, int *value_changed, int *visual_changed)
{
    int node;
    int length;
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
    if (input_record(core, node) == NULL || core->input_value == NULL ||
        core->input_value[node] == NULL) {
        return -1;
    }
    /* A disabled input rejects composition: a leaked focus cannot start one. */
    if (wn_core_node_disabled(core, node)) {
        wn_core_ime_abort(core);
        input_ime_swallow_clear(core);
        return -1;
    }
    switch (event_type) {
    case WN_EVENT_IME_START:
        input_ime_swallow_clear(core);
        input_ime_clear(core);
        core->ime_node = node;
        core->ime_caret = 0;
        core->dirty = 1;
        if (visual_changed != NULL) {
            *visual_changed = 1;
        }
        input_ime_caret_sync(core);
        return node;
    case WN_EVENT_IME_COMPOSITION:
        input_ime_swallow_clear(core);
        input_utf8_prefix_copy(core->ime_text, (int)sizeof(core->ime_text),
                               text_utf8);
        core->ime_node = node;
        length = utf8_count(core->ime_text);
        if (caret < 0 || caret > length) {
            caret = length;
        }
        core->ime_caret = caret;
        core->dirty = 1;
        if (visual_changed != NULL) {
            *visual_changed = 1;
        }
        input_ime_caret_sync(core);
        return node;
    case WN_EVENT_IME_COMMIT: {
        int consumed = 0;
        int inserted;
        /* Only a commit for the composition this input owns may edit. A stale
         * result arriving after ENDCOMPOSITION must not insert into a field
         * that no longer has an active preedit. */
        if (core->ime_node != node) {
            return node;
        }
        if (text_utf8 == NULL || text_utf8[0] == '\0') {
            /* Empty result: drop the preedit and never touch the value. */
            input_ime_clear(core);
            core->dirty = 1;
            if (visual_changed != NULL) {
                *visual_changed = 1;
            }
            input_ime_caret_sync(core);
            return node;
        }
        if (input_has_selection(core, node)) {
            int start;
            int end;
            input_selection_bounds(core, node, &start, &end);
            input_delete_range(core, node, start, end);
        }
        inserted = input_insert_utf8(core, node, text_utf8, &consumed);
        input_ime_clear(core);
        if (inserted > 0) {
            if (consumed > WN_INPUT_MAX_BYTES) {
                consumed = WN_INPUT_MAX_BYTES;
            }
            memcpy(core->ime_swallow, text_utf8, (size_t)consumed);
            core->ime_swallow[consumed] = '\0';
            core->ime_swallow_len = consumed;
            core->ime_swallow_pos = 0;
            if (value_changed != NULL) {
                *value_changed = 1;
            }
            if (visual_changed != NULL) {
                *visual_changed = 1;
            }
        }
        core->dirty = 1;
        input_ime_caret_sync(core);
        return node;
    }
    case WN_EVENT_IME_CANCEL:
        input_ime_clear(core);
        core->dirty = 1;
        if (visual_changed != NULL) {
            *visual_changed = 1;
        }
        input_ime_caret_sync(core);
        return node;
    default:
        return -1;
    }
}
