/*
 * window.c - Win32 standalone window, input routing and frame loop.
 *
 * This is the live demo path: the same core/view objects as the offscreen
 * suites, driven by synthetic or real WM_* messages.
 */
#include "tools/runtime/runtime_private.h"

#include <stdio.h>
#include <string.h>

#define WINDOW_CLASS L"WebNativeR2Window"
#define WINDOW_TITLE L"webnative R2 core - runtime layout + wgpu-native"

static volatile LONG g_running = 1;
static int g_need_layout = 1;
static int g_need_geometry = 1;
static int g_need_configure = 1;
static int g_frame_index = 0;
static double g_last_layout_ms = 0.0;
static double g_cpu_frame_total = 0.0;
static int g_demo_stage = 0;

static void log_reflow(const char *why)
{
    double t0 = r2_now_ms();
    r2_layout_page((float)g_window_width, (float)g_window_height);
    g_last_layout_ms = r2_now_ms() - t0;
    r2_build_geometry((float)g_window_width, (float)g_window_height);
    g_need_layout = 0;
    g_need_geometry = 0;
    int c0 = r2_find_node_contains("/div.card");
    int c2 = r2_find_node_contains("/div.card[2]");
    printf("%s: %dx%d layout %.3fms", why, g_window_width, g_window_height, g_last_layout_ms);
    if (c0 >= 0 && c2 >= 0) {
        printf(" card0_y=%.1f card2_y=%.1f", g_rects[c0].y, g_rects[c2].y);
    }
    printf(" vertices=%d glyph_vertices=%d image_vertices=%d\n",
           g_vertex_count, g_glyph_vertex_count, g_image_vertex_count);
    fflush(stdout);
}

static void set_client_size(HWND hwnd, int client_w, int client_h)
{
    RECT rect = {0, 0, client_w, client_h};
    DWORD style = (DWORD)GetWindowLongPtrW(hwnd, GWL_STYLE);
    DWORD exstyle = (DWORD)GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    AdjustWindowRectEx(&rect, style, FALSE, exstyle);
    SetWindowPos(hwnd, NULL, 0, 0, rect.right - rect.left, rect.bottom - rect.top,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

/* ------------------------------------------------ window text input (v4) */

static uint32_t input_modifiers(void)
{
    uint32_t mods = 0;
    if (GetKeyState(VK_SHIFT) & 0x8000) mods |= WN_KEY_MOD_SHIFT;
    if (GetKeyState(VK_CONTROL) & 0x8000) mods |= 0x02u;
    if (GetKeyState(VK_MENU) & 0x8000) mods |= 0x04u;
    return mods;
}

static void r2_clipboard_set(const char *text)
{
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
}

static int r2_clipboard_get(char *out, int capacity)
{
    int copied = 0;
    if (out == NULL || capacity <= 0) {
        return 0;
    }
    out[0] = '\0';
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
    return copied;
}

static void log_input_value(const char *why, int node)
{
    const char *value = wn_core_input_value(g_core, node);
    printf("input: %s node=%d value=\"%s\"\n", why, node, value != NULL ? value : "");
    fflush(stdout);
}

/* Returns 1 when the key was consumed. */
static int window_input_key(int key)
{
    char buffer[256];
    uint32_t mods = input_modifiers();
    int node = wn_core_input_focused(g_core);
    int value_changed = 0;
    int visual_changed = 0;
    if (node < 0) {
        return 0;
    }
    if (mods & 0x02u) {
        if (key == WN_KEY_A) {
            wn_core_input_select_all(g_core, &visual_changed);
        } else if (key == WN_KEY_C) {
            int copied = wn_core_input_copy(g_core, buffer, (int)sizeof(buffer));
            if (copied > 0) r2_clipboard_set(buffer);
            log_input_value("copy", node);
        } else if (key == WN_KEY_X) {
            int copied = wn_core_input_cut(g_core, buffer, (int)sizeof(buffer),
                                           &value_changed, &visual_changed);
            if (copied > 0) r2_clipboard_set(buffer);
            if (value_changed) log_input_value("cut", node);
        } else if (key == WN_KEY_V) {
            if (r2_clipboard_get(buffer, (int)sizeof(buffer)) > 0) {
                wn_core_input_paste(g_core, buffer, &value_changed, &visual_changed);
            }
            if (value_changed) log_input_value("paste", node);
        } else {
            return 0;
        }
    } else {
        if (wn_core_input_key(g_core, key, mods, &value_changed, &visual_changed) < 0) {
            return 0;
        }
        if (value_changed) log_input_value("key", node);
    }
    if (visual_changed || value_changed) {
        g_need_geometry = 1;
    }
    return 1;
}

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    switch (msg) {
    case WM_CLOSE:
        g_running = 0;
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    case WM_SIZE:
        g_window_width = LOWORD(lparam);
        g_window_height = HIWORD(lparam);
        g_need_layout = 1;
        g_need_configure = 1;
        return 0;
    case WM_KEYDOWN:
        if (window_input_key((int)wparam)) {
            return 0;
        }
        if (wparam == VK_ESCAPE && wn_core_input_focused(g_core) < 0) {
            g_running = 0;
            return 0;
        }
        return 0;
    case WM_CHAR: {
        int value_changed = 0;
        int visual_changed = 0;
        if (wn_core_input_char(g_core, (uint32_t)wparam,
                               &value_changed, &visual_changed) >= 0) {
            if (value_changed) {
                log_input_value("char", wn_core_input_focused(g_core));
            }
            if (value_changed || visual_changed) {
                g_need_geometry = 1;
            }
        }
        return 0;
    }
    case WM_MOUSEMOVE: {
        int x = (int)(short)LOWORD(lparam);
        int y = (int)(short)HIWORD(lparam);
        int before = g_hover;
        int hit = wn_core_pointer_move(g_core, (float)x, (float)y);
        if (hit != before) {
            g_need_geometry = 1;
        }
        TRACKMOUSEEVENT track;
        memset(&track, 0, sizeof(track));
        track.cbSize = sizeof(track);
        track.dwFlags = TME_LEAVE;
        track.hwndTrack = hwnd;
        TrackMouseEvent(&track);
        return 0;
    }
    case WM_MOUSELEAVE:
        if (g_hover != -1) {
            wn_core_pointer_leave(g_core);
            g_need_geometry = 1;
        }
        return 0;
    case WM_MOUSEWHEEL: {
        POINT point;
        int notches;
        int container;
        point.x = (int)(short)LOWORD(lparam);
        point.y = (int)(short)HIWORD(lparam);
        ScreenToClient(hwnd, &point);
        notches = (int)GET_WHEEL_DELTA_WPARAM(wparam) / WHEEL_DELTA;
        if (notches == 0) {
            notches = GET_WHEEL_DELTA_WPARAM(wparam) > 0 ? 1 : -1;
        }
        container = wn_core_wheel(g_core, (float)point.x, (float)point.y,
                                  0.0f, (float)(-notches * 120));
        if (container >= 0) {
            g_need_geometry = 1;
            printf("wheel: (%ld,%ld) notches=%d -> node=%d %s scroll=%.1f/%.1f\n",
                   point.x, point.y, notches, container, g_document->names[container],
                   wn_core_scroll_offset(g_core, container),
                   wn_core_scroll_max(g_core, container));
            fflush(stdout);
        }
        return 0;
    }
    case WM_LBUTTONDOWN: {
        int x = (int)(short)LOWORD(lparam);
        int y = (int)(short)HIWORD(lparam);
        wn_core_pointer_down(g_core, (float)x, (float)y);
        SetCapture(hwnd);
        g_need_geometry = 1;
        return 0;
    }
    case WM_LBUTTONUP: {
        int x = (int)(short)LOWORD(lparam);
        int y = (int)(short)HIWORD(lparam);
        int press = g_press;
        int hit = wn_core_pointer_up(g_core, (float)x, (float)y);
        if (press >= 0 && hit == press && g_document->nodes[press].action == ACTION_SELECT) {
            printf("click: node=%d %s -> selected\n", press, g_document->names[press]);
            fflush(stdout);
        }
        ReleaseCapture();
        g_need_geometry = 1;
        return 0;
    }
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

int r2_run_window(void)
{
    wn_view *view = NULL;
    HWND hwnd = NULL;
    int exit_code = 1;
    int frames = 0;
    double t_start, t_ready;

    {
        HINSTANCE hinst = GetModuleHandleW(NULL);
        WNDCLASSEXW wc;
        DWORD style = WS_OVERLAPPEDWINDOW;
        RECT rect = {0, 0, g_window_width, g_window_height};

        memset(&wc, 0, sizeof(wc));
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = wnd_proc;
        wc.hInstance = hinst;
        wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
        wc.lpszClassName = WINDOW_CLASS;
        if (!RegisterClassExW(&wc)) {
            fprintf(stderr, "error: RegisterClassExW failed\n");
            return 1;
        }
        AdjustWindowRect(&rect, style, FALSE);
        hwnd = CreateWindowExW(0, WINDOW_CLASS, WINDOW_TITLE, style,
                               CW_USEDEFAULT, CW_USEDEFAULT,
                               rect.right - rect.left, rect.bottom - rect.top,
                               NULL, NULL, hinst, NULL);
        if (hwnd == NULL) {
            fprintf(stderr, "error: CreateWindowExW failed\n");
            return 1;
        }
        ShowWindow(hwnd, SW_SHOW);
        UpdateWindow(hwnd);
    }

    t_start = r2_now_ms();

    view = wn_view_create_with_core(hwnd, g_core, g_window_width, g_window_height);
    if (view == NULL) {
        fprintf(stderr, "error: %s\n", wn_last_error());
        goto cleanup;
    }
    if (wn_view_load(view, "", NULL, NULL) != WN_OK) {
        fprintf(stderr, "error: %s\n", wn_last_error());
        goto cleanup;
    }
    printf("adapter: backend=%s\n",
           wn_view_backend(view) != NULL ? wn_view_backend(view) : "(unknown)");
    printf("adapter: device=%s\n",
           wn_view_device(view) != NULL ? wn_view_device(view) : "(unknown)");
    fflush(stdout);

    t_ready = r2_now_ms();

    while (g_running) {
        MSG msg;

        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                g_running = 0;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (!g_running) {
            break;
        }
        if (g_window_width <= 0 || g_window_height <= 0 || IsIconic(hwnd)) {
            Sleep(10);
            continue;
        }

        if (g_need_layout) {
            log_reflow("WM_SIZE/layout");
        } else if (g_need_geometry) {
            r2_build_geometry((float)g_window_width, (float)g_window_height);
            g_need_geometry = 0;
        }
        if (g_need_configure) {
            wn_view_resize(view, g_window_width, g_window_height, 0.0f);
            g_need_configure = 0;
            printf("surface: reconfigured %dx%d\n", g_window_width, g_window_height);
            fflush(stdout);
        }
        {
            double t_cpu_frame = r2_now_ms();
            if (wn_view_render(view) != 0) {
                fprintf(stderr, "error: %s\n", wn_last_error());
                break;
            }
            g_cpu_frame_total += r2_now_ms() - t_cpu_frame;
            wn_view_display_counts(view, &g_vertex_count, &g_glyph_vertex_count,
                                   &g_image_vertex_count);
            g_last_image_cache = wn_view_image_cache_count(view);
        }

        ++frames;
        ++g_frame_index;

        if (g_resize_demo) {
            if (g_demo_stage == 0 && g_frame_index >= 5) {
                g_demo_stage = 1;
                printf("resize-demo: frame %d -> client 560x640\n", g_frame_index);
                fflush(stdout);
                set_client_size(hwnd, 560, 640);
            } else if (g_demo_stage == 1 && g_frame_index >= 15) {
                g_demo_stage = 2;
                printf("resize-demo: frame %d -> client 960x640\n", g_frame_index);
                fflush(stdout);
                set_client_size(hwnd, 960, 640);
            }
        }

        /* Real Win32 input path: synthetic WM_MOUSEMOVE / LBUTTONDOWN / UP
         * are dispatched through the window procedure and hit testing. When
         * the fixture has no action node, the demo targets the first text
         * input and adds WM_CHAR / VK_BACK. */
        if (g_input_demo) {
            int node = r2_first_interactive_node();
            int input_mode = 0;
            if (node < 0) {
                node = r2_first_input_node();
                input_mode = node >= 0;
            }
            if (node >= 0) {
                int cx = (int)(g_rects[node].x + g_rects[node].w * 0.5f);
                int cy = (int)(g_rects[node].y + g_rects[node].h * 0.5f);
                LPARAM point = MAKELPARAM(cx, cy);
                if (g_frame_index == 8) {
                    SendMessageW(hwnd, WM_MOUSEMOVE, 0, point);
                    printf("input-demo: WM_MOUSEMOVE (%d,%d) -> hover=%d %s\n",
                           cx, cy, g_hover, g_hover >= 0 ? g_document->names[g_hover] : "(none)");
                    fflush(stdout);
                } else if (g_frame_index == 9) {
                    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, point);
                    printf("input-demo: WM_LBUTTONDOWN -> press=%d %s\n",
                           g_press, g_press >= 0 ? g_document->names[g_press] : "(none)");
                    fflush(stdout);
                } else if (g_frame_index == 10) {
                    SendMessageW(hwnd, WM_LBUTTONUP, 0, point);
                    printf("input-demo: WM_LBUTTONUP -> selected=%d %s\n",
                           g_selected, g_selected >= 0 ? g_document->names[g_selected] : "(none)");
                    fflush(stdout);
                } else if (input_mode && g_frame_index == 12) {
                    SendMessageW(hwnd, WM_CHAR, (WPARAM)'a', 0);
                    printf("input-demo: WM_CHAR 'a'\n");
                    fflush(stdout);
                } else if (input_mode && g_frame_index == 13) {
                    SendMessageW(hwnd, WM_CHAR, (WPARAM)'b', 0);
                    printf("input-demo: WM_CHAR 'b'\n");
                    fflush(stdout);
                } else if (input_mode && g_frame_index == 14) {
                    SendMessageW(hwnd, WM_KEYDOWN, VK_BACK, 0);
                    printf("input-demo: WM_KEYDOWN VK_BACK\n");
                    fflush(stdout);
                } else if (input_mode && g_frame_index == 15) {
                    const char *value = wn_core_input_value(g_core, node);
                    printf("input-demo: value=\"%s\" focused=%d\n",
                           value != NULL ? value : "(null)",
                           wn_core_input_focused(g_core) == node ? 1 : 0);
                    fflush(stdout);
                } else if (!input_mode && g_frame_index == 12) {
                    SendMessageW(hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(900, 600));
                    printf("input-demo: WM_MOUSEMOVE away -> hover=%d\n", g_hover);
                    fflush(stdout);
                }
            }
        }

        if (g_max_frames > 0 && frames >= g_max_frames) {
            break;
        }
    }

    printf("window: closed after %d frame(s), init %.2f ms, %.2f ms/frame average\n",
           frames, t_ready - t_start,
           frames > 0 ? (r2_now_ms() - t_ready) / (double)frames : 0.0);
    printf("window: last layout %.3f ms at %dx%d, vertices=%d glyph_vertices=%d\n",
           g_last_layout_ms, g_window_width, g_window_height, g_vertex_count,
           g_glyph_vertex_count);
    printf("window: cpu frame %.3f ms average (layout excluded, present/vsync excluded)\n",
           frames > 0 ? g_cpu_frame_total / (double)frames : 0.0);
    fflush(stdout);
    exit_code = 0;

cleanup:
    if (view != NULL) {
        wn_view_destroy(view);
    }
    if (hwnd != NULL) DestroyWindow(hwnd);
    return exit_code;
}
