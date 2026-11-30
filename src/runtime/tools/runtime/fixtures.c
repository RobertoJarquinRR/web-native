/*
 * fixtures.c - node lookup helpers for the named runtime_r2 fixtures.
 *
 * The demos target stable names/classes in the test documents; these helpers
 * keep that knowledge in one place instead of scattering string literals.
 */
#include "tools/runtime/runtime_private.h"

#include <string.h>

int r2_first_interactive_node(void)
{
    for (int i = 0; i < g_document->node_count; ++i) {
        if (g_document->nodes[i].action != ACTION_NONE) {
            return i;
        }
    }
    return -1;
}

int r2_first_input_node(void)
{
    for (int i = 0; i < g_document->node_count; ++i) {
        if (g_document->nodes[i].kind == R2_NODE_INPUT) {
            return i;
        }
    }
    return -1;
}

int r2_find_node_contains(const char *fragment)
{
    for (int i = 0; i < g_document->node_count; ++i) {
        if (strstr(g_document->names[i], fragment)) {
            return i;
        }
    }
    return -1;
}
