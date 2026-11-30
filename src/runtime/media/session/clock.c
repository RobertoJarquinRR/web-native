/*
 * clock.c - the injectable media clock and the anchor arithmetic.
 *
 * The core carries an optional now_us callback (wn_core_set_media_clock) so
 * the suites advance time by hand; with no callback the wall clock is used.
 * This unit owns that read and every anchor/position computation of the
 * session engine, so play, pause and seek share one arithmetic.
 */
#include "session_internal.h"

int64_t wn_core_media_now_us(const wn_core *core)
{
    int64_t (*now_us)(void *) = NULL;
    void *context = NULL;
    wn_media_core_clock(core, &now_us, &context);
    if (now_us != NULL) {
        return now_us(context);
    }
    return (int64_t)(wn_now_ms() * 1000.0);
}

void wn_core_set_media_clock(wn_core *core, int64_t (*now_us)(void *context),
                             void *context)
{
    if (core == NULL) {
        return;
    }
    wn_media_core_set_clock(core, now_us, context);
}

int64_t wn_media_clock_us(const wn_core *core, WnMediaNode *m,
                          WnMediaSession *s, int64_t now_us)
{
    int64_t position;
    (void)core;
    if (s == NULL) {
        return m->position_us;
    }
    if (m->state != WN_MEDIA_STATE_PLAYING) {
        return m->position_us;
    }
    position = s->anchor_position_us + (now_us - s->anchor_wall_us);
    if (position < 0) {
        position = 0;
    }
    if (m->duration_us > 0 && position > m->duration_us) {
        position = m->duration_us;
    }
    return position;
}

int64_t wn_core_media_position_us(const wn_core *core, int node)
{
    const WnMediaNode *m;
    WnMediaSession *s;
    if (!wn_core_node_is_video(core, node)) {
        return 0;
    }
    m = wn_media_core_media_const(core, node);
    s = m->session;
    return wn_media_clock_us(core, (WnMediaNode *)m, s,
                             wn_core_media_now_us(core));
}
