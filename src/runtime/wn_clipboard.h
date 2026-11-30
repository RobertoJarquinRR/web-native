/*
 * wn_clipboard.h - internal clipboard seam.
 *
 * The core never touches the OS: copy/cut/paste only move text between the
 * input value buffer and a caller-owned string. The desktop clipboard lives
 * behind this small ops table so the standalone window and the embedded view
 * default to Win32 while suites and demos can install a process-local buffer.
 */
#ifndef WN_CLIPBOARD_H
#define WN_CLIPBOARD_H

#if defined(__cplusplus)
extern "C" {
#endif

typedef struct wn_clipboard_ops {
    void *context;
    /* Replaces the clipboard contents with `text_utf8` (NULL empties it). */
    void (*set)(void *context, const char *text_utf8);
    /* Copies the clipboard into `out` as a NUL-terminated UTF-8 string and
     * returns its length in bytes; 0 when empty, unreadable or too small. */
    int (*get)(void *context, char *out, int capacity);
} wn_clipboard_ops;

/* Default desktop implementation (Win32 CF_UNICODETEXT; no-op elsewhere). */
const wn_clipboard_ops *wn_clipboard_windows(void);

/* Process-local buffer for suites and demos: no OS, no other process. */
const wn_clipboard_ops *wn_clipboard_memory(void);
/* Empties the memory clipboard (a test process that runs the demo twice). */
void wn_clipboard_memory_clear(void);

/* "windows" or "memory"; NULL for an unknown name. */
const wn_clipboard_ops *wn_clipboard_by_name(const char *name);

#if defined(__cplusplus)
}
#endif

#endif /* WN_CLIPBOARD_H */
