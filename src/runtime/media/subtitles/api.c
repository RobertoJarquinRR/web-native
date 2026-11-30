/*
 * api.c - small accessors over the parsed subtitle document.
 *
 * These are the read-only queries the media session and the future overlay
 * need; the cue and lookup queries live in index.c.
 */
#include "media/subtitles/subtitles_internal.h"

wn_subtitle_format wn_subtitles_format(const wn_subtitles *subtitles)
{
    if (subtitles == NULL) {
        return WN_SUBTITLE_FORMAT_NONE;
    }
    return (wn_subtitle_format)subtitles->format;
}

uint32_t wn_subtitles_count(const wn_subtitles *subtitles)
{
    return subtitles == NULL ? 0 : subtitles->count;
}

uint32_t wn_subtitles_skipped(const wn_subtitles *subtitles)
{
    return subtitles == NULL ? 0 : subtitles->skipped;
}

const char *wn_subtitles_diagnostic(const wn_subtitles *subtitles)
{
    if (subtitles == NULL || !subtitles->has_diagnostic) {
        return NULL;
    }
    return subtitles->diagnostic;
}
