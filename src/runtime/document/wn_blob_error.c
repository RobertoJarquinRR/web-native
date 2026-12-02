/*
 * wn_blob_error.c - typed blob load errors.
 *
 * Split out of wn_document_classes.c (which is at the soft cap) so blob v10
 * validators in another unit can record the same typed code and message.
 */
#include <stdarg.h>
#include <stdio.h>

#include "webnative.h"
#include "document/wn_document_classes.h"
#include "wn_internal.h"

/* thread_local is a keyword in C23; this is the parse diagnostic cache, read on
 * the thread that loaded the document. */
static thread_local WnBlobError g_blob_error;

WnBlobError wn_blob_last_error(void)
{
    return g_blob_error;
}

void wn_blob_error_reset(void)
{
    g_blob_error = WN_BLOB_ERROR_NONE;
}

/* Formats "wn_document_load_blob: <origin>: <detail>" and records the typed
 * code. Always returns 0 so callers can `return wn_blob_fail(...)`. */
int wn_blob_fail(WnBlobError code, const char *origin, const char *format, ...)
{
    char detail[WN_ERROR_CAP];
    char message[WN_ERROR_CAP];
    va_list args;
    va_start(args, format);
    vsnprintf(detail, sizeof(detail), format, args);
    va_end(args);
    detail[sizeof(detail) - 1] = '\0';
    snprintf(message, sizeof(message), "wn_document_load_blob: %s: %s", origin, detail);
    message[sizeof(message) - 1] = '\0';
    g_blob_error = code;
    wn_set_error_raw(message);
    return 0;
}
