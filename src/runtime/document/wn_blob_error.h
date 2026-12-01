#ifndef WN_BLOB_ERROR_H
#define WN_BLOB_ERROR_H

#include "document/wn_blob.h"

#if defined(__cplusplus)
extern "C" {
#endif

/* Records a typed blob error with the standard
 * "wn_document_load_blob: <origin>: <detail>" message. Always returns 0 so a
 * validator can `return wn_blob_fail(...)`. */
int wn_blob_fail(WnBlobError code, const char *origin, const char *format, ...);

/* Clears the thread-local typed slot (the version check starts every load). */
void wn_blob_error_reset(void);

#if defined(__cplusplus)
}
#endif

#endif
