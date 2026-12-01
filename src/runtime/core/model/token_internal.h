#ifndef WN_TOKEN_INTERNAL_H
#define WN_TOKEN_INTERNAL_H

#include <stddef.h>
#include <stdint.h>

/* wn_core_internal.h already carries WnBlobRuleDecl, the core struct and the
 * property ids; including it keeps the boundary gate on the existing
 * core -> document exception instead of adding one here. */
#include "core/wn_core_internal.h"

/* Result codes shared by the token value parser, the index and the ABI
 * mapping. 0 is success; a rejected value changes nothing. */
enum {
    WN_TOKEN_VALUE_OK = 0,
    WN_TOKEN_VALUE_INVALID = -1,
    WN_TOKEN_VALUE_UNSUPPORTED = -2,
    WN_TOKEN_VALUE_OOM = -3
};

/* Small lexical helpers shared by the colour and value parsers. */
int wn_token_span_ieq(const char *text, size_t length, const char *keyword);
int wn_token_number(const char *text, size_t length, double *out);

/* token_color.c: 1 when the text is a colour. currentColor reports
 * current = 1 with argb 0. */
int wn_token_parse_color(const char *text, size_t length, uint32_t *argb,
                         int *current);

/* token_value.c: parses one token value against the contract of one
 * declaration. Only unit/value/flags change; property, token id and
 * !important are preserved. */
int wn_token_parse_value(const WnBlobRuleDecl *decl, const char *value,
                         WnBlobRuleDecl *out, char **out_text);

#endif
