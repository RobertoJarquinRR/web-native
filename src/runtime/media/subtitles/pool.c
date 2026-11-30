/*
 * pool.c - subtitle allocation and the test-only live counters.
 *
 * Every block the module owns goes through here so wn_subtitles_live_bytes()
 * and wn_subtitles_live_objects() stay exact after free and after every failed
 * parse. Plain counters: parsing and lookup are single-threaded UI work.
 */
#include "media/subtitles/subtitles_internal.h"

#include <stdlib.h>

static size_t g_live_bytes;
static uint32_t g_live_objects;

void *subs_pool_alloc(size_t size)
{
    void *block;
    if (size == 0) {
        return NULL;
    }
    block = malloc(size);
    if (block != NULL) {
        g_live_bytes += size;
    }
    return block;
}

void subs_pool_release(void *block, size_t size)
{
    if (block == NULL) {
        return;
    }
    if (g_live_bytes >= size) {
        g_live_bytes -= size;
    } else {
        g_live_bytes = 0;
    }
    free(block);
}

void *subs_pool_realloc(void *block, size_t old_size, size_t new_size)
{
    void *grown;
    if (new_size == 0) {
        subs_pool_release(block, old_size);
        return NULL;
    }
    grown = realloc(block, new_size);
    if (grown == NULL) {
        return NULL;
    }
    if (new_size >= old_size) {
        g_live_bytes += new_size - old_size;
    } else {
        g_live_bytes -= old_size - new_size;
    }
    return grown;
}

void subs_pool_object_created(void)
{
    g_live_objects += 1;
}

void subs_pool_object_released(void)
{
    if (g_live_objects > 0) {
        g_live_objects -= 1;
    }
}

uint32_t wn_subtitles_live_objects(void)
{
    return g_live_objects;
}

size_t wn_subtitles_live_bytes(void)
{
    return g_live_bytes;
}
