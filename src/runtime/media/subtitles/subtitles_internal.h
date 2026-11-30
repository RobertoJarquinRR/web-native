/*
 * subtitles_internal.h - private surface shared by the subtitle module parts.
 *
 * The public-to-runtime API stays in media/media_subtitles.h; nothing here is
 * exported to providers or hosts. The struct layout is private to
 * media/subtitles/ so the parser can own the text pool and the index can
 * binary-search the same array without copying cues.
 */
#ifndef WN_MEDIA_SUBTITLES_INTERNAL_H
#define WN_MEDIA_SUBTITLES_INTERNAL_H

#include <stddef.h>
#include <stdint.h>

#include "media/media_subtitles.h"

#define SUBS_DIAG_CAP 192

typedef struct wn_subtitle_entry {
    int64_t start_us;
    int64_t end_us;
    int64_t max_end_us;   /* max end of cues[0..this], for the lookup scan */
    uint32_t text_offset;
    uint32_t text_length;
} wn_subtitle_entry;

struct wn_subtitles {
    wn_subtitle_entry *cues;
    uint32_t count;
    uint32_t capacity;
    char *text;
    size_t text_size;      /* bytes used, including each NUL terminator */
    size_t text_capacity;
    uint32_t skipped;
    uint32_t format;
    int has_diagnostic;
    char diagnostic[SUBS_DIAG_CAP];
};

/* pool.c - allocation and test-only live accounting. */
void *subs_pool_alloc(size_t size);
void subs_pool_release(void *block, size_t size);
void *subs_pool_realloc(void *block, size_t old_size, size_t new_size);
void subs_pool_object_created(void);
void subs_pool_object_released(void);

/* index.c - stable sort plus the prefix max-end cue index. */
int subs_index_build(wn_subtitles *subtitles);

#endif /* WN_MEDIA_SUBTITLES_INTERNAL_H */
