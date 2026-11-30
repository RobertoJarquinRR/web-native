/*
 * state.c - live session state mapped onto the control layout.
 *
 * Every value the bar shows (state, enabled/error/playing, position, duration,
 * volume and mute) comes from the session record; this unit is the only place
 * that reads it. It also formats the "position / duration" text. There is no
 * clock and no progress animation.
 */
#include <stdio.h>
#include <string.h>

#include "media/controls_internal.h"

int wn_media_controls_format_time(int64_t us, char *out, int capacity)
{
    int64_t total;
    int64_t hours;
    int64_t minutes;
    int64_t seconds;
    if (out == NULL || capacity <= 0) {
        return 0;
    }
    if (us < 0) {
        us = 0;
    }
    total = us / 1000000;
    hours = total / 3600;
    minutes = (total / 60) % 60;
    seconds = total % 60;
    if (hours > 0) {
        snprintf(out, (size_t)capacity, "%lld:%02lld:%02lld",
                 (long long)hours, (long long)minutes, (long long)seconds);
        return 1;
    }
    snprintf(out, (size_t)capacity, "%lld:%02lld",
             (long long)minutes, (long long)seconds);
    return 0;
}

void time_strings(wn_core *core, int node, const wn_media_state_info *st,
                  char *out, size_t capacity)
{
    char position[32];
    char duration[32];
    int64_t pos = st->position_us;
    (void)core;
    (void)node;
    if (st->duration_us > 0 && pos > st->duration_us) {
        pos = st->duration_us;
    }
    wn_media_controls_format_time(pos, position, (int)sizeof(position));
    if (st->duration_us > 0) {
        wn_media_controls_format_time(st->duration_us, duration,
                                      (int)sizeof(duration));
    } else {
        snprintf(duration, sizeof(duration), "--:--");
    }
    snprintf(out, capacity, "%s / %s", position, duration);
}

void wn_media_controls_state_apply(wn_core *core, int node,
                                   const wn_media_state_info *st,
                                   wn_media_controls_layout *out)
{
    out->state = st->state;
    out->error = st->state == WN_MEDIA_STATE_ERROR;
    out->enabled = st->state != WN_MEDIA_STATE_IDLE &&
                   st->state != WN_MEDIA_STATE_OPENING &&
                   st->state != WN_MEDIA_STATE_ERROR;
    out->play_enabled = out->enabled && st->state != WN_MEDIA_STATE_SEEKING;
    out->audio_enabled = out->enabled;
    out->has_duration = st->duration_us > 0;
    out->seek_enabled = out->enabled && out->has_duration;
    out->muted = st->muted != 0;
    out->position_us = st->position_us;
    out->duration_us = st->duration_us;
    out->playing = st->state == WN_MEDIA_STATE_PLAYING ||
                   st->state == WN_MEDIA_STATE_BUFFERING;
    if (st->state == WN_MEDIA_STATE_SEEKING) {
        const WnMediaSession *session = core->media[node].session;
        out->playing = session != NULL && session->resume_playing != 0;
    }
}
