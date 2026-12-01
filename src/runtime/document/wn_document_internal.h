#ifndef WN_DOCUMENT_INTERNAL_H
#define WN_DOCUMENT_INTERNAL_H

#include "document/wn_blob.h"
#include "document/wn_document_classes.h"
#include "document/wn_document_format.h"
#include "wn_core.h"

/* ABI v6: documents are reference counted. The builtin document uses this
 * sentinel so retain/release never touch its storage. */
#define WN_DOCUMENT_STATIC_REFS 0x7FFFFFFF

struct wn_document {
    const UiNode *nodes;
    int node_count;
    const char *const *names;
    int viewport_width;
    int viewport_height;
    const UiInput *inputs;
    int input_count;

    /* Owned by the loader when the document came from a .wnui file. */
    void *mapping;
    void *mapping_handle;
    /* 1 only when this document owns the mapping above. Documents parsed from
     * a caller-owned memory buffer leave it 0 and never unmap. */
    int owns_mapping;
    UiNode *owned_nodes;
    const char **owned_names;
    UiInput *owned_inputs;
    /* Blob v6 state styles; UiNode.state_styles points into this block. */
    UiStateStyle *owned_states;

    /* Blob v8 class model. All three tables borrow the blob storage (the
     * mapping or the caller buffer, same lifetime as the string pool) and are
     * fully validated by the loader before they land here. */
    const WnBlobClass *classes;
    int class_count;
    const WnBlobRule *class_rules;
    int class_rule_count;
    const WnBlobRuleDecl *class_decls;
    int class_decl_count;
    const WnBlobToken *tokens;
    int token_count;
    /* String pool base, kept for class/token name lookups. */
    const char *strings;
    uint32_t strings_size;
    /* On-disk sizes of the three v8 sections (0 when absent); the dump
     * reports them. */
    uint32_t class_section_size;
    uint32_t rules_section_size;
    uint32_t token_section_size;

    /* Blob v10 gradient stops: borrowed from the blob storage, same lifetime
     * as the string pool. `UiNode.fill.stop_offset` indexes this table. */
    const WnBlobStop *stops;
    uint32_t stop_count;
    uint32_t stops_section_size;

    int refs;
};

#endif
