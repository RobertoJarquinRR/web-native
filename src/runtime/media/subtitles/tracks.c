/*
 * tracks.c - the host-selected sidecar list and the active-set resolver.
 *
 * One wn_subtitle_set belongs to one <video> node. It owns the parsed
 * documents (so the overlay never re-parses a file), the per-track metadata
 * and the session delay. The resolver is a thin wrapper over the E7a cue index:
 * the delay is applied at lookup and the selection only decides which document
 * the index is asked about.
 *
 * The set is created, filled and queried from the UI thread only. Allocation
 * goes through subs_pool_* so the test-only live counters stay exact.
 */
#include "media/subtitles/subtitles_internal.h"

#include <string.h>

typedef struct WnSubtitleTrackRec {
    wn_subtitles *cues;
    char *lang;
    size_t lang_bytes;
    char *label;
    size_t label_bytes;
    int is_default;
} WnSubtitleTrackRec;

struct wn_subtitle_set {
    WnSubtitleTrackRec *tracks;
    int count;
    int capacity;
    int selected;          /* -1 = off */
    int64_t delay_us;
};

static char *copy_string(const char *value, size_t *bytes_out)
{
    size_t bytes;
    char *copy;
    if (value == NULL) {
        return NULL;
    }
    bytes = strlen(value) + 1;
    copy = (char *)subs_pool_alloc(bytes);
    if (copy == NULL) {
        return NULL;
    }
    memcpy(copy, value, bytes);
    *bytes_out = bytes;
    return copy;
}

static void release_track(WnSubtitleTrackRec *track)
{
    if (track->cues != NULL) {
        wn_subtitles_free(track->cues);
        track->cues = NULL;
    }
    subs_pool_release(track->lang, track->lang_bytes);
    subs_pool_release(track->label, track->label_bytes);
    track->lang = NULL;
    track->label = NULL;
    track->lang_bytes = 0;
    track->label_bytes = 0;
    track->is_default = 0;
}

wn_subtitle_set *wn_subtitle_set_create(void)
{
    wn_subtitle_set *set =
        (wn_subtitle_set *)subs_pool_alloc(sizeof(*set));
    if (set == NULL) {
        return NULL;
    }
    memset(set, 0, sizeof(*set));
    set->selected = -1;
    subs_pool_object_created();
    return set;
}

void wn_subtitle_set_free(wn_subtitle_set *set)
{
    int i;
    if (set == NULL) {
        return;
    }
    for (i = 0; i < set->count; ++i) {
        release_track(&set->tracks[i]);
    }
    subs_pool_release(set->tracks,
                      (size_t)set->capacity * sizeof(*set->tracks));
    subs_pool_object_released();
    subs_pool_release(set, sizeof(*set));
}

int wn_subtitle_set_add(wn_subtitle_set *set, wn_subtitles *cues,
                        const char *lang, const char *label, int is_default)
{
    WnSubtitleTrackRec *track;
    char *lang_copy = NULL;
    char *label_copy = NULL;
    size_t lang_bytes = 0;
    size_t label_bytes = 0;

    if (set == NULL || cues == NULL) {
        return -1;
    }
    if (set->count >= WN_SUBTITLE_MAX_TRACKS) {
        return -1;
    }
    if (lang != NULL) {
        lang_copy = copy_string(lang, &lang_bytes);
        if (lang_copy == NULL) {
            return -2;
        }
    }
    if (label != NULL) {
        label_copy = copy_string(label, &label_bytes);
        if (label_copy == NULL) {
            subs_pool_release(lang_copy, lang_bytes);
            return -2;
        }
    }
    if (set->count == set->capacity) {
        int capacity = set->capacity == 0 ? 4 : set->capacity * 2;
        WnSubtitleTrackRec *grown;
        if (capacity > WN_SUBTITLE_MAX_TRACKS) {
            capacity = WN_SUBTITLE_MAX_TRACKS;
        }
        grown = (WnSubtitleTrackRec *)subs_pool_realloc(
            set->tracks, (size_t)set->capacity * sizeof(*set->tracks),
            (size_t)capacity * sizeof(*set->tracks));
        if (grown == NULL) {
            subs_pool_release(lang_copy, lang_bytes);
            subs_pool_release(label_copy, label_bytes);
            return -2;
        }
        set->tracks = grown;
        set->capacity = capacity;
    }
    track = &set->tracks[set->count];
    track->cues = cues;
    track->lang = lang_copy;
    track->lang_bytes = lang_bytes;
    track->label = label_copy;
    track->label_bytes = label_bytes;
    track->is_default = is_default != 0 ? 1 : 0;
    set->count += 1;
    /* A default sidecar takes over only while nothing is selected: adding one
     * later must not steal an explicit host choice. */
    if (track->is_default && set->selected < 0) {
        set->selected = set->count - 1;
    }
    return 0;
}

void wn_subtitle_set_clear(wn_subtitle_set *set)
{
    int i;
    if (set == NULL) {
        return;
    }
    for (i = 0; i < set->count; ++i) {
        release_track(&set->tracks[i]);
    }
    set->count = 0;
    set->selected = -1;
}

int wn_subtitle_set_count(const wn_subtitle_set *set)
{
    return set == NULL ? 0 : set->count;
}

int wn_subtitle_set_track(const wn_subtitle_set *set, int index,
                          wn_subtitle_track *out)
{
    const WnSubtitleTrackRec *track;
    if (set == NULL || out == NULL || index < 0 || index >= set->count) {
        return 0;
    }
    track = &set->tracks[index];
    out->cues = track->cues;
    out->lang = track->lang;
    out->label = track->label;
    out->is_default = track->is_default;
    return 1;
}

int wn_subtitle_set_select(wn_subtitle_set *set, int index)
{
    if (set == NULL) {
        return -1;
    }
    if (index < -1 || index >= set->count) {
        return -1;
    }
    set->selected = index;
    return 0;
}

int wn_subtitle_set_selected(const wn_subtitle_set *set)
{
    if (set == NULL || set->count == 0) {
        return -1;
    }
    return set->selected;
}

void wn_subtitle_set_delay(wn_subtitle_set *set, int64_t delay_us)
{
    if (set != NULL) {
        set->delay_us = delay_us;
    }
}

int64_t wn_subtitle_set_delay_us(const wn_subtitle_set *set)
{
    return set == NULL ? 0 : set->delay_us;
}

static const wn_subtitles *selected_cues(const wn_subtitle_set *set)
{
    if (set == NULL || set->selected < 0 || set->selected >= set->count) {
        return NULL;
    }
    return set->tracks[set->selected].cues;
}

uint32_t wn_subtitle_set_active(const wn_subtitle_set *set, int64_t position_us,
                                wn_subtitle_cue *out, uint32_t capacity)
{
    return wn_subtitles_active(selected_cues(set), position_us,
                               set != NULL ? set->delay_us : 0, out, capacity);
}

/* FNV-1a over the selected slot and every active cue index. Selection is part
 * of the hash so switching tracks with the same cue indices still reports a
 * change; 0 means "nothing visible". */
#define SIGNATURE_OFFSET 1469598103934665603ull
#define SIGNATURE_PRIME 1099511628211ull

void wn_subtitle_set_state(const wn_subtitle_set *set, int64_t position_us,
                           wn_subtitle_state *out)
{
    wn_subtitle_cue cues[WN_SUBTITLE_MAX_ACTIVE];
    uint32_t total;
    uint32_t count;
    uint32_t i;
    uint64_t signature = SIGNATURE_OFFSET;

    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (set == NULL || set->selected < 0) {
        return;
    }
    total = wn_subtitle_set_active(set, position_us, cues,
                                   WN_SUBTITLE_MAX_ACTIVE);
    if (total == 0) {
        return;
    }
    count = total < WN_SUBTITLE_MAX_ACTIVE ? total : WN_SUBTITLE_MAX_ACTIVE;
    out->active = 1;
    out->count = count;
    out->start_us = cues[0].start_us;
    out->end_us = cues[0].end_us;
    for (i = 0; i < count; ++i) {
        signature ^= (uint64_t)cues[i].index + 1u;
        signature *= SIGNATURE_PRIME;
        if (cues[i].start_us < out->start_us) {
            out->start_us = cues[i].start_us;
        }
        if (cues[i].end_us > out->end_us) {
            out->end_us = cues[i].end_us;
        }
    }
    signature ^= (uint64_t)(set->selected + 1);
    signature *= SIGNATURE_PRIME;
    if (signature == 0) {
        signature = 1; /* 0 is reserved for "no active set" */
    }
    out->signature = signature;
}
