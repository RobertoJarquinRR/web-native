/*
 * host_win32_internal.h - the state and the entry points the two Win32 host
 * units share.
 *
 * host_win32.c owns the window, the message loop and the frame pacing;
 * host_win32_ime.c owns the IMM32 backend. Only those two files include this
 * header, so the host state stays private to src/runtime/host_win32*.c.
 */
#ifndef WN_HOST_WIN32_INTERNAL_H
#define WN_HOST_WIN32_INTERNAL_H

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <imm.h>

#include <stdint.h>

#include "wn_host.h"
#include "wn_internal.h"

typedef struct {
    HWND hwnd;
    HINSTANCE instance;
    int width;
    int height;
    int running;
    int continuous;
    int mouse_tracking;
    int button_down;      /* 0 none, else 1 left, 2 right, 3 middle */
    int click_count;      /* 2 while a double click release is pending */
    int caret_blink;
    int tick_ms;
    /* Absolute frame schedule: submit ~3 ms before the next vblank instead of
     * sleeping a fixed 16.6 ms (which the 15.6 ms timer rounds to ~31 ms). */
    HANDLE frame_timer;
    int64_t period_us;
    int64_t next_vblank_us;
    int64_t last_frame_us;
    int64_t pace_interval_us[256];
    int64_t pace_wake_us[256];
    int pace_count;
    int late_frames;
    /* ABI v7 IME: the input context detached while no editable input owns the
     * focus, the last caret/candidate boxes in client px, and the composition
     * bookkeeping used to tell a commit from a cancel at ENDCOMPOSITION. */
    HIMC ime_context;
    int ime_attached;
    int ime_composing;
    int ime_had_result;
    wn_rect ime_caret;
    wn_rect ime_candidate;
    char *title;
    wn_host_event_fn on_event;
    wn_host_frame_fn on_frame;
    int (*wants_frame)(void *userdata);
    int (*frame_period_us)(void *userdata);
    void *userdata;
} WnHostWin32;

/* Modifier state of the message being translated; the IME events carry it. */
uint32_t wn_host_current_modifiers(void);

/* WN_EVENT_IME_* emission, shared by the WndProc and the composition reader. */
void wn_host_emit_ime(WnHostWin32 *host, wn_event_type type,
                      const char *text_utf8, int caret);

/* WM_IME_COMPOSITION -> preedit or commit. */
void wn_host_ime_composition(WnHostWin32 *host, LPARAM lparam);

/* wn_host_ops::ime_backend. */
const wn_ime_ops *wn_host_ime_backend(void *context, void **ime_context);

#endif /* WN_HOST_WIN32_INTERNAL_H */
