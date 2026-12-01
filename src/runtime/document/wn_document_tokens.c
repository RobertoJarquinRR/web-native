/*
 * wn_document_tokens.c - blob v10 read-only TOKENS table.
 *
 * The loader already validated that the table is sorted by name and that both
 * offsets reach NUL inside the string pool, so these lookups are plain binary
 * searches over the borrowed records. Runtime overrides are core state
 * (core/model/token.c); this surface always reports the compiled values.
 */
#include <string.h>

#include "webnative.h"
#include "document/wn_document_internal.h"

static const char *token_pool_string(const wn_document *document, uint32_t offset)
{
    if (document->strings == NULL || offset == 0u ||
        offset >= document->strings_size) {
        return NULL;
    }
    return memchr(document->strings + offset, '\0',
                  (size_t)(document->strings_size - offset)) != NULL
               ? document->strings + offset
               : NULL;
}

uint32_t wn_document_token_count(const wn_document *document)
{
    if (document == NULL || document->token_count < 0) {
        return 0;
    }
    return (uint32_t)document->token_count;
}

uint32_t wn_document_token_id(const wn_document *document, const char *name)
{
    uint32_t low;
    uint32_t high;
    if (document == NULL || document->tokens == NULL || name == NULL ||
        name[0] == '\0') {
        return 0;
    }
    low = 0u;
    high = (uint32_t)document->token_count;
    while (low < high) {
        uint32_t mid = low + (high - low) / 2u;
        const char *candidate =
            token_pool_string(document, document->tokens[mid].name);
        int order;
        if (candidate == NULL) {
            return 0;
        }
        order = strcmp(name, candidate);
        if (order == 0) {
            return mid + 1u;
        }
        if (order < 0) {
            high = mid;
        } else {
            low = mid + 1u;
        }
    }
    return 0;
}

const char *wn_document_token_name(const wn_document *document, uint32_t token_id)
{
    if (document == NULL || document->tokens == NULL || token_id == 0u ||
        token_id > (uint32_t)document->token_count) {
        return NULL;
    }
    return token_pool_string(document, document->tokens[token_id - 1u].name);
}

const char *wn_document_token_value(const wn_document *document, uint32_t token_id)
{
    if (document == NULL || document->tokens == NULL || token_id == 0u ||
        token_id > (uint32_t)document->token_count) {
        return NULL;
    }
    return token_pool_string(document, document->tokens[token_id - 1u].value);
}
