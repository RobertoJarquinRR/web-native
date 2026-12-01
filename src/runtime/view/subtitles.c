/*
 * subtitles.c - host-added subtitle sidecars and the overlay snapshot.
 *
 * The view owns one track set per <video> node: the host adds parsed SRT/VTT
 * sidecars at runtime (never from a document <track>), selects one and sets a
 * session delay. Before each display-list build the UI thread resolves the
 * active cues against the same clock the video uses (audible position when
 * audio is master, the virtual clock otherwise) and leaves one composed UTF-8
 * block on the media node. core/paint/overlay.c reads that snapshot; this unit
 * never paints and the core never links the parser.
 *
 * A cue change has no public event slot at ABI v8, so it is reported through
 * the internal wn_view_on_subtitle_change() hook and documented in
 * docs/media-roadmap.md (E7b). No public struct, blob or ABI change.
 */
#include <stdlib.h>
#include <string.h>

#include "media/media_subtitles.h"
#include "view_internal.h"

/* Overlay budget for the composed block. A single cue larger than this cannot
 * fit a video box anyway (the painter ellipsizes); the cut is made on a UTF-8
 * boundary so the text engine never sees a broken sequence. */
#define VIEW_SUBTITLE_TEXT_MAX 8192u

static void subtitle_record_release(WnViewSubtitleNode *record)
{
    if (record->set != NULL) {
        wn_subtitle_set_free(record->set);
        record->set = NULL;
    }
    free(record->text);
    record->text = NULL;
    record->text_capacity = 0;
    record->text_length = 0;
    record->signature = 0;
    record->active = 0;
    record->start_us = 0;
    record->end_us = 0;
}

static WnViewSubtitleNode *subtitle_record_find(wn_view *view, wn_node_id node)
{
    int i;
    for (i = 0; i < view->subtitle_node_count; ++i) {
        if (view->subtitle_nodes[i].node == node) {
            return &view->subtitle_nodes[i];
        }
    }
    return NULL;
}

static WnViewSubtitleNode *subtitle_record_get(wn_view *view, wn_node_id node)
{
    WnViewSubtitleNode *record = subtitle_record_find(view, node);
    if (record != NULL) {
        return record;
    }
    if (view->subtitle_node_count == view->subtitle_node_capacity) {
        int capacity = view->subtitle_node_capacity > 0
                           ? view->subtitle_node_capacity * 2
                           : 4;
        WnViewSubtitleNode *grown = (WnViewSubtitleNode *)realloc(
            view->subtitle_nodes,
            (size_t)capacity * sizeof(*view->subtitle_nodes));
        if (grown == NULL) {
            return NULL;
        }
        memset(grown + view->subtitle_node_capacity, 0,
               (size_t)(capacity - view->subtitle_node_capacity) *
                   sizeof(*view->subtitle_nodes));
        view->subtitle_nodes = grown;
        view->subtitle_node_capacity = capacity;
    }
    record = &view->subtitle_nodes[view->subtitle_node_count++];
    memset(record, 0, sizeof(*record));
    record->node = node;
    return record;
}

void view_subtitles_reset(wn_view *view)
{
    int i;
    if (view == NULL) {
        return;
    }
    for (i = 0; i < view->subtitle_node_count; ++i) {
        subtitle_record_release(&view->subtitle_nodes[i]);
    }
    free(view->subtitle_nodes);
    view->subtitle_nodes = NULL;
    view->subtitle_node_count = 0;
    view->subtitle_node_capacity = 0;
}

static void subtitle_snapshot_clear(wn_view *view, int index)
{
    if (view == NULL || view->core == NULL || index < 0) {
        return;
    }
    wn_core_media_set_subtitle_text(view->core, index, NULL, 0, 0);
}

/* Position on the media timeline, or 0 when the node has no timeline yet
 * (IDLE/ERROR): a sidecar exists only while a session owns the time axis. */
static int subtitle_timeline_position(wn_view *view, int index, int64_t *out)
{
    wn_media_state_info state;
    memset(&state, 0, sizeof(state));
    if (wn_core_media_get_state(view->core, index, &state) != 0) {
        return 0;
    }
    if (state.state == WN_MEDIA_STATE_IDLE ||
        state.state == WN_MEDIA_STATE_ERROR) {
        return 0;
    }
    /* wn_core_media_position_us is the E5b clock selector: audible position
     * while the sink is master, the virtual anchor otherwise. Cues therefore
     * follow exactly the clock the video presenter used on this tick. */
    *out = wn_core_media_position_us(view->core, index);
    return 1;
}

/* Copies [source, source+length) into the record buffer, keeping the tail inside
 * the overlay budget and never splitting a UTF-8 sequence. */
static void subtitle_append(WnViewSubtitleNode *record, const char *source,
                            size_t length, int separator, size_t *used)
{
    size_t position = *used;
    size_t room;
    if (record->text == NULL) {
        return;
    }
    if (separator && position > 0) {
        if (position + 1 >= VIEW_SUBTITLE_TEXT_MAX) {
            return;
        }
        record->text[position++] = '\n';
    }
    room = VIEW_SUBTITLE_TEXT_MAX - 1u - position;
    if (length > room) {
        length = room;
    }
    if (length > 0 && source != NULL &&
        (unsigned char)source[length] >= 0x80u) {
        /* The cut may land inside a multi-byte sequence: back off to its
         * leading byte so the engine sees valid UTF-8. */
        while (length > 0 && ((unsigned char)source[length] & 0xC0u) == 0x80u) {
            length -= 1;
        }
    }
    if (length > 0) {
        memcpy(record->text + position, source, length);
        position += length;
    }
    record->text[position] = '\0';
    *used = position;
}

static int subtitle_text_reserve(WnViewSubtitleNode *record, size_t need)
{
    char *grown;
    size_t capacity;
    if (need <= record->text_capacity) {
        return 0;
    }
    capacity = record->text_capacity > 0 ? record->text_capacity : 256;
    while (capacity < need) {
        capacity *= 2;
    }
    grown = (char *)realloc(record->text, capacity);
    if (grown == NULL) {
        return -1;
    }
    record->text = grown;
    record->text_capacity = capacity;
    return 0;
}

/* Composes the active cues into one block separated by '\n'. Returns the byte
 * length, 0 when nothing is visible or the buffer cannot grow. */
static size_t subtitle_compose(WnViewSubtitleNode *record, int64_t position_us)
{
    wn_subtitle_cue cues[WN_SUBTITLE_MAX_ACTIVE];
    uint32_t count;
    uint32_t i;
    size_t used = 0;
    size_t need = 1;
    if (record->set == NULL) {
        return 0;
    }
    count = wn_subtitle_set_active(record->set, position_us, cues,
                                   WN_SUBTITLE_MAX_ACTIVE);
    if (count > WN_SUBTITLE_MAX_ACTIVE) {
        count = WN_SUBTITLE_MAX_ACTIVE;
    }
    if (count == 0) {
        return 0;
    }
    for (i = 0; i < count; ++i) {
        need += (size_t)cues[i].text_length + 1u;
    }
    if (need > VIEW_SUBTITLE_TEXT_MAX) {
        need = VIEW_SUBTITLE_TEXT_MAX;
    }
    if (subtitle_text_reserve(record, need) != 0) {
        return 0;
    }
    record->text[0] = '\0';
    for (i = 0; i < count; ++i) {
        subtitle_append(record, cues[i].text, cues[i].text_length, i > 0,
                        &used);
        if (used >= VIEW_SUBTITLE_TEXT_MAX - 1u) {
            break;
        }
    }
    return used;
}

void view_subtitles_refresh(wn_view *view)
{
    int i;
    if (view == NULL || view->core == NULL) {
        return;
    }
    for (i = 0; i < view->subtitle_node_count; ++i) {
        WnViewSubtitleNode *record = &view->subtitle_nodes[i];
        wn_subtitle_state state;
        int index = view_node_index(view, record->node);
        int64_t position = 0;
        size_t length = 0;
        int changed;

        memset(&state, 0, sizeof(state));
        if (index < 0 || !wn_core_node_is_video(view->core, index)) {
            /* The node was removed (or its slot was recycled behind a new
             * generation): the record can never match again, so release the
             * parsed sidecars instead of pinning them for the view's lifetime. */
            subtitle_snapshot_clear(view, index);
            if (record->set != NULL || record->text != NULL ||
                record->signature != 0) {
                subtitle_record_release(record);
                view->geometry_dirty = 1;
            }
            continue;
        }
        if (subtitle_timeline_position(view, index, &position)) {
            wn_subtitle_set_state(record->set, position, &state);
        }
        if (state.active) {
            length = subtitle_compose(record, position);
            if (length == 0) {
                state.active = 0;
                state.signature = 0;
            }
        }
        wn_core_media_set_subtitle_text(view->core, index,
                                        state.active ? record->text : NULL,
                                        (uint32_t)length,
                                        state.active ? 1 : 0);

        changed = state.signature != record->signature ||
                  length != record->text_length;
        record->signature = state.signature;
        record->text_length = length;
        record->active = state.active;
        record->start_us = state.start_us;
        record->end_us = state.end_us;
        if (changed) {
            view->geometry_dirty = 1;
            if (view->subtitle_callback != NULL) {
                wn_subtitle_change_cb callback = view->subtitle_callback;
                void *userdata = view->subtitle_userdata;
                wn_node_id node = record->node;
                const char *text = state.active ? record->text : NULL;
                view->dispatch_depth += 1;
                callback(userdata, node, state.active, state.start_us,
                         state.end_us, text, (uint32_t)length);
                view->dispatch_depth -= 1;
                if (view->dispatch_depth == 0 && view->destroy_pending) {
                    view_free(view);
                    return;
                }
                if (view->dispatch_destroyed) {
                    return;
                }
            }
        }
    }
}

int view_subtitles_add(wn_view *view, int index, struct wn_subtitles *parsed,
                       const char *lang, const char *label, int is_default)
{
    WnViewSubtitleNode *record;
    wn_node_id node;
    int result;
    if (view == NULL || view->core == NULL || index < 0 || parsed == NULL) {
        return -1;
    }
    node = view_node_handle(view, index);
    record = subtitle_record_get(view, node);
    if (record == NULL) {
        return -2;
    }
    if (record->set == NULL) {
        record->set = wn_subtitle_set_create();
        if (record->set == NULL) {
            return -2;
        }
    }
    result = wn_subtitle_set_add(record->set, (wn_subtitles *)parsed, lang,
                                 label, is_default);
    if (result != 0) {
        return result;
    }
    view_subtitles_refresh(view);
    view->geometry_dirty = 1;
    return 0;
}

void view_subtitles_clear(wn_view *view, int index)
{
    WnViewSubtitleNode *record;
    if (view == NULL || view->core == NULL || index < 0) {
        return;
    }
    record = subtitle_record_find(view, view_node_handle(view, index));
    if (record == NULL) {
        return;
    }
    wn_subtitle_set_clear(record->set);
    subtitle_snapshot_clear(view, index);
    record->text_length = 0;
    record->signature = 0;
    record->active = 0;
    view->geometry_dirty = 1;
}

int view_subtitles_count(wn_view *view, int index)
{
    WnViewSubtitleNode *record;
    if (view == NULL || view->core == NULL || index < 0) {
        return -1;
    }
    record = subtitle_record_find(view, view_node_handle(view, index));
    return record == NULL ? 0 : wn_subtitle_set_count(record->set);
}

int view_subtitles_select(wn_view *view, int index, int track)
{
    WnViewSubtitleNode *record;
    int count;
    if (view == NULL || view->core == NULL || index < 0) {
        return -1;
    }
    record = subtitle_record_find(view, view_node_handle(view, index));
    count = record == NULL ? 0 : wn_subtitle_set_count(record->set);
    if (track < -1 || track >= count) {
        return -1;
    }
    if (record == NULL) {
        return track == -1 ? 0 : -1;
    }
    if (wn_subtitle_set_select(record->set, track) != 0) {
        return -1;
    }
    view_subtitles_refresh(view);
    view->geometry_dirty = 1;
    return 0;
}

int view_subtitles_selected(wn_view *view, int index)
{
    WnViewSubtitleNode *record;
    if (view == NULL || view->core == NULL || index < 0) {
        return -1;
    }
    record = subtitle_record_find(view, view_node_handle(view, index));
    if (record == NULL) {
        return -1;
    }
    return wn_subtitle_set_selected(record->set);
}

int view_subtitles_set_delay(wn_view *view, int index, int64_t delay_us)
{
    WnViewSubtitleNode *record;
    if (view == NULL || view->core == NULL || index < 0) {
        return -1;
    }
    record = subtitle_record_find(view, view_node_handle(view, index));
    if (record == NULL) {
        record = subtitle_record_get(view, view_node_handle(view, index));
        if (record == NULL) {
            return -1;
        }
    }
    if (record->set == NULL) {
        record->set = wn_subtitle_set_create();
        if (record->set == NULL) {
            return -1;
        }
    }
    wn_subtitle_set_delay(record->set, delay_us);
    view_subtitles_refresh(view);
    view->geometry_dirty = 1;
    return 0;
}
