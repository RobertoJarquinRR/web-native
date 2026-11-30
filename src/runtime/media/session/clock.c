/*
 * clock.c - the injectable media clock and the anchor arithmetic.
 *
 * The core carries an optional now_us callback (wn_core_set_media_clock) so
 * the suites advance time by hand; with no callback the wall clock is used.
 * This unit owns that read and every anchor/position computation of the
 * session engine, so play, pause and seek share one arithmetic.
 */
#include "media/audio/audio_internal.h"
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
    /* E5b: with a running sink the audible position is the master. The sink
     * anchors on the first frame after open/seek and reports the device's
     * played frames, so the clock never advances on written-but-unplayed
     * data. A sink that is not master (no device, muted output with the
     * device stopped, underrun/error) falls through to the virtual clock,
     * which is exactly the E4 behaviour when audio is absent. */
    if (wn_media_audio_master(s)) {
        int64_t audible = wn_media_audio_clock(s);
        if (audible >= 0) {
            if (m->duration_us > 0 && audible > m->duration_us) {
                audible = m->duration_us;
            }
            if (audible < 0) {
                audible = 0;
            }
            /* Keep the diagnostics in step with the exact value the video
             * scheduler used on this tick (wn_core_media_audio_info). */
            s->audio.clock_us = audible;
            return audible;
        }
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
