#ifndef WN_BLOB_SECTION_H
#define WN_BLOB_SECTION_H

#include <stdint.h>

#include "document/wn_blob.h"

#if defined(__cplusplus)
extern "C" {
#endif

/* Finds a section and validates that it lies inside the file. Returns NULL
 * when the id is absent or the entry is out of bounds. Shared by the loader
 * and the v10 validator; the previous private copy lived in wn_blob.c. */
const WnBlobSection *wn_blob_find_section(const WnBlobSection *sections,
                                          uint32_t count, uint32_t id,
                                          uint32_t file_size,
                                          uint32_t *out_size);

#if defined(__cplusplus)
}
#endif

#endif
