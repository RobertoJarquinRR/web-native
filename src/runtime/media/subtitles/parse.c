/*
 * parse.c - SRT/WebVTT tokenizer and block parser.
 *
 * One pass over the bytes: validate UTF-8, split into blank-line separated
 * blocks, parse each block independently and skip the malformed ones with a
 * line-numbered diagnostic. The parser owns the document and text pools; the
 * sort/index pass lives in index.c.
 */
#include "media/subtitles/subtitles_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wn_internal.h"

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
        subs_line *grown = (subs_line *)subs_pool_realloc(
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
        grown = (char *)subs_pool_realloc(subtitles->text,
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
        wn_subtitle_entry *grown = (wn_subtitle_entry *)subs_pool_realloc(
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
    scratch = (char *)subs_pool_alloc(total);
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
        subs_pool_release(scratch, total);
        subs_skip(subtitles, timing->number, "cue has no text");
        return 0;
    }
    if (pool_append(subtitles, scratch, text_length, &text_offset) != 0) {
        subs_pool_release(scratch, total);
        wn_set_error("out of memory parsing subtitle cues");
        return -1;
    }
    subs_pool_release(scratch, total);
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

    subs_pool_release(block.lines, block.capacity * sizeof(subs_line));
    return 0;

oom:
    subs_pool_release(block.lines, block.capacity * sizeof(subs_line));
    wn_set_error("out of memory parsing subtitle cues");
    return -1;
}

wn_subtitles *wn_subtitles_parse(const void *data, size_t size)
{
    const unsigned char *bytes = (const unsigned char *)data;
    const unsigned char *body;
    size_t body_size;
    size_t bad_offset = 0;
    wn_subtitles *subtitles;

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

    subtitles = (wn_subtitles *)subs_pool_alloc(sizeof(*subtitles));
    if (subtitles == NULL) {
        wn_set_error("out of memory parsing subtitles");
        return NULL;
    }
    memset(subtitles, 0, sizeof(*subtitles));
    subs_pool_object_created();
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
    if (subs_index_build(subtitles) != 0) {
        wn_set_error("out of memory sorting subtitle cues");
        wn_subtitles_free(subtitles);
        return NULL;
    }
    return subtitles;
}
