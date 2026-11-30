/*
 * input.c - event routing and the text-input surface of the embedded view.
 *
 * wn_view_event maps pointer, wheel, key and IME events onto the core, owns
 * the Win32 clipboard for Ctrl+A/C/X/V and forwards the text-input accessors.
 * A callback may destroy the view, so dispatch is guarded and teardown is
 * deferred until the outermost callback returns.
 */

#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#endif

#include "view_internal.h"


/* ---------------------------------------------------- clipboard (Win32) */
/*
 * The core is platform independent: copy/cut/paste only move text between the
 * value buffer and caller-owned strings. The OS clipboard lives here, so both
 * the embedded host (WN_EVENT_KEY_DOWN through wn_view_event) and the
 * standalone window get Ctrl+C/X/V without extra ABI.
 */
static void view_clipboard_set(const char *text)
{
#if defined(_WIN32)
    int length;
    HGLOBAL memory;
    wchar_t *wide;
    if (text == NULL || !OpenClipboard(NULL)) {
        return;
    }
    EmptyClipboard();
    length = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
    if (length > 0) {
        memory = GlobalAlloc(GMEM_MOVEABLE, (SIZE_T)length * sizeof(wchar_t));
        if (memory != NULL) {
            wide = (wchar_t *)GlobalLock(memory);
            if (wide != NULL) {
                MultiByteToWideChar(CP_UTF8, 0, text, -1, wide, length);
                GlobalUnlock(memory);
                if (SetClipboardData(CF_UNICODETEXT, memory) == NULL) {
                    GlobalFree(memory);
                }
            } else {
                GlobalFree(memory);
            }
        }
    }
    CloseClipboard();
#else
    (void)text;
#endif
}

static int view_clipboard_get(char *out, int capacity)
{
    int copied = 0;
    if (out == NULL || capacity <= 0) {
        return 0;
    }
    out[0] = '\0';
#if defined(_WIN32)
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT) || !OpenClipboard(NULL)) {
        return 0;
    }
    {
        HANDLE handle = GetClipboardData(CF_UNICODETEXT);
        if (handle != NULL) {
            const wchar_t *wide = (const wchar_t *)GlobalLock(handle);
            if (wide != NULL) {
                int bytes = WideCharToMultiByte(CP_UTF8, 0, wide, -1, NULL, 0, NULL, NULL);
                if (bytes > 1) {
                    char *utf8 = (char *)malloc((size_t)bytes);
                    if (utf8 != NULL) {
                        if (WideCharToMultiByte(CP_UTF8, 0, wide, -1, utf8, bytes,
                                                NULL, NULL) > 0) {
                            copied = (int)strlen(utf8);
                            if (copied >= capacity) {
                                copied = capacity - 1;
                            }
                            memcpy(out, utf8, (size_t)copied);
                            out[copied] = '\0';
                        }
                        free(utf8);
                    }
                }
                GlobalUnlock(handle);
            }
        }
    }
    CloseClipboard();
#endif
    return copied;
}

/* Keyboard editing for the focused input. Ctrl+A/C/X/V use the OS clipboard;
 * everything else is core logic. Returns the focused node (or -1). */
static int view_input_key(wn_view *view, const wn_event *event,
                          int *value_changed, int *visual_changed)
{
    char buffer[256];
    int node;
    int copied;
    if (value_changed != NULL) {
        *value_changed = 0;
    }
    if (visual_changed != NULL) {
        *visual_changed = 0;
    }
    node = wn_core_input_focused(view->core);
    if (node < 0) {
        return -1;
    }
    /* While composing the platform owns the text: Ctrl+A/C/X/V and every
     * editing key are suppressed. wn_core_input_key handles Escape as a
     * composition cancel. */
    if (wn_core_input_composition(view->core, NULL, NULL) != 0) {
        return wn_core_input_key(view->core, event->key, event->modifiers,
                                 value_changed, visual_changed);
    }
    if ((event->modifiers & WN_MOD_CTRL) != 0u) {
        if (event->key == WN_KEY_A) {
            return wn_core_input_select_all(view->core, visual_changed);
        }
        if (event->key == WN_KEY_C) {
            copied = wn_core_input_copy(view->core, buffer, (int)sizeof(buffer));
            if (copied > 0) {
                view_clipboard_set(buffer);
            }
            return node;
        }
        if (event->key == WN_KEY_X) {
            copied = wn_core_input_cut(view->core, buffer, (int)sizeof(buffer),
                                       value_changed, visual_changed);
            if (copied > 0) {
                view_clipboard_set(buffer);
            }
            return node;
        }
        if (event->key == WN_KEY_V) {
            if (view_clipboard_get(buffer, (int)sizeof(buffer)) > 0) {
                return wn_core_input_paste(view->core, buffer,
                                           value_changed, visual_changed);
            }
            return node;
        }
        return -1;
    }
    return wn_core_input_key(view->core, event->key, event->modifiers,
                             value_changed, visual_changed);
}

/* ABI v7: IME events carry their UTF-8 payload in `target_id` (the only string
 * field in wn_event) and the composition caret index in `key`; `node` is still
 * the focused input and x/y/width/height the caret rect. The core validates,
 * so a stray event with no focused input is a no-op. */
static int view_input_ime(wn_view *view, const wn_event *event,
                          int *value_changed, int *visual_changed)
{
    return wn_core_input_ime(view->core, (int)event->type, event->target_id,
                             event->key, value_changed, visual_changed);
}

int wn_view_wheel_node(wn_view *view, float x, float y, float delta_x, float delta_y)
{
    int container;
    wn_clear_error();
    if (view == NULL || view->core == NULL) {
        wn_set_error("wn_view_wheel: view is NULL");
        return -1;
    }
    container = wn_core_wheel(view->core, x, y, delta_x, delta_y);
    if (container >= 0) {
        view->geometry_dirty = 1;
        view->upload_dirty = 1;
    }
    return container;
}

wn_status wn_view_event(wn_view *view, const wn_event *event)
{
    wn_event out;
    const char *target = NULL;
    int hit = -1;
    int event_node = -1;
    int changed = 0;
    int input_value_changed = 0;
    int input_visual_changed = 0;
    uint8_t button = 0;
    int ime_event = 0;

    wn_clear_error();
    if (view == NULL) {
        wn_set_error("wn_view_event: view is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    if (event == NULL) {
        wn_set_error("wn_view_event: event is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    if (view->destroy_pending) {
        wn_set_error("wn_view_event: view is being destroyed");
        return WN_ERR_STATE;
    }
    out = *event;
    out.target_id = NULL;
    out.node = WN_NODE_INVALID;
    button = event->button;
    ime_event = event->type == WN_EVENT_IME_START ||
                event->type == WN_EVENT_IME_COMPOSITION ||
                event->type == WN_EVENT_IME_COMMIT ||
                event->type == WN_EVENT_IME_CANCEL;

    switch (event->type) {
    case WN_EVENT_POINTER_MOVE: {
        int previous_hover = wn_core_hover(view->core);
        /* The Win32 host reports leave/capture-loss as an out-of-window move. */
        if (event->x <= -100000.0f || event->y <= -100000.0f) {
            wn_core_pointer_leave(view->core);
            hit = -1;
            changed = previous_hover >= 0;
            break;
        }
        hit = wn_core_pointer_move(view->core, event->x, event->y);
        event_node = hit;
        changed = hit != previous_hover;
        break;
    }
    case WN_EVENT_POINTER_DOWN:
        if (button == 0 || button == 1) {
            hit = wn_core_pointer_down(view->core, event->x, event->y);
            changed = 1;
        } else {
            /* Secondary buttons do not press/select, but the event still
             * targets the interactive node (or the topmost node) under it. */
            hit = wn_core_hit_test(view->core, event->x, event->y);
        }
        event_node = hit >= 0 ? hit
                              : wn_core_node_at(view->core, event->x, event->y);
        break;
    case WN_EVENT_POINTER_UP:
        if (button == 0 || button == 1) {
            hit = wn_core_pointer_up(view->core, event->x, event->y);
            changed = 1;
        } else {
            hit = wn_core_hit_test(view->core, event->x, event->y);
        }
        event_node = hit >= 0 ? hit
                              : wn_core_node_at(view->core, event->x, event->y);
        break;
    case WN_EVENT_WHEEL:
        hit = wn_core_wheel(view->core, event->x, event->y,
                            event->delta_x, event->delta_y);
        event_node = hit;
        changed = hit >= 0;
        break;
    case WN_EVENT_CHAR:
        hit = wn_core_input_char(view->core, event->codepoint,
                                 &input_value_changed, &input_visual_changed);
        event_node = hit;
        changed = input_visual_changed;
        break;
    case WN_EVENT_KEY_DOWN:
        if (wn_core_input_focused(view->core) < 0) {
            /* E8: native <video controls> keyboard focus. Text input wins when
             * a field is focused, so Space keeps inserting a space there. */
            int media_changed = 0;
            hit = wn_core_media_key(view->core, event->key, event->modifiers,
                                    &media_changed);
            event_node = hit;
            changed = media_changed;
        } else {
            hit = view_input_key(view, event, &input_value_changed,
                                 &input_visual_changed);
            event_node = hit;
            changed = input_visual_changed;
        }
        break;
    case WN_EVENT_FOCUS_OUT:
        if (wn_core_blur_input(view->core) == 0) {
            changed = 1;
        }
        break;
    case WN_EVENT_IME_START:
    case WN_EVENT_IME_COMPOSITION:
    case WN_EVENT_IME_COMMIT:
    case WN_EVENT_IME_CANCEL:
        hit = view_input_ime(view, event, &input_value_changed,
                             &input_visual_changed);
        event_node = hit;
        changed = input_visual_changed;
        break;
    case WN_EVENT_RESIZE:
        view_resize_internal(view, event->width, event->height, 0.0f);
        break;
    case WN_EVENT_CLOSE:
        view->closed = 1;
        break;
    case WN_EVENT_KEY_UP:
    case WN_EVENT_FOCUS_IN:
    default:
        break;
    }
    if (event_node >= 0) {
        /* ABI v5: the handle is the identity for every node, clones included.
         * target_id keeps exposing compiled element ids only: clones carry
         * synthetic arena names ("clone#N") that are not document ids. */
        out.node = wn_view_handle(view, event_node);
        if (!wn_core_node_is_dynamic(view->core, event_node)) {
            target = wn_core_node_name(view->core, event_node);
        }
    }
    out.target_id = ime_event ? event->target_id : target;
    if (changed) {
        view_mark_geometry(view);
    }
    if (view->callback != NULL) {
        wn_event_cb callback = view->callback;
        void *userdata = view->userdata;

        view->dispatch_depth += 1;
        callback(userdata, &out);
        if (input_value_changed && !view->dispatch_destroyed) {
            wn_event semantic = out;
            semantic.type = WN_EVENT_INPUT;
            semantic.target_id = target;
            callback(userdata, &semantic);
        }
        view->dispatch_depth -= 1;
        if (view->dispatch_depth == 0 && view->destroy_pending) {
            view_free(view);
            return WN_OK;
        }
    }
    return WN_OK;
}

/* ------------------------------------------------------ text input (v4) */

int wn_view_input_focused(const wn_view *view)
{
    if (view == NULL) {
        return 0;
    }
    return wn_core_input_focused(view->core) >= 0;
}

wn_status wn_view_set_value(wn_view *view, wn_node_id node, const char *utf8)
{
    int index;
    int result;
    wn_clear_error();
    if (view == NULL) {
        wn_set_error("wn_node_set_value: view is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    index = view_node_index(view, node);
    if (index < 0) {
        wn_set_error("wn_node_set_value: invalid node handle %llu",
                     (unsigned long long)node);
        return WN_ERR_INVALID_ARGUMENT;
    }
    if (utf8 == NULL) {
        wn_set_error("wn_node_set_value: utf8 is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    if (!wn_core_node_is_input(view->core, index)) {
        wn_set_error("wn_node_set_value: node handle %llu is not a text input",
                     (unsigned long long)node);
        return WN_ERR_INVALID_ARGUMENT;
    }
    result = wn_core_set_input_value(view->core, index, utf8);
    if (result == 1) {
        wn_set_error("wn_node_set_value: '%s' is not valid UTF-8 or contains a "
                     "control character (tab is allowed)", utf8);
        return WN_ERR_UNSUPPORTED;
    }
    if (result == 2) {
        wn_set_error("wn_node_set_value: '%s' exceeds the input max_length or byte capacity",
                     utf8);
        return WN_ERR_INVALID_ARGUMENT;
    }
    if (result != 0) {
        wn_set_error("wn_node_set_value: invalid input node %llu",
                     (unsigned long long)node);
        return WN_ERR_INVALID_ARGUMENT;
    }
    view_mark_geometry(view);
    return WN_OK;
}

const char *wn_view_get_value(wn_view *view, wn_node_id node)
{
    int index;
    const char *value;
    wn_clear_error();
    if (view == NULL) {
        wn_set_error("wn_node_get_value: view is NULL");
        return NULL;
    }
    index = view_node_index(view, node);
    if (index < 0) {
        wn_set_error("wn_node_get_value: invalid node handle %llu",
                     (unsigned long long)node);
        return NULL;
    }
    if (!wn_core_node_is_input(view->core, index)) {
        wn_set_error("wn_node_get_value: node handle %llu is not a text input",
                     (unsigned long long)node);
        return NULL;
    }
    value = wn_core_input_value(view->core, index);
    if (value == NULL) {
        wn_set_error("wn_node_get_value: input %llu has no value",
                     (unsigned long long)node);
        return NULL;
    }
    wn_free_(view->value_scratch);
    view->value_scratch = wn_strdup_(value);
    if (view->value_scratch == NULL) {
        wn_set_error("wn_node_get_value: out of memory");
        return NULL;
    }
    return view->value_scratch;
}

wn_status wn_view_focus_input(wn_view *view, wn_node_id node)
{
    int index;
    wn_clear_error();
    if (view == NULL) {
        wn_set_error("wn_app_focus_input: view is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    index = view_node_index(view, node);
    if (index < 0) {
        wn_set_error("wn_app_focus_input: invalid node handle %llu",
                     (unsigned long long)node);
        return WN_ERR_INVALID_ARGUMENT;
    }
    if (wn_core_focus_input_at_end(view->core, index) < 0) {
        wn_set_error("wn_app_focus_input: node handle %llu is not a focused-capable "
                     "text input (missing, disabled or not an input)",
                     (unsigned long long)node);
        return WN_ERR_INVALID_ARGUMENT;
    }
    view_mark_geometry(view);
    return WN_OK;
}

wn_status wn_view_blur_input(wn_view *view)
{
    wn_clear_error();
    if (view == NULL) {
        wn_set_error("wn_app_blur_input: view is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    (void)wn_core_blur_input(view->core);
    view_mark_geometry(view);
    return WN_OK;
}
