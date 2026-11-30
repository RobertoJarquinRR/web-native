/*
 * text.c - mutable text and image source overrides for compiled/cloned nodes.
 *
 * The compiled UiNode is never mutated for text: an override string replaces
 * it at read time and invalidates layout. Control characters are rejected
 * before allocation so the text backend never sees them.
 */
#include "model_internal.h"
#include "wn_internal.h"

/* ------------------------------------------------------------- text cache */

static int text_supported(const wn_core *c, int node, const char *text)
{
    (void)c;
    (void)node;
    if (text == NULL) {
        return 0;
    }
    for (const unsigned char *p = (const unsigned char *)text; *p != '\0'; ++p) {
        if (*p < 0x20 && *p != '\t') {
            return 0;
        }
    }
    return 1;
}

int wn_core_text_override_supported(const wn_core *core, int node, const char *text)
{
    if (core == NULL || !wn_core_node_is_alive(core, node) ||
        core->nodes[node].kind != R2_NODE_TEXT) {
        return -1;
    }
    if (text == NULL) {
        return -1;
    }
    return text_supported(core, node, text) ? 0 : 1;
}

int wn_core_set_text(wn_core *core, int node, const char *text)
{
    char *copy;
    if (core == NULL || !wn_core_node_is_alive(core, node) ||
        core->nodes[node].kind != R2_NODE_TEXT || text == NULL) {
        return -1;
    }
    if (!text_supported(core, node, text)) {
        return 1;
    }
    copy = wn_strdup_(text);
    if (copy == NULL) {
        return -1;
    }
    wn_free_(core->text_override[node]);
    core->text_override[node] = copy;
    core->dirty = 1;
    core->needs_layout = 1;
    return 0;
}
