/*
 * media_subtitles.h - SRT/WebVTT cue parsing, lookup and sidecar tracks
 * (E7a parser, E7b host-selected tracks).
 *
 * Internal to the runtime. Not part of include/webnative.h and not a provider
 * ABI: nothing here is compiled by third parties yet. It exists so the session
 * and the overlay share one deterministic parser, one cue index and one
 * seek/lookup path instead of each inventing its own.
 *
 * E7b tracks are added by the host at runtime (one parsed sidecar per track)
 * and are never read from a document-level <track>: the app already indexes
 * its sidecars and a <track> would force a blob change reserved for another
 * wave (docs/media-roadmap.md, E7b).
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

/* Same load, with the failure reason as a code so a host call can map it to
 * its own wn_status without parsing wn_last_error(). */
typedef enum wn_subtitle_load_status {
    WN_SUBTITLE_LOAD_OK = 0,
    WN_SUBTITLE_LOAD_INVALID = -1, /* NULL or empty path */
    WN_SUBTITLE_LOAD_IO = -2,      /* open/read */
    WN_SUBTITLE_LOAD_PARSE = -3,   /* size, encoding, format or no cues */
    WN_SUBTITLE_LOAD_MEMORY = -4   /* allocation */
} wn_subtitle_load_status;

wn_subtitle_load_status wn_subtitles_load_file_ex(const char *path_utf8,
                                                  wn_subtitles **out);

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

/* ------------------------------------------------- sidecar tracks (E7b) */
/*
 * One set per <video> node. The host adds parsed sidecars (in any order),
 * selects one index or -1 for off, and sets a session delay. Nothing here
 * needs a core, a clock or a renderer, so the resolver is unit-testable on
 * its own (subtitles_test).
 *
 * Ownership:
 *   - wn_subtitle_set_add() takes the parsed document only on success.
 *   - wn_subtitle_set_clear()/free() release every document and every copied
 *     lang/label; the set object itself goes back to the module pool.
 *   - Selecting a track never runs its cues: the overlay asks for the active
 *     set at one position and paints it.
 */

/* One host-added sidecar. lang/label are borrowed from the set. */
typedef struct wn_subtitle_track {
    wn_subtitles *cues;    /* borrowed from the set */
    const char *lang;      /* borrowed, may be NULL */
    const char *label;     /* borrowed, may be NULL */
    int is_default;        /* the host marks a default sidecar */
} wn_subtitle_track;

typedef struct wn_subtitle_set wn_subtitle_set;

#define WN_SUBTITLE_MAX_TRACKS 16
#define WN_SUBTITLE_MAX_ACTIVE 8

/* Returns NULL only on allocation failure. */
wn_subtitle_set *wn_subtitle_set_create(void);
void wn_subtitle_set_free(wn_subtitle_set *set);

/* 0 ok, -1 the set is full, -2 out of memory. Ownership of cues transfers
 * only on success (0). lang/label are copied when non-NULL. */
int wn_subtitle_set_add(wn_subtitle_set *set, wn_subtitles *cues,
                        const char *lang, const char *label, int is_default);

/* Releases every track and turns selection off. The delay is kept: it is a
 * session preference, not part of the track list. */
void wn_subtitle_set_clear(wn_subtitle_set *set);

int wn_subtitle_set_count(const wn_subtitle_set *set);

/* Copies one descriptor (the pointers stay borrowed from the set).
 * Returns 1 on success, 0 for an invalid set or index. */
int wn_subtitle_set_track(const wn_subtitle_set *set, int index,
                          wn_subtitle_track *out);

/* -1 turns subtitles off; 0..count-1 selects that track. A newly added
 * is_default track becomes selected while nothing is selected. Returns 0, or
 * -1 for an invalid index. */
int wn_subtitle_set_select(wn_subtitle_set *set, int index);
int wn_subtitle_set_selected(const wn_subtitle_set *set);

/* Delay in microseconds, applied as position - delay like E7a. */
void wn_subtitle_set_delay(wn_subtitle_set *set, int64_t delay_us);
int64_t wn_subtitle_set_delay_us(const wn_subtitle_set *set);

/* Cues active at position_us after the delay, in start order. Returns the
 * total count even when capacity is smaller; out may be NULL with capacity
 * 0. Off or an empty set returns 0. */
uint32_t wn_subtitle_set_active(const wn_subtitle_set *set, int64_t position_us,
                                wn_subtitle_cue *out, uint32_t capacity);

/* One summary of the active set for the overlay and its change callback.
 * signature is a stable hash of the selected track and the active cue indices:
 * it changes exactly when the visible cue set changes. */
typedef struct wn_subtitle_state {
    int active;
    uint32_t count;
    uint64_t signature;
    int64_t start_us;   /* min start of the active cues (cue time) */
    int64_t end_us;     /* max end of the active cues (cue time) */
} wn_subtitle_state;

void wn_subtitle_set_state(const wn_subtitle_set *set, int64_t position_us,
                           wn_subtitle_state *out);

/* Test-only accounting: live objects and bytes owned by this module. Both are
 * zero after free and after every failed parse; the media suite uses them for
 * the repeated-load leak gate. Not thread-safe, not part of any ABI. */
uint32_t wn_subtitles_live_objects(void);
size_t wn_subtitles_live_bytes(void);

#if defined(__cplusplus)
}
#endif

#endif /* WN_MEDIA_SUBTITLES_H */
