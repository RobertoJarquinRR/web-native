/*
 * media_subtitles.c - SRT/WebVTT cue parsing and lookup (E7a).
 *
 * One pass over the bytes: validate UTF-8, split into blank-line separated
 * blocks, parse each block independently and skip the malformed ones with a
 * line-numbered diagnostic. Surviving cues are stable-sorted by start time and
 * indexed with a prefix max-end array so active lookups are binary search plus
 * a bounded backward scan.
 */
#include "media/media_subtitles.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wn_internal.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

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

/* Test-only accounting (wn_subtitles_live_*). Plain counters: parsing and
 * lookup are single-threaded UI work in this wave. */
static size_t g_live_bytes;
static uint32_t g_live_objects;

static void *subs_alloc(size_t size)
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

static void subs_release(void *block, size_t size)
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

static void *subs_realloc(void *block, size_t old_size, size_t new_size)
{
    void *grown;
    if (new_size == 0) {
        subs_release(block, old_size);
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

typedef struct subs_line {
    const char *data;
    size_t len;
    uint32_t number;
} subs_line;

typedef struct subs_reader {
    const char *data;
    size_t size;
    size_t pos;
    uint32_t line;
} subs_reader;

static int reader_next(subs_reader *reader, subs_line *out)
{
    const char *start;
    const char *newline;
    size_t len;

    if (reader->pos >= reader->size) {
        return 0;
    }
    start = reader->data + reader->pos;
    newline = (const char *)memchr(start, '\n', reader->size - reader->pos);
    if (newline != NULL) {
        len = (size_t)(newline - start);
        reader->pos += len + 1;
    } else {
        len = reader->size - reader->pos;
        reader->pos = reader->size;
    }
    if (len > 0 && start[len - 1] == '\r') {
        len -= 1;
    }
    out->data = start;
    out->len = len;
    out->number = reader->line;
    reader->line += 1;
    return 1;
}

/* Strict UTF-8: rejects NUL, overlongs, UTF-16 surrogates and > U+10FFFF. */
static int utf8_valid(const unsigned char *data, size_t size, size_t *bad_offset)
{
    size_t i = 0;
    while (i < size) {
        unsigned char c = data[i];
        if (c == 0) {
            break;
        }
        if (c < 0x80) {
            i += 1;
            continue;
        }
        if (c >= 0xC2 && c <= 0xDF) {
            if (i + 1 >= size || (data[i + 1] & 0xC0) != 0x80) {
                break;
            }
            i += 2;
            continue;
        }
        if (c == 0xE0) {
            if (i + 2 >= size || data[i + 1] < 0xA0 || data[i + 1] > 0xBF ||
                (data[i + 2] & 0xC0) != 0x80) {
                break;
            }
            i += 3;
            continue;
        }
        if ((c >= 0xE1 && c <= 0xEC) || c == 0xEE || c == 0xEF) {
            if (i + 2 >= size || (data[i + 1] & 0xC0) != 0x80 ||
                (data[i + 2] & 0xC0) != 0x80) {
                break;
            }
            i += 3;
            continue;
        }
        if (c == 0xED) {
            if (i + 2 >= size || data[i + 1] < 0x80 || data[i + 1] > 0x9F ||
                (data[i + 2] & 0xC0) != 0x80) {
                break;
            }
            i += 3;
            continue;
        }
        if (c == 0xF0) {
            if (i + 3 >= size || data[i + 1] < 0x90 || data[i + 1] > 0xBF ||
                (data[i + 2] & 0xC0) != 0x80 || (data[i + 3] & 0xC0) != 0x80) {
                break;
            }
            i += 4;
            continue;
        }
        if (c >= 0xF1 && c <= 0xF3) {
            if (i + 3 >= size || (data[i + 1] & 0xC0) != 0x80 ||
                (data[i + 2] & 0xC0) != 0x80 || (data[i + 3] & 0xC0) != 0x80) {
                break;
            }
            i += 4;
            continue;
        }
        if (c == 0xF4) {
            if (i + 3 >= size || data[i + 1] < 0x80 || data[i + 1] > 0x8F ||
                (data[i + 2] & 0xC0) != 0x80 || (data[i + 3] & 0xC0) != 0x80) {
                break;
            }
            i += 4;
            continue;
        }
        break;
    }
    if (i == size) {
        return 1;
    }
    if (bad_offset != NULL) {
        *bad_offset = i;
    }
    return 0;
}

static uint32_t detect_format(const unsigned char *data, size_t size)
{
    if (size >= 6 && memcmp(data, "WEBVTT", 6) == 0) {
        if (size == 6 || data[6] == ' ' || data[6] == '\t' ||
            data[6] == '\r' || data[6] == '\n') {
            return WN_SUBTITLE_FORMAT_VTT;
        }
    }
    return WN_SUBTITLE_FORMAT_SRT;
}

static const char *trim_left(const char *begin, const char *end)
{
    while (begin < end && (*begin == ' ' || *begin == '\t')) {
        begin += 1;
    }
    return begin;
}

static const char *trim_right(const char *begin, const char *end)
{
    while (end > begin && (end[-1] == ' ' || end[-1] == '\t')) {
        end -= 1;
    }
    return end;
}

static const char *find_arrow(const char *begin, const char *end)
{
    size_t len = (size_t)(end - begin);
    size_t i;
    if (len < 3) {
        return NULL;
    }
    for (i = 0; i + 3 <= len; ++i) {
        if (begin[i] == '-' && begin[i + 1] == '-' && begin[i + 2] == '>') {
            return begin + i;
        }
    }
    return NULL;
}

static int line_has(const subs_line *line, const char *needle)
{
    size_t n = strlen(needle);
    size_t i;
    if (n == 0 || line->len < n) {
        return 0;
    }
    for (i = 0; i + n <= line->len; ++i) {
        if (memcmp(line->data + i, needle, n) == 0) {
            return 1;
        }
    }
    return 0;
}

static int read_digits(const char **cursor, const char *end, int max_digits,
                       int *out)
{
    const char *p = *cursor;
    int value = 0;
    int digits = 0;

    while (p < end && *p >= '0' && *p <= '9' && digits < max_digits) {
        value = value * 10 + (*p - '0');
        p += 1;
        digits += 1;
    }
    if (digits == 0) {
        return 0;
    }
    *cursor = p;
    *out = value;
    return 1;
}

/* [HH:]MM:SS[,.]mmm with exactly three millisecond digits. A leading sign is
 * recognised so a negative cue can be rejected with a precise diagnostic. */
static int parse_timestamp(const char *begin, const char *end,
                           int require_hours, int64_t *out_us)
{
    const char *p = begin;
    int negative = 0;
    int parts[3] = {0, 0, 0};
    int count = 0;
    int ms = 0;
    int64_t hours;
    int64_t minutes;
    int64_t seconds;
    int64_t total;

    if (p >= end) {
        return 0;
    }
    if (*p == '-' || *p == '+') {
        negative = (*p == '-');
        p += 1;
    }
    for (;;) {
        int value = 0;
        if (!read_digits(&p, end, 3, &value)) {
            return 0;
        }
        if (count >= 3) {
            return 0;
        }
        parts[count] = value;
        count += 1;
        if (p < end && *p == ':') {
            p += 1;
            continue;
        }
        break;
    }
    if (require_hours) {
        if (count != 3) {
            return 0;
        }
    } else if (count < 2 || count > 3) {
        return 0;
    }
    if (p >= end || (*p != ',' && *p != '.')) {
        return 0;
    }
    p += 1;
    for (int i = 0; i < 3; ++i) {
        if (p >= end || *p < '0' || *p > '9') {
            return 0;
        }
        ms = ms * 10 + (*p - '0');
        p += 1;
    }
    if (p != end) {
        return 0;
    }
    if (count == 3) {
        hours = parts[0];
        minutes = parts[1];
        seconds = parts[2];
    } else {
        hours = 0;
        minutes = parts[0];
        seconds = parts[1];
    }
    if (minutes >= 60 || seconds >= 60) {
        return 0;
    }
    total = ((hours * 3600 + minutes * 60 + seconds) * 1000 + ms) * 1000;
    *out_us = negative ? -total : total;
    return 1;
}

typedef struct subs_block {
    subs_line *lines;
    size_t count;
    size_t capacity;
} subs_block;

static void block_reset(subs_block *block)
{
    block->count = 0;
}

static int block_push(subs_block *block, const subs_line *line)
{
    if (block->count == block->capacity) {
        size_t capacity = block->capacity == 0 ? 8 : block->capacity * 2;
        subs_line *grown = (subs_line *)subs_realloc(
            block->lines, block->capacity * sizeof(subs_line),
            capacity * sizeof(subs_line));
        if (grown == NULL) {
            return -1;
        }
        block->lines = grown;
        block->capacity = capacity;
    }
    block->lines[block->count] = *line;
    block->count += 1;
    return 0;
}

static void subs_skip(wn_subtitles *subtitles, uint32_t line_number,
                      const char *reason)
{
    subtitles->skipped += 1;
    if (!subtitles->has_diagnostic) {
        subtitles->has_diagnostic = 1;
        (void)snprintf(subtitles->diagnostic, sizeof(subtitles->diagnostic),
                       "line %u: %s", line_number, reason);
    }
}

static size_t style_tag_length(const char *p, size_t avail)
{
    size_t i = 1;
    char c;
    if (avail < 3) {
        return 0;
    }
    if (p[1] == '/') {
        i = 2;
    }
    if (i >= avail) {
        return 0;
    }
    c = p[i];
    if (c != 'i' && c != 'I' && c != 'b' && c != 'B' && c != 'u' &&
        c != 'U') {
        return 0;
    }
    i += 1;
    if (i >= avail || p[i] != '>') {
        return 0;
    }
    return i + 1;
}

/* Strips only <i>, <b>, <u> and their closing forms. Everything else is
 * verbatim: no HTML entities, no ASS override tags, no WebVTT voice tags. */
static size_t strip_style_tags(const char *src, size_t len, char *dst)
{
    size_t i = 0;
    size_t written = 0;
    while (i < len) {
        if (src[i] == '<') {
            size_t skip = style_tag_length(src + i, len - i);
            if (skip != 0) {
                i += skip;
                continue;
            }
        }
        dst[written] = src[i];
        written += 1;
        i += 1;
    }
    return written;
}

static int pool_append(wn_subtitles *subtitles, const char *text, size_t len,
                       uint32_t *out_offset)
{
    size_t need;
    if (subtitles->text_size > (size_t)-1 - len - 1) {
        return -1;
    }
    need = subtitles->text_size + len + 1;
    if (need > subtitles->text_capacity) {
        size_t capacity = subtitles->text_capacity == 0
                              ? 256
                              : subtitles->text_capacity;
        char *grown;
        while (capacity < need) {
            if (capacity > (size_t)-1 / 2) {
                capacity = need;
                break;
            }
            capacity *= 2;
        }
        grown = (char *)subs_realloc(subtitles->text,
                                     subtitles->text_capacity, capacity);
        if (grown == NULL) {
            return -1;
        }
        subtitles->text = grown;
        subtitles->text_capacity = capacity;
    }
    memcpy(subtitles->text + subtitles->text_size, text, len);
    subtitles->text[subtitles->text_size + len] = '\0';
    *out_offset = (uint32_t)subtitles->text_size;
    subtitles->text_size += len + 1;
    return 0;
}

static int cue_append(wn_subtitles *subtitles, int64_t start_us, int64_t end_us,
                      uint32_t text_offset, uint32_t text_length)
{
    if (subtitles->count == subtitles->capacity) {
        uint32_t capacity = subtitles->capacity == 0
                                ? 8
                                : subtitles->capacity * 2;
        wn_subtitle_entry *grown = (wn_subtitle_entry *)subs_realloc(
            subtitles->cues,
            (size_t)subtitles->capacity * sizeof(wn_subtitle_entry),
            (size_t)capacity * sizeof(wn_subtitle_entry));
        if (grown == NULL) {
            return -1;
        }
        subtitles->cues = grown;
        subtitles->capacity = capacity;
    }
    subtitles->cues[subtitles->count].start_us = start_us;
    subtitles->cues[subtitles->count].end_us = end_us;
    subtitles->cues[subtitles->count].max_end_us = end_us;
    subtitles->cues[subtitles->count].text_offset = text_offset;
    subtitles->cues[subtitles->count].text_length = text_length;
    subtitles->count += 1;
    return 0;
}

static int parse_block(wn_subtitles *subtitles, const subs_block *block)
{
    const subs_line *timing;
    const char *arrow;
    const char *left_begin;
    const char *left_end;
    const char *right_begin;
    const char *right_end;
    int64_t start_us = 0;
    int64_t end_us = 0;
    size_t first_text;
    size_t last_text;
    size_t total = 0;
    size_t offset = 0;
    size_t text_length;
    char *scratch;
    uint32_t text_offset = 0;

    if (block->count == 0) {
        return 0;
    }
    if (line_has(&block->lines[0], "-->")) {
        timing = &block->lines[0];
        first_text = 1;
    } else {
        if (block->count < 2) {
            subs_skip(subtitles, block->lines[0].number,
                      "cue has no timing line");
            return 0;
        }
        timing = &block->lines[1];
        first_text = 2;
    }
    arrow = find_arrow(timing->data, timing->data + timing->len);
    if (arrow == NULL) {
        subs_skip(subtitles, timing->number, "timing line has no -->");
        return 0;
    }
    left_begin = trim_left(timing->data, arrow);
    left_end = trim_right(left_begin, arrow);
    right_begin = trim_left(arrow + 3, timing->data + timing->len);
    right_end = right_begin;
    while (right_end < timing->data + timing->len && *right_end != ' ' &&
           *right_end != '\t') {
        right_end += 1;
    }
    right_end = trim_right(right_begin, right_end);
    if (left_begin == left_end || right_begin == right_end ||
        !parse_timestamp(left_begin, left_end,
                         subtitles->format == WN_SUBTITLE_FORMAT_SRT,
                         &start_us) ||
        !parse_timestamp(right_begin, right_end,
                         subtitles->format == WN_SUBTITLE_FORMAT_SRT,
                         &end_us)) {
        subs_skip(subtitles, timing->number, "malformed cue timing");
        return 0;
    }
    if (start_us < 0 || end_us < 0) {
        subs_skip(subtitles, timing->number, "negative cue time");
        return 0;
    }
    if (end_us <= start_us) {
        subs_skip(subtitles, timing->number, "inverted or empty cue range");
        return 0;
    }

    last_text = block->count;
    while (first_text < last_text && block->lines[first_text].len == 0) {
        first_text += 1;
    }
    while (last_text > first_text && block->lines[last_text - 1].len == 0) {
        last_text -= 1;
    }
    if (first_text == last_text) {
        subs_skip(subtitles, timing->number, "cue has no text");
        return 0;
    }
    for (size_t i = first_text; i < last_text; ++i) {
        total += block->lines[i].len;
        if (i + 1 < last_text) {
            total += 1;
        }
    }
    if (total == 0) {
        subs_skip(subtitles, timing->number, "cue has no text");
        return 0;
    }
    scratch = (char *)subs_alloc(total);
    if (scratch == NULL) {
        wn_set_error("out of memory parsing subtitle cues");
        return -1;
    }
    for (size_t i = first_text; i < last_text; ++i) {
        offset += strip_style_tags(block->lines[i].data, block->lines[i].len,
                                   scratch + offset);
        if (i + 1 < last_text) {
            scratch[offset] = '\n';
            offset += 1;
        }
    }
    text_length = offset;
    if (text_length == 0) {
        subs_release(scratch, total);
        subs_skip(subtitles, timing->number, "cue has no text");
        return 0;
    }
    if (pool_append(subtitles, scratch, text_length, &text_offset) != 0) {
        subs_release(scratch, total);
        wn_set_error("out of memory parsing subtitle cues");
        return -1;
    }
    subs_release(scratch, total);
    if (cue_append(subtitles, start_us, end_us, text_offset,
                   (uint32_t)text_length) != 0) {
        wn_set_error("out of memory parsing subtitle cues");
        return -1;
    }
    return 0;
}

static int parse_document(const char *data, size_t size, wn_subtitles *subtitles)
{
    subs_reader reader;
    subs_block block;
    subs_line line;

    memset(&block, 0, sizeof(block));
    reader.data = data;
    reader.size = size;
    reader.pos = 0;
    reader.line = 1;

    if (subtitles->format == WN_SUBTITLE_FORMAT_VTT) {
        /* Consume "WEBVTT", then header metadata up to the first cue or blank
         * line. A missing blank line before the first cue is tolerated. */
        if (!reader_next(&reader, &line)) {
            return 0;
        }
        while (reader.pos < reader.size) {
            size_t saved_pos = reader.pos;
            uint32_t saved_line = reader.line;
            if (!reader_next(&reader, &line)) {
                break;
            }
            if (line.len == 0) {
                break;
            }
            if (line_has(&line, "-->")) {
                reader.pos = saved_pos;
                reader.line = saved_line;
                break;
            }
            if (!line_has(&line, ":")) {
                reader.pos = saved_pos;
                reader.line = saved_line;
                break;
            }
        }
    }

    for (;;) {
        int have_line = 0;
        block_reset(&block);
        while (reader_next(&reader, &line)) {
            if (line.len != 0) {
                have_line = 1;
                break;
            }
        }
        if (!have_line) {
            break;
        }
        if (block_push(&block, &line) != 0) {
            goto oom;
        }
        while (reader_next(&reader, &line)) {
            if (line.len == 0) {
                break;
            }
            if (block_push(&block, &line) != 0) {
                goto oom;
            }
        }
        if (parse_block(subtitles, &block) != 0) {
            goto oom;
        }
    }

    subs_release(block.lines, block.capacity * sizeof(subs_line));
    return 0;

oom:
    subs_release(block.lines, block.capacity * sizeof(subs_line));
    wn_set_error("out of memory parsing subtitle cues");
    return -1;
}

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

wn_subtitles *wn_subtitles_parse(const void *data, size_t size)
{
    const unsigned char *bytes = (const unsigned char *)data;
    const unsigned char *body;
    size_t body_size;
    size_t bad_offset = 0;
    wn_subtitles *subtitles;
    wn_subtitle_entry *scratch;

    wn_clear_error();
    if (data == NULL) {
        wn_set_error("subtitle data is NULL");
        return NULL;
    }
    if (size == 0) {
        wn_set_error("subtitle file is empty");
        return NULL;
    }
    if (size > (size_t)WN_SUBTITLE_MAX_BYTES) {
        wn_set_error("subtitle file exceeds %u bytes",
                     (unsigned)WN_SUBTITLE_MAX_BYTES);
        return NULL;
    }
    body = bytes;
    body_size = size;
    if (body_size >= 3 && body[0] == 0xEF && body[1] == 0xBB &&
        body[2] == 0xBF) {
        body += 3;
        body_size -= 3;
    }
    if (body_size == 0) {
        wn_set_error("subtitle file is empty");
        return NULL;
    }
    if (!utf8_valid(body, body_size, &bad_offset)) {
        if (body[bad_offset] == 0) {
            wn_set_error("subtitle file contains a NUL byte at offset %zu",
                         bad_offset);
        } else {
            wn_set_error("subtitle file is not valid UTF-8 at byte %zu",
                         bad_offset);
        }
        return NULL;
    }

    subtitles = (wn_subtitles *)subs_alloc(sizeof(*subtitles));
    if (subtitles == NULL) {
        wn_set_error("out of memory parsing subtitles");
        return NULL;
    }
    memset(subtitles, 0, sizeof(*subtitles));
    g_live_objects += 1;
    subtitles->format = detect_format(body, body_size);

    if (parse_document((const char *)body, body_size, subtitles) != 0) {
        wn_subtitles_free(subtitles);
        return NULL;
    }
    if (subtitles->count == 0) {
        wn_set_error("subtitle file has no cues");
        wn_subtitles_free(subtitles);
        return NULL;
    }
    scratch = (wn_subtitle_entry *)subs_alloc(
        (size_t)subtitles->count * sizeof(*scratch));
    if (scratch == NULL) {
        wn_set_error("out of memory sorting subtitle cues");
        wn_subtitles_free(subtitles);
        return NULL;
    }
    merge_sort(subtitles->cues, scratch, 0, subtitles->count);
    subs_release(scratch, (size_t)subtitles->count * sizeof(*scratch));
    index_cues(subtitles);
    return subtitles;
}

wn_subtitles *wn_subtitles_load_file(const char *path_utf8)
{
    wn_subtitles *subtitles;
    char *buffer;
    size_t size;

    wn_clear_error();
    if (path_utf8 == NULL || path_utf8[0] == '\0') {
        wn_set_error("subtitle path is empty");
        return NULL;
    }
#if defined(_WIN32)
    {
        HANDLE file;
        LARGE_INTEGER length;
        uint64_t total_read = 0;

        file = CreateFileA(path_utf8, GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (file == INVALID_HANDLE_VALUE) {
            wn_set_error("cannot open subtitle file '%s'", path_utf8);
            return NULL;
        }
        if (!GetFileSizeEx(file, &length) || length.QuadPart <= 0) {
            CloseHandle(file);
            wn_set_error("cannot read subtitle file '%s'", path_utf8);
            return NULL;
        }
        if ((uint64_t)length.QuadPart > (uint64_t)WN_SUBTITLE_MAX_BYTES) {
            CloseHandle(file);
            wn_set_error("subtitle file exceeds %u bytes",
                         (unsigned)WN_SUBTITLE_MAX_BYTES);
            return NULL;
        }
        size = (size_t)length.QuadPart;
        buffer = (char *)subs_alloc(size);
        if (buffer == NULL) {
            CloseHandle(file);
            wn_set_error("out of memory reading subtitle file");
            return NULL;
        }
        while (total_read < (uint64_t)size) {
            uint64_t remaining = (uint64_t)size - total_read;
            DWORD want = (DWORD)(remaining > 0x7FFFFFFFu ? 0x7FFFFFFFu
                                                         : remaining);
            DWORD chunk = 0;
            if (!ReadFile(file, buffer + (size_t)total_read, want, &chunk,
                          NULL) ||
                chunk == 0) {
                break;
            }
            total_read += (uint64_t)chunk;
        }
        CloseHandle(file);
        if (total_read != (uint64_t)size) {
            subs_release(buffer, size);
            wn_set_error("cannot read subtitle file '%s'", path_utf8);
            return NULL;
        }
    }
#else
    {
        FILE *file = fopen(path_utf8, "rb");
        long length;
        if (file == NULL) {
            wn_set_error("cannot open subtitle file '%s'", path_utf8);
            return NULL;
        }
        if (fseek(file, 0, SEEK_END) != 0 ||
            (length = ftell(file)) <= 0 || fseek(file, 0, SEEK_SET) != 0) {
            fclose(file);
            wn_set_error("cannot read subtitle file '%s'", path_utf8);
            return NULL;
        }
        if ((unsigned long)length > (unsigned long)WN_SUBTITLE_MAX_BYTES) {
            fclose(file);
            wn_set_error("subtitle file exceeds %u bytes",
                         (unsigned)WN_SUBTITLE_MAX_BYTES);
            return NULL;
        }
        size = (size_t)length;
        buffer = (char *)subs_alloc(size);
        if (buffer == NULL) {
            fclose(file);
            wn_set_error("out of memory reading subtitle file");
            return NULL;
        }
        if (fread(buffer, 1, size, file) != size) {
            subs_release(buffer, size);
            fclose(file);
            wn_set_error("cannot read subtitle file '%s'", path_utf8);
            return NULL;
        }
        fclose(file);
    }
#endif

    subtitles = wn_subtitles_parse(buffer, size);
    subs_release(buffer, size);
    return subtitles;
}

void wn_subtitles_free(wn_subtitles *subtitles)
{
    if (subtitles == NULL) {
        return;
    }
    subs_release(subtitles->cues,
                 (size_t)subtitles->capacity * sizeof(wn_subtitle_entry));
    subs_release(subtitles->text, subtitles->text_capacity);
    if (g_live_objects > 0) {
        g_live_objects -= 1;
    }
    subs_release(subtitles, sizeof(*subtitles));
}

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

uint32_t wn_subtitles_live_objects(void)
{
    return g_live_objects;
}

size_t wn_subtitles_live_bytes(void)
{
    return g_live_bytes;
}
