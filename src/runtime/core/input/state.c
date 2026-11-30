/*
 * state.c - compiled input records, UTF-8 helpers, text metrics and scroll.
 *
 * The value buffer is UTF-8; cursor and anchor are codepoint indices. Only the
 * input spec lives in the document; the value is shaped and painted by the
 * runtime like any other string. This module owns the record lookup, the value
 * accessors, the codepoint helpers every editor module shares, the single-line
 * metrics and the editor-local scroll offset.
 */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/input_internal.h"
#include "wn_internal.h"

const WnInputRecord *input_record(const wn_core *c, int node)
{
    int index;
    if (c == NULL || node < 0 || node >= c->node_count || c->input_map == NULL ||
        c->input_records == NULL) {
        return NULL;
    }
    index = c->input_map[node];
    if (index < 0 || index >= c->input_record_count) {
        return NULL;
    }
    return &c->input_records[index];
}

const char *input_text(const wn_core *c, int node)
{
    if (c->input_value == NULL || node < 0 || node >= c->node_count ||
        c->input_value[node] == NULL) {
        return "";
    }
    return c->input_value[node];
}

/* Decodes one UTF-8 codepoint. Returns the consumed byte count, or 0 for an
 * invalid/overlong sequence, a surrogate or an out-of-range codepoint. */
int utf8_decode(const char *text, int offset, uint32_t *out)
{
    const unsigned char *p = (const unsigned char *)text + offset;
    uint32_t cp;
    int extra;
    int i;
    if (*p < 0x80u) {
        *out = (uint32_t)*p;
        return 1;
    }
    if ((*p & 0xE0u) == 0xC0u) {
        cp = (uint32_t)(*p & 0x1Fu);
        extra = 1;
    } else if ((*p & 0xF0u) == 0xE0u) {
        cp = (uint32_t)(*p & 0x0Fu);
        extra = 2;
    } else if ((*p & 0xF8u) == 0xF0u) {
        cp = (uint32_t)(*p & 0x07u);
        extra = 3;
    } else {
        return 0;
    }
    for (i = 1; i <= extra; ++i) {
        unsigned char next = p[i];
        if (next == 0u || (next & 0xC0u) != 0x80u) {
            return 0;
        }
        cp = (cp << 6) | (uint32_t)(next & 0x3Fu);
    }
    if ((extra == 1 && cp < 0x80u) || (extra == 2 && cp < 0x800u) ||
        (extra == 3 && cp < 0x10000u)) {
        return 0;
    }
    if (cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
        return 0;
    }
    *out = cp;
    return extra + 1;
}

int utf8_count(const char *text)
{
    int count = 0;
    int offset = 0;
    uint32_t cp;
    while (text[offset] != '\0') {
        int length = utf8_decode(text, offset, &cp);
        if (length <= 0) {
            length = 1;
        }
        offset += length;
        ++count;
    }
    return count;
}

int utf8_offset(const char *text, int index)
{
    int offset = 0;
    int count = 0;
    uint32_t cp;
    while (text[offset] != '\0' && count < index) {
        int length = utf8_decode(text, offset, &cp);
        if (length <= 0) {
            length = 1;
        }
        offset += length;
        ++count;
    }
    return offset;
}

int utf8_encode(uint32_t cp, char out[4])
{
    if (cp < 0x80u) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800u) {
        out[0] = (char)(0xC0u | (cp >> 6));
        out[1] = (char)(0x80u | (cp & 0x3Fu));
        return 2;
    }
    if (cp < 0x10000u) {
        if (cp >= 0xD800u && cp <= 0xDFFFu) {
            return 0;
        }
        out[0] = (char)(0xE0u | (cp >> 12));
        out[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[2] = (char)(0x80u | (cp & 0x3Fu));
        return 3;
    }
    if (cp <= 0x10FFFFu) {
        out[0] = (char)(0xF0u | (cp >> 18));
        out[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
        out[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[3] = (char)(0x80u | (cp & 0x3Fu));
        return 4;
    }
    return 0;
}

int input_length(const wn_core *c, int node)
{
    return utf8_count(input_text(c, node));
}

const wn_atlas_run *input_run(const wn_core *c, int node, const char *text)
{
    if (c->text_atlas == NULL || text == NULL) {
        return NULL;
    }
    return wn_text_atlas_shape(c->text_atlas, text,
                               wn_core_node_font_family(c, node),
                               wn_core_node_font_size(c, node),
                               wn_core_node_font_weight(c, node));
}

float input_prefix_width(const wn_core *c, int node, const char *text, int upto)
{
    const wn_atlas_run *run = input_run(c, node, text);
    float pen = 0.0f;
    int i;
    if (run == NULL) {
        return 0.0f;
    }
    if (upto > run->count) {
        upto = run->count;
    }
    for (i = 0; i < upto; ++i) {
        pen += run->glyphs[i].advance;
    }
    return pen;
}

int input_line_metrics(const wn_core *c, int node, float *ascent, float *line_height)
{
    wn_text_block block;
    /* The editor line is the unconstrained single-line block for the same
     * ascender/descender sample layout uses ("Mg"). One line model, one cache
     * key. When the backend measure failed, the block still builds a synthetic
     * line box; the editor keeps its historical 1.35*size fallback for that
     * path (input_line_height), so report the block as unavailable. */
    if (wn_text_block_get("Mg", wn_core_node_font_family(c, node),
                           wn_core_node_font_size(c, node),
                           wn_core_node_font_weight(c, node),
                           0.0f, 0.0f, &block) != 0 ||
        !block.measured) {
        return 1;
    }
    if (ascent != NULL) {
        *ascent = block.ascent;
    }
    if (line_height != NULL) {
        *line_height = block.line_height;
    }
    return 0;
}

float input_line_height(const wn_core *c, int node)
{
    float height = 0.0f;
    if (input_line_metrics(c, node, NULL, &height) == 0 && height > 0.0f) {
        return height;
    }
    return wn_core_node_font_size(c, node) * 1.35f;
}

wn_rect input_content_rect(const wn_core *c, int node)
{
    const UiNode *n = &c->nodes[node];
    const wn_rect *r = &c->rects[node];
    wn_rect box;
    box.x = r->x + n->padding[3];
    box.y = r->y + n->padding[0];
    box.w = fmaxf(r->w - n->padding[1] - n->padding[3], 0.0f);
    box.h = fmaxf(r->h - n->padding[0] - n->padding[2], 0.0f);
    return box;
}

int input_has_selection(const wn_core *c, int node)
{
    return c->input_anchor[node] >= 0 &&
           c->input_anchor[node] != c->input_cursor[node];
}

void input_selection_bounds(const wn_core *c, int node, int *start, int *end)
{
    int anchor = c->input_anchor[node];
    int cursor = c->input_cursor[node];
    if (anchor < 0 || anchor == cursor) {
        *start = cursor;
        *end = cursor;
        return;
    }
    *start = anchor < cursor ? anchor : cursor;
    *end = anchor < cursor ? cursor : anchor;
}

void input_update_scroll(wn_core *c, int node)
{
    const WnInputRecord *record = input_record(c, node);
    const char *value;
    wn_rect content;
    float caret;
    float scroll;
    float text_width;
    float max_scroll;
    if (record == NULL || c->input_scroll == NULL) {
        return;
    }
    content = input_content_rect(c, node);
    if (content.w <= 0.0f) {
        c->input_scroll[node] = 0.0f;
        return;
    }
    value = input_text(c, node);
    caret = input_prefix_width(c, node, value, c->input_cursor[node]);
    scroll = c->input_scroll[node];
    if (caret - scroll > content.w - WN_INPUT_CARET_WIDTH) {
        scroll = caret - content.w + WN_INPUT_CARET_WIDTH;
    }
    if (caret - scroll < 0.0f) {
        scroll = caret;
    }
    text_width = input_prefix_width(c, node, value, input_length(c, node));
    max_scroll = text_width + WN_INPUT_CARET_WIDTH - content.w;
    if (max_scroll < 0.0f) {
        max_scroll = 0.0f;
    }
    if (scroll > max_scroll) {
        scroll = max_scroll;
    }
    if (scroll < 0.0f) {
        scroll = 0.0f;
    }
    c->input_scroll[node] = scroll;
}

int wn_core_node_is_input(const wn_core *core, int node)
{
    return input_record(core, node) != NULL;
}

int wn_core_input_focused(const wn_core *core)
{
    return core != NULL ? core->input_focus : -1;
}

const char *wn_core_input_value(const wn_core *core, int node)
{
    if (input_record(core, node) == NULL) {
        return NULL;
    }
    return input_text(core, node);
}

int wn_core_input_state(const wn_core *core, int node, wn_input_state *out)
{
    const WnInputRecord *record;
    const char *value;
    wn_rect content;
    float scroll;
    float caret;
    int start;
    int end;
    if (core == NULL || out == NULL) {
        return -1;
    }
    record = input_record(core, node);
    if (record == NULL) {
        return -1;
    }
    ensure_layout_for_hit((wn_core *)core);
    input_update_scroll((wn_core *)core, node);
    value = input_text(core, node);
    content = input_content_rect(core, node);
    scroll = core->input_scroll[node];
    caret = content.x +
            input_prefix_width(core, node, value, core->input_cursor[node]) - scroll;
    memset(out, 0, sizeof(*out));
    out->value = value;
    out->cursor = core->input_cursor[node];
    out->anchor = core->input_anchor[node];
    out->focused = core->input_focus == node;
    out->max_length = record->max_length;
    out->scroll = scroll;
    {
        float ascent = 0.0f;
        float line_height = 0.0f;
        input_line_metrics(core, node, &ascent, &line_height);
        out->baseline = ascent;
        out->line_height = line_height;
    }
    out->caret_x = caret;
    out->rect = core->rects[node];
    out->content = content;
    input_selection_bounds(core, node, &start, &end);
    if (start < end) {
        float x0 = content.x + input_prefix_width(core, node, value, start) - scroll;
        float x1 = content.x + input_prefix_width(core, node, value, end) - scroll;
        out->selection_x0 = x0;
        out->selection_x1 = x1;
    } else {
        out->selection_x0 = caret;
        out->selection_x1 = caret;
    }
    return 0;
}

/* Copy the generated ui-tree/3 input tables into the core's compact state.
 * Compiled out entirely for documents with no input records. */
char *input_alloc_value(const char *text)
{
    /* Fixed capacity: editing inserts in place up to WN_INPUT_MAX_BYTES. */
    char *buffer = (char *)calloc((size_t)WN_INPUT_MAX_BYTES + 1u, 1u);
    if (buffer != NULL && text != NULL) {
        size_t length = strlen(text);
        if (length > WN_INPUT_MAX_BYTES) {
            length = WN_INPUT_MAX_BYTES;
        }
        memcpy(buffer, text, length);
    }
    return buffer;
}

int build_input_state(wn_core *c)
{
    const wn_document *document = c->doc;
    int i;
    c->input_drag = -1;
    c->caret_blink_ms = wn_now_ms();
    if (document->input_count <= 0) {
        return 0;
    }
    c->input_record_count = document->input_count;
    c->input_records = (WnInputRecord *)calloc(
        (size_t)document->input_count, sizeof(WnInputRecord));
    if (c->input_records == NULL) {
        return -1;
    }
    for (i = 0; i < document->input_count; ++i) {
        const UiInput *spec = &document->inputs[i];
        WnInputRecord *record = &c->input_records[i];
        int node = spec->node;
        record->node = node;
        record->placeholder = spec->placeholder != NULL ? spec->placeholder : "";
        record->max_length = spec->max_length;
        if (record->max_length < 0 || record->max_length > WN_INPUT_MAX_BYTES) {
            record->max_length = WN_INPUT_MAX_BYTES;
        }
        if (node >= 0 && node < c->node_count) {
            const char *value = spec->value != NULL ? spec->value : "";
            c->input_map[node] = i;
            c->input_value[node] = input_alloc_value(value);
            if (c->input_value[node] == NULL) {
                return -1;
            }
            c->input_cursor[node] = utf8_count(value);
            c->input_anchor[node] = -1;
        }
    }
    return 0;
}
