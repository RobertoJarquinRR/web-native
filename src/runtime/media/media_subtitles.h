/*
 * media_subtitles.h - SRT/WebVTT cue parsing and lookup (E7a).
 *
 * Internal to the runtime. Not part of include/webnative.h and not a provider
 * ABI: nothing here is compiled by third parties yet. It exists so the session
 * and the future overlay share one deterministic parser, one cue index and one
 * seek/lookup path instead of each inventing its own.
 *
 * Contract (docs/media-v1.md §6):
 *   - Cue boundaries are microseconds on the media timeline.
 *   - Text is plain UTF-8. Multi-line cue text keeps its '\n' separators.
 *   - Cues are stored sorted by start time (stable on ties).
 *   - The delay is applied at lookup time, never by rewriting the cues.
 *   - A malformed cue is skipped and counted; it never aborts the file.
 *
 * Formats and limits:
 *   - SRT:    "HH:MM:SS,mmm --> HH:MM:SS,mmm" (hours required).
 *   - WebVTT: "MM:SS.mmm" or "HH:MM:SS.mmm" plus optional settings after the
 *             arrow; a "WEBVTT" header (BOM allowed) selects this parser.
 *   - Both accept ',' or '.' for the millisecond separator, and either
 *     CRLF or LF line endings.
 *   - Files larger than WN_SUBTITLE_MAX_BYTES are rejected before parsing.
 *   - The whole file must be valid UTF-8 (no NUL, no overlongs, no
 *     surrogates). Invalid encoding is a file error, not a skipped cue.
 *   - Only simple <i>, <b> and <u> tags are stripped from cue text. Every
 *     other tag (ASS "{\an8}", WebVTT "<c>") is kept verbatim.
 *   - WebVTT NOTE/STYLE/REGION blocks are not parsed in this wave; they are
 *     counted as skipped cues instead of silently becoming cues.
 */
#ifndef WN_MEDIA_SUBTITLES_H
#define WN_MEDIA_SUBTITLES_H

#include <stddef.h>
#include <stdint.h>

#if defined(__cplusplus)
extern "C" {
#endif

/* Hard input cap. Checked before any allocation/read for the file path. */
#define WN_SUBTITLE_MAX_BYTES (16u * 1024u * 1024u)

/* ABI wn_node_media_set_subtitle_delay() is milliseconds; every lookup here
 * takes microseconds so the index never loses precision. */
#define WN_SUBTITLE_MS_TO_US(ms) ((int64_t)(ms) * 1000)

typedef enum wn_subtitle_format {
    WN_SUBTITLE_FORMAT_NONE = 0,
    WN_SUBTITLE_FORMAT_SRT = 1,
    WN_SUBTITLE_FORMAT_VTT = 2
} wn_subtitle_format;

/* One cue, borrowed from the owning wn_subtitles. "text" is NUL-terminated
 * UTF-8 and lives until wn_subtitles_free(); text_length excludes the NUL. */
typedef struct wn_subtitle_cue {
    int64_t start_us;
    int64_t end_us;
    const char *text;
    uint32_t text_length;
    uint32_t index;       /* position in the sorted cue array */
} wn_subtitle_cue;

typedef struct wn_subtitles wn_subtitles;

/* Parses SRT or WebVTT from memory (auto-detected). Returns NULL and sets
 * wn_last_error() for an empty/oversized/invalid-UTF-8 payload or when no cue
 * survives. Malformed cues inside an otherwise valid file are counted in
 * wn_subtitles_skipped() instead. */
wn_subtitles *wn_subtitles_parse(const void *data, size_t size);

/* Reads and parses a local file. Same cap and errors as wn_subtitles_parse()
 * plus open/read failures. Path is UTF-8/ANSI like every other engine path. */
wn_subtitles *wn_subtitles_load_file(const char *path_utf8);

/* Safe on NULL. Frees the cue array and the text pool. */
void wn_subtitles_free(wn_subtitles *subtitles);

wn_subtitle_format wn_subtitles_format(const wn_subtitles *subtitles);
uint32_t wn_subtitles_count(const wn_subtitles *subtitles);
/* Cues dropped as malformed (bad timing line, inverted/negative range, no
 * text). A non-NULL diagnostic describes the first drop with its line. */
uint32_t wn_subtitles_skipped(const wn_subtitles *subtitles);
const char *wn_subtitles_diagnostic(const wn_subtitles *subtitles);

/* Copies cue index (0..count-1). Returns 1 on success, 0 on a bad index. */
int wn_subtitles_cue(const wn_subtitles *subtitles, uint32_t index,
                     wn_subtitle_cue *out);

/* All cues active at position_us after applying offset_us.
 *
 * Effective time is position - offset, so a positive offset delays subtitles
 * and a negative one advances them. A cue is active while
 * start <= effective < end (start inclusive, end exclusive).
 *
 * Returns the total number of active cues even when capacity is smaller;
 * writes at most capacity cues to out, in start order. Binary search finds
 * the first cue past the time and a prefix max-end array stops the backward
 * scan, so a seek never walks the whole file. out may be NULL with capacity
 * 0 to only count. */
uint32_t wn_subtitles_active(const wn_subtitles *subtitles, int64_t position_us,
                             int64_t offset_us, wn_subtitle_cue *out,
                             uint32_t capacity);

/* First cue that starts strictly after the effective time, for overlay
 * scheduling. Same offset rule as wn_subtitles_active(). Returns 1 and fills
 * out, or 0 when no cue remains. */
int wn_subtitles_next(const wn_subtitles *subtitles, int64_t position_us,
                      int64_t offset_us, wn_subtitle_cue *out);

/* Test-only accounting: live objects and bytes owned by this module. Both are
 * zero after free and after every failed parse; the media suite uses them for
 * the repeated-load leak gate. Not thread-safe, not part of any ABI. */
uint32_t wn_subtitles_live_objects(void);
size_t wn_subtitles_live_bytes(void);

#if defined(__cplusplus)
}
#endif

#endif /* WN_MEDIA_SUBTITLES_H */
