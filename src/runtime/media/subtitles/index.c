/*
 * index.c - stable cue sort, prefix max-end index and seek/lookup queries.
 *
 * Cues are stored sorted by start time; max_end_us[i] is the largest end seen
 * up to i, so an active lookup is a binary search plus a bounded backward scan
 * instead of a full walk after a seek.
 */
#include "media/subtitles/subtitles_internal.h"

#include <string.h>

/* Stable merge sort on start_us only: equal starts keep input order. */
static void merge_runs(wn_subtitle_entry *cues, wn_subtitle_entry *scratch,
                       size_t lo, size_t mid, size_t hi)
{
    size_t i = lo;
    size_t j = mid;
    size_t k = lo;

    while (i < mid && j < hi) {
        if (cues[j].start_us < cues[i].start_us) {
            scratch[k] = cues[j];
            j += 1;
        } else {
            scratch[k] = cues[i];
            i += 1;
        }
        k += 1;
    }
    while (i < mid) {
        scratch[k] = cues[i];
        i += 1;
        k += 1;
    }
    while (j < hi) {
        scratch[k] = cues[j];
        j += 1;
        k += 1;
    }
    memcpy(cues + lo, scratch + lo, (hi - lo) * sizeof(*cues));
}

static void merge_sort(wn_subtitle_entry *cues, wn_subtitle_entry *scratch,
                       size_t lo, size_t hi)
{
    size_t mid;
    if (hi - lo < 2) {
        return;
    }
    mid = lo + (hi - lo) / 2;
    merge_sort(cues, scratch, lo, mid);
    merge_sort(cues, scratch, mid, hi);
    merge_runs(cues, scratch, lo, mid, hi);
}

static void index_cues(wn_subtitles *subtitles)
{
    int64_t max_end = 0;
    uint32_t i;
    for (i = 0; i < subtitles->count; ++i) {
        if (subtitles->cues[i].end_us > max_end) {
            max_end = subtitles->cues[i].end_us;
        }
        subtitles->cues[i].max_end_us = max_end;
    }
}

int subs_index_build(wn_subtitles *subtitles)
{
    wn_subtitle_entry *scratch;
    if (subtitles->count == 0) {
        return 0;
    }
    scratch = (wn_subtitle_entry *)subs_pool_alloc(
        (size_t)subtitles->count * sizeof(*scratch));
    if (scratch == NULL) {
        return -1;
    }
    merge_sort(subtitles->cues, scratch, 0, subtitles->count);
    subs_pool_release(scratch, (size_t)subtitles->count * sizeof(*scratch));
    index_cues(subtitles);
    return 0;
}

int wn_subtitles_cue(const wn_subtitles *subtitles, uint32_t index,
                     wn_subtitle_cue *out)
{
    const wn_subtitle_entry *entry;
    if (subtitles == NULL || out == NULL || index >= subtitles->count) {
        return 0;
    }
    entry = &subtitles->cues[index];
    out->start_us = entry->start_us;
    out->end_us = entry->end_us;
    out->text = subtitles->text + entry->text_offset;
    out->text_length = entry->text_length;
    out->index = index;
    return 1;
}

/* position - offset, saturated so INT64 extremes cannot wrap. */
static int64_t effective_time(int64_t position_us, int64_t offset_us)
{
    if (offset_us > 0 && position_us < INT64_MIN + offset_us) {
        return INT64_MIN;
    }
    if (offset_us < 0 && position_us > INT64_MAX + offset_us) {
        return INT64_MAX;
    }
    return position_us - offset_us;
}

/* First index whose start is strictly after time. */
static uint32_t first_start_after(const wn_subtitles *subtitles, int64_t time_us)
{
    uint32_t lo = 0;
    uint32_t hi = subtitles->count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (subtitles->cues[mid].start_us <= time_us) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo;
}

static void fill_cue(const wn_subtitles *subtitles, uint32_t index,
                     wn_subtitle_cue *out)
{
    const wn_subtitle_entry *entry = &subtitles->cues[index];
    out->start_us = entry->start_us;
    out->end_us = entry->end_us;
    out->text = subtitles->text + entry->text_offset;
    out->text_length = entry->text_length;
    out->index = index;
}

uint32_t wn_subtitles_active(const wn_subtitles *subtitles, int64_t position_us,
                             int64_t offset_us, wn_subtitle_cue *out,
                             uint32_t capacity)
{
    int64_t time_us;
    uint32_t past;
    uint32_t count = 0;
    uint32_t i;

    if (subtitles == NULL || subtitles->count == 0) {
        return 0;
    }
    time_us = effective_time(position_us, offset_us);
    past = first_start_after(subtitles, time_us);
    for (i = past; i > 0; --i) {
        const wn_subtitle_entry *entry = &subtitles->cues[i - 1];
        if (entry->max_end_us <= time_us) {
            break;
        }
        if (entry->end_us > time_us) {
            count += 1;
        }
    }
    if (out != NULL && capacity > 0 && count > 0) {
        /* Backward scanning visits the newest cue first, so track its
         * ascending rank and write only the first capacity ranks. */
        uint32_t remaining = count;
        for (i = past; i > 0; --i) {
            const wn_subtitle_entry *entry = &subtitles->cues[i - 1];
            if (entry->max_end_us <= time_us) {
                break;
            }
            if (entry->end_us <= time_us) {
                continue;
            }
            remaining -= 1;
            if (remaining < capacity) {
                fill_cue(subtitles, i - 1, &out[remaining]);
            }
            if (remaining == 0) {
                break;
            }
        }
    }
    return count;
}

int wn_subtitles_next(const wn_subtitles *subtitles, int64_t position_us,
                      int64_t offset_us, wn_subtitle_cue *out)
{
    int64_t time_us;
    uint32_t index;
    if (subtitles == NULL || out == NULL || subtitles->count == 0) {
        return 0;
    }
    time_us = effective_time(position_us, offset_us);
    index = first_start_after(subtitles, time_us);
    if (index >= subtitles->count) {
        return 0;
    }
    fill_cue(subtitles, index, out);
    return 1;
}
