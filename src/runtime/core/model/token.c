/*
 * token.c - blob v10 runtime custom-property overrides (themes).
 *
 * The loader validates TOKENS and stores one token_id per RULES declaration,
 * with the value already resolved at compile time. This unit makes that
 * reference live:
 *
 *   1. wn_token_index_build() groups the token-referencing declarations by
 *      token id once, when the core is created. Cost is two linear passes over
 *      RULES (rules x declarations) and no per-toggle work. Memory is
 *      (token_count + 1) * 4 bytes of offsets plus 8 bytes per
 *      token-referencing declaration (declaration index + rule index); a
 *      document with no tokens allocates nothing.
 *   2. wn_core_set_token() validates the text against the contract of every
 *      declaration that references the token, records the parsed value in a
 *      lazily allocated copy of the declaration table (16 bytes per
 *      declaration, plus one owned string per font-family declaration that is
 *      overridden), and re-merges only the nodes whose compiled or runtime
 *      class mask contains one of those declarations' classes.
 *   3. The class merge applies the recorded declarations last through
 *      wn_class_apply_token_decls() (class_apply.c), so the port of the
 *      existing dirty projection decides paint-only vs relayout.
 *
 * Passing NULL resets a token to its compiled value: the effective
 * declaration entry is restored from the document and every affected node is
 * re-merged from its base. An invalid or unsupported value is rejected before
 * anything changes (all declarations are parsed first, then committed).
 *
 * Supported re-resolution grammars are the single-value forms of the property
 * contracts: colours (hex, rgb()/rgba(), CSS3 names, transparent,
 * currentColor where the property allows it), lengths (px/em/rem/vh/vw/%,
 * auto, normal, border-width keywords), numbers, font-weight, z-index
 * keywords and font-family strings. Composite records (grid-template-columns
 * and the box-shadow pair) keep their compiled value: the blob does not keep
 * the shorthand text, so a token used inside one is rejected as unsupported.
 */
#include <stdlib.h>
#include <string.h>

#include "class_internal.h"
#include "token_internal.h"
#include "wn_internal.h"

/* ------------------------------------------------------------ index build */

int wn_token_index_build(wn_core *c)
{
    const wn_document *doc = c->doc;
    uint32_t token_count;
    uint32_t *offsets = NULL;
    uint32_t *cursor = NULL;
    uint32_t *ids = NULL;
    uint32_t *rules = NULL;
    uint32_t total = 0u;
    uint32_t i;
    uint32_t t;

    if (doc == NULL || doc->token_count <= 0 || doc->class_decl_count <= 0 ||
        doc->class_rule_count <= 0) {
        return 0;
    }
    token_count = (uint32_t)doc->token_count;
    offsets = (uint32_t *)calloc((size_t)token_count + 1u, sizeof(uint32_t));
    if (offsets == NULL) {
        return -1;
    }
    for (i = 0; i < (uint32_t)doc->class_rule_count; ++i) {
        const WnBlobRule *rule = &doc->class_rules[i];
        uint32_t d;
        for (d = 0; d < (uint32_t)rule->decl_count; ++d) {
            uint32_t id = doc->class_decls[rule->decl_offset + d].token_id;
            if (id != 0u) {
                offsets[id] += 1u;
                total += 1u;
            }
        }
    }
    if (total == 0u) {
        free(offsets);
        return 0;
    }
    /* Prefix sum into cumulative ends: token t owns
     * [offsets[t - 1], offsets[t]) and offsets[0] stays 0. */
    {
        uint32_t sum = 0u;
        for (t = 1u; t <= token_count; ++t) {
            sum += offsets[t];
            offsets[t] = sum;
        }
        offsets[0] = 0u;
    }
    ids = (uint32_t *)malloc((size_t)total * sizeof(uint32_t));
    rules = (uint32_t *)malloc((size_t)total * sizeof(uint32_t));
    cursor = (uint32_t *)malloc(((size_t)token_count + 1u) * sizeof(uint32_t));
    if (ids == NULL || rules == NULL || cursor == NULL) {
        free(offsets);
        free(ids);
        free(rules);
        free(cursor);
        return -1;
    }
    /* The fill cursor starts at the first slot of each token. */
    cursor[0] = 0u;
    for (t = 1u; t <= token_count; ++t) {
        cursor[t] = offsets[t - 1u];
    }
    for (i = 0; i < (uint32_t)doc->class_rule_count; ++i) {
        const WnBlobRule *rule = &doc->class_rules[i];
        uint32_t d;
        for (d = 0; d < (uint32_t)rule->decl_count; ++d) {
            uint32_t index = rule->decl_offset + d;
            uint32_t id = doc->class_decls[index].token_id;
            uint32_t slot;
            if (id == 0u) {
                continue;
            }
            slot = cursor[id];
            cursor[id] = slot + 1u;
            ids[slot] = index;
            rules[slot] = i;
        }
    }
    free(cursor);
    c->token_decl_offsets = offsets;
    c->token_decl_ids = ids;
    c->token_decl_rules = rules;
    c->token_decl_count = (int)total;
    return 0;
}

void wn_token_index_free(wn_core *c)
{
    uint32_t t;
    if (c == NULL) {
        return;
    }
    if (c->token_value != NULL) {
        for (t = 0; t < (uint32_t)c->doc->token_count; ++t) {
            wn_free_(c->token_value[t]);
        }
    }
    if (c->decl_text != NULL) {
        uint32_t d;
        for (d = 0; d < (uint32_t)c->doc->class_decl_count; ++d) {
            wn_free_(c->decl_text[d]);
        }
    }
    free(c->token_decl_offsets);
    free(c->token_decl_ids);
    free(c->token_decl_rules);
    free(c->token_value);
    free(c->decl_effective);
    free(c->decl_text);
    c->token_decl_offsets = NULL;
    c->token_decl_ids = NULL;
    c->token_decl_rules = NULL;
    c->token_value = NULL;
    c->decl_effective = NULL;
    c->decl_text = NULL;
    c->token_decl_count = 0;
    c->token_override_count = 0;
}

/* --------------------------------------------------------------- changing */

/* 1 when the declaration table must be copied before patching (first change). */
static int token_tables_reserve(wn_core *c)
{
    if (c->decl_effective == NULL) {
        size_t bytes = (size_t)c->doc->class_decl_count * sizeof(WnBlobRuleDecl);
        WnBlobRuleDecl *copy = (WnBlobRuleDecl *)malloc(bytes);
        if (copy == NULL) {
            return -1;
        }
        memcpy(copy, c->doc->class_decls, bytes);
        c->decl_effective = copy;
    }
    if (c->decl_text == NULL) {
        size_t count = (size_t)c->doc->class_decl_count;
        char **texts = (char **)calloc(count, sizeof(char *));
        if (texts == NULL) {
            return -1;
        }
        c->decl_text = texts;
    }
    if (c->token_value == NULL) {
        size_t count = (size_t)c->doc->token_count;
        char **values = (char **)calloc(count, sizeof(char *));
        if (values == NULL) {
            return -1;
        }
        c->token_value = values;
    }
    return 0;
}

static void token_recompute_nodes(wn_core *c, uint32_t token_id)
{
    uint32_t classes[WN_MAX_DOC_CLASS_WORDS];
    uint32_t start;
    uint32_t end;
    uint32_t k;
    int word;
    int node;

    if (c->token_decl_offsets == NULL) {
        return;
    }
    memset(classes, 0, sizeof(classes));
    start = c->token_decl_offsets[token_id - 1u];
    end = c->token_decl_offsets[token_id];
    for (k = start; k < end; ++k) {
        uint32_t rule = c->token_decl_rules[k];
        uint32_t class_id = c->doc->class_rules[rule].class_id;
        if (class_id == 0u || class_id > (uint32_t)c->doc->class_count) {
            continue;
        }
        {
            uint32_t bit = class_id - 1u;
            classes[bit >> 5] |= (uint32_t)(1u << (bit & 31u));
        }
    }
    for (node = 0; node < c->node_count; ++node) {
        if (!c->alive[node]) {
            continue;
        }
        for (word = 0; word < WN_MAX_DOC_CLASS_WORDS; ++word) {
            uint32_t mask = c->nodes[node].class_mask[word] |
                            c->class_state[node].mask[word];
            if ((mask & classes[word]) != 0u) {
                wn_core_class_recompute(c, node);
                break;
            }
        }
    }
}

const wn_document *wn_core_document(const wn_core *core)
{
    return core != NULL ? core->doc : NULL;
}

int wn_core_set_token(wn_core *c, uint32_t token_id, const char *value)
{
    const wn_document *doc;
    uint32_t start;
    uint32_t end;
    uint32_t count;
    uint32_t k;
    WnBlobRuleDecl *parsed = NULL;
    char **texts = NULL;
    char *copy = NULL;
    int overridden;

    if (c == NULL || c->doc == NULL || token_id == 0u ||
        token_id > (uint32_t)c->doc->token_count) {
        return WN_TOKEN_VALUE_INVALID;
    }
    if (c->token_decl_offsets == NULL) {
        /* No RULES declaration references any token: nothing to re-resolve. */
        return WN_TOKEN_VALUE_OK;
    }
    doc = c->doc;
    start = c->token_decl_offsets[token_id - 1u];
    end = c->token_decl_offsets[token_id];
    overridden = c->token_value != NULL && c->token_value[token_id - 1u] != NULL;
    count = end - start;
    if (count == 0u) {
        /* No RULES declaration references the token: nothing to re-resolve,
         * so both setting and resetting it are harmless no-ops. */
        return WN_TOKEN_VALUE_OK;
    }
    if (value == NULL) {
        if (!overridden) {
            return WN_TOKEN_VALUE_OK;
        }
        wn_free_(c->token_value[token_id - 1u]);
        c->token_value[token_id - 1u] = NULL;
        c->token_override_count -= 1;
        for (k = start; k < end; ++k) {
            uint32_t index = c->token_decl_ids[k];
            wn_free_(c->decl_text[index]);
            c->decl_text[index] = NULL;
            c->decl_effective[index] = doc->class_decls[index];
        }
        token_recompute_nodes(c, token_id);
        return WN_TOKEN_VALUE_OK;
    }
    if (value[0] == '\0') {
        return WN_TOKEN_VALUE_INVALID; /* reset is NULL, never "" */
    }
    parsed = (WnBlobRuleDecl *)calloc((size_t)count, sizeof(WnBlobRuleDecl));
    texts = (char **)calloc((size_t)count, sizeof(char *));
    if (parsed == NULL || texts == NULL) {
        free(parsed);
        free(texts);
        return WN_TOKEN_VALUE_OOM;
    }
    for (k = 0; k < count; ++k) {
        uint32_t index = c->token_decl_ids[start + k];
        int result = wn_token_parse_value(&doc->class_decls[index], value,
                                      &parsed[k], &texts[k]);
        if (result != WN_TOKEN_VALUE_OK) {
            uint32_t j;
            for (j = 0; j < k; ++j) {
                free(texts[j]);
            }
            free(parsed);
            free(texts);
            return result;
        }
    }
    copy = wn_strdup_(value);
    if (copy == NULL) {
        uint32_t j;
        for (j = 0; j < count; ++j) {
            free(texts[j]);
        }
        free(parsed);
        free(texts);
        return WN_TOKEN_VALUE_OOM;
    }
    if (token_tables_reserve(c) != 0) {
        uint32_t j;
        for (j = 0; j < count; ++j) {
            free(texts[j]);
        }
        free(parsed);
        free(texts);
        wn_free_(copy);
        return WN_TOKEN_VALUE_OOM;
    }
    /* Commit: every allocation above succeeded. */
    for (k = 0; k < count; ++k) {
        uint32_t index = c->token_decl_ids[start + k];
        wn_free_(c->decl_text[index]);
        c->decl_text[index] = texts[k];
        c->decl_effective[index] = parsed[k];
    }
    free(parsed);
    free(texts);
    wn_free_(c->token_value[token_id - 1u]);
    c->token_value[token_id - 1u] = copy;
    if (!overridden) {
        c->token_override_count += 1;
    }
    token_recompute_nodes(c, token_id);
    return WN_TOKEN_VALUE_OK;
}
