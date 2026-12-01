#ifndef WN_BLOB_V10_H
#define WN_BLOB_V10_H

#include <stdint.h>

#include "document/wn_blob.h"
#include "document/wn_document_format.h"

#if defined(__cplusplus)
extern "C" {
#endif

/* Blob v10 validation lives outside wn_blob.c and wn_document_classes.c so both
 * stay below their reviewed file-size ceilings. The loader calls prepare()
 * before it allocates a document (a corrupt field never half-applies), then
 * copies the already-validated node fields with node(). */

typedef struct {
    const WnBlobStop *records;
    uint32_t stop_count;
    uint32_t section_size;
} WnBlobStops;

struct wn_document;

/* Validates the optional STOPS section and every node's fill descriptor and
 * aspect-ratio field. `nodes` is the borrowed on-disk node array. Records a
 * typed error (STOPS/NODE_FILL/NODE_RATIO) and returns 0 on failure. */
int wn_blob_v10_prepare(const unsigned char *data, const WnBlobHeader *header,
                        const WnBlobSection *sections, const WnBlobNode *nodes,
                        WnBlobStops *out, const char *origin);

/* Copies the pre-validated v10 fields of one node into the runtime projection. */
void wn_blob_v10_node(const WnBlobNode *src, UiNode *dst);

/* Records the borrowed stop table on the document. */
void wn_blob_v10_attach(struct wn_document *document, const WnBlobStops *stops);

#if defined(__cplusplus)
}
#endif

#endif
