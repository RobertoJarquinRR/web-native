#ifndef WN_BLOB_MAP_H
#define WN_BLOB_MAP_H

#include <stddef.h>

#if defined(__cplusplus)
extern "C" {
#endif

/* Read-only mapping of a .wnui file. Kept out of wn_blob.c so the loader stays
 * below its reviewed file-size ceiling. The loader owns the handle, borrows
 * `data` for the document's lifetime and always closes what it opened. */
typedef struct {
    void *mapping;
    void *mapping_handle;
    const unsigned char *data;
    size_t size;
} WnBlobMap;

/* Maps `path` read-only. Returns 0 on success and fills `map`. */
int wn_blob_map_open(WnBlobMap *map, const char *path);

/* Releases whichever handle the platform uses. Safe on a zeroed map. */
void wn_blob_map_close(WnBlobMap *map);

#if defined(__cplusplus)
}
#endif

#endif
