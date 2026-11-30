/*
 * wn_clipboard.c - clipboard backends behind wn_clipboard_ops.
 *
 * windows: the real desktop clipboard (CF_UNICODETEXT).
 * memory:  a fixed process-local buffer, deterministic and free of any other
 *          process; this is what the suites install through --clipboard=memory.
 */
#include "wn_clipboard.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#endif

#define WN_CLIPBOARD_MEMORY_CAPACITY 4096

static char g_memory_text[WN_CLIPBOARD_MEMORY_CAPACITY];

static void memory_set(void *context, const char *text)
{
    (void)context;
    if (text == NULL) {
        g_memory_text[0] = '\0';
        return;
    }
    snprintf(g_memory_text, sizeof(g_memory_text), "%s", text);
}

static int memory_get(void *context, char *out, int capacity)
{
    size_t length;
    (void)context;
    if (out == NULL || capacity <= 0) {
        return 0;
    }
    length = strlen(g_memory_text);
    if (length >= (size_t)capacity) {
        length = (size_t)capacity - 1;
    }
    memcpy(out, g_memory_text, length);
    out[length] = '\0';
    return (int)length;
}

static const wn_clipboard_ops g_memory_ops = {NULL, memory_set, memory_get};

#if defined(_WIN32)
static void windows_set(void *context, const char *text)
{
    int length;
    HGLOBAL memory;
    wchar_t *wide;
    (void)context;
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

static int windows_get(void *context, char *out, int capacity)
{
    int copied = 0;
    (void)context;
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
                int bytes = WideCharToMultiByte(CP_UTF8, 0, wide, -1, NULL, 0,
                                                NULL, NULL);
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

static const wn_clipboard_ops g_windows_ops = {NULL, windows_set, windows_get};
#else
static void windows_set(void *context, const char *text)
{
    (void)context;
    (void)text;
}

static int windows_get(void *context, char *out, int capacity)
{
    (void)context;
    if (out != NULL && capacity > 0) {
        out[0] = '\0';
    }
    return 0;
}

static const wn_clipboard_ops g_windows_ops = {NULL, windows_set, windows_get};
#endif

const wn_clipboard_ops *wn_clipboard_windows(void)
{
    return &g_windows_ops;
}

const wn_clipboard_ops *wn_clipboard_memory(void)
{
    return &g_memory_ops;
}

void wn_clipboard_memory_clear(void)
{
    g_memory_text[0] = '\0';
}

const wn_clipboard_ops *wn_clipboard_by_name(const char *name)
{
    if (name == NULL) {
        return NULL;
    }
    if (strcmp(name, "windows") == 0) {
        return wn_clipboard_windows();
    }
    if (strcmp(name, "memory") == 0) {
        return wn_clipboard_memory();
    }
    return NULL;
}
