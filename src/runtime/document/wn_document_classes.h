#ifndef WN_DOCUMENT_CLASSES_H
#define WN_DOCUMENT_CLASSES_H

#include <stdint.h>

#include "document/wn_blob.h"
#include "document/wn_blob_error.h"
#include "document/wn_document_format.h"

#if defined(__cplusplus)
extern "C" {
#endif

/* Blob v8 class model: header/version policy, validation of CLASSES, RULES and
 * TOKENS, and the read-only class lookups. Everything here is internal to the
 * document module; the public surface is declared in include/webnative.h. */

typedef struct {
    const WnBlobClass *classes;
    uint32_t class_count;
    const WnBlobRule *rules;
    uint32_t rule_count;
    const WnBlobRuleDecl *decls;
    uint32_t decl_count;
    const WnBlobToken *tokens;
    uint32_t token_count;
    const char *strings;
    uint32_t strings_size;
    uint32_t class_section_size;
    uint32_t rules_section_size;
    uint32_t token_section_size;
} WnBlobClassTable;

struct wn_document;

/* Blob v9: validates one min/max box (flags, one value lane, finite and
 * non-negative numbers). Returns 0 and records a message on failure. */
int wn_blob_node_boxes(const WnBlobNode *src, UiNode *dst, uint32_t node,
                       const char *origin);

/* Checks magic and the version rule. v9 is the only accepted version; v8 and
 * v7 get WN_BLOB_ERROR_VERSION_V8/_V7 with a message that says to recompile.
 * Resets the typed error slot. Returns 1 when the header is accepted. */
int wn_blob_check_header(const WnBlobHeader *header, const char *origin);

/* Validates the three v8 sections and every node's class mask against
 * CLASSES, then records the table on `document`. On failure it records a typed
 * error (CLASSES/RULES/TOKENS/NODE_MASK) and returns 0. The document borrows
 * the blob storage (mapping or caller buffer), same lifetime as the strings. */
int wn_blob_load_class_table(struct wn_document *document,
                             const unsigned char *data,
                             const WnBlobHeader *header,
                             const WnBlobSection *sections,
                             const WnBlobNode *nodes,
                             const char *pool,
                             uint32_t pool_size,
                             const char *origin);

#if defined(__cplusplus)
}
#endif

#endif
