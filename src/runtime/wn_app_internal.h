/*
 * wn_app_internal.h - seam between the standalone app translation units.
 *
 * wn_app.c owns struct wn_app, the Win32 host loop and the app-level calls;
 * wn_app_nodes.c holds the per-node property setters. They share the app record
 * below, which never leaves these two TUs, and the handle -> slot resolver.
 * Neither this header nor wn_app.h is public ABI (include/webnative.h is).
 */
#ifndef WN_APP_INTERNAL_H
#define WN_APP_INTERNAL_H

#include "webnative.h"
#include "wn_host.h"

#if defined(__cplusplus)
extern "C" {
#endif

struct wn_app {
    const wn_host_ops *host_ops;
    void *host;
    wn_view *view;
    char *title;
    int width;
    int height;
    int loaded;
    int closed;
    int failed;
    int max_frames;
    int frames;
    int resize_demo;
    int demo_stage;
    int caret_blink;
    int tick_ms;
    double created_ms;
    wn_event_cb callback;
    void *userdata;
    wn_media_event_cb media_callback;
    void *media_userdata;
    wn_app_stats stats;
};

/* Validates an ABI node handle against the live slot and its generation.
 * Returns the core slot index, or -1 for a missing app/view or a stale handle.
 * Implemented in wn_app.c, the owner of the app record. */
int wn_app_node_index(const wn_app *app, wn_node_id node);

#if defined(__cplusplus)
}
#endif

#endif /* WN_APP_INTERNAL_H */
