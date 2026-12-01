/*
 * token_value.c - value grammar for blob v10 runtime token values.
 *
 * The parser is intentionally the same single-value contract the frontend
 * applies when it interprets a class declaration: lengths keep their unit so
 * the cascade resolves em/rem/vh/vw/% against the node, numbers stay numbers
 * and keywords map to the enum codes the runtime reads. Composite records
 * (grid-template-columns and the box-shadow pair) reject a token override
 * because the blob does not keep the shorthand text.
 */
#include <ctype.h>
#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "class_internal.h"
#include "token_internal.h"

/* ------------------------------------------------------------- helpers */

int wn_token_span_ieq(const char *text, size_t length, const char *keyword)
{
    size_t i;
    size_t word = strlen(keyword);
    if (length != word) {
        return 0;
    }
    for (i = 0; i < length; ++i) {
        unsigned char a = (unsigned char)text[i];
        unsigned char b = (unsigned char)keyword[i];
        if (tolower(a) != tolower(b)) {
            return 0;
        }
    }
    return 1;
}

/* Trims ASCII whitespace around a token value. */
static void span_trim(const char **text, size_t *length)
{
    const char *s = *text;
    size_t n = *length;
    while (n > 0u && isspace((unsigned char)s[0])) {
        s += 1;
        n -= 1u;
    }
    while (n > 0u && isspace((unsigned char)s[n - 1u])) {
        n -= 1u;
    }
    *text = s;
    *length = n;
}

/* CSS <number>: optional sign, digits with at most one dot, no exponent. */
static int number_syntax(const char *text, size_t length)
{
    size_t i = 0u;
    int digits = 0;
    int dot = 0;
    if (length == 0u) {
        return 0;
    }
    if (text[0] == '+' || text[0] == '-') {
        i = 1u;
    }
    for (; i < length; ++i) {
        if (text[i] >= '0' && text[i] <= '9') {
            digits = 1;
        } else if (text[i] == '.' && !dot) {
            dot = 1;
        } else {
            return 0;
        }
    }
    return digits;
}

int wn_token_number(const char *text, size_t length, double *out)
{
    char buffer[64];
    char *end = NULL;
    double value;
    if (length == 0u || length >= sizeof(buffer) ||
        !number_syntax(text, length)) {
        return 0;
    }
    memcpy(buffer, text, length);
    buffer[length] = '\0';
    value = strtod(buffer, &end);
    if (end == NULL || *end != '\0' || !isfinite(value) ||
        fabs(value) > (double)FLT_MAX) {
        return 0;
    }
    *out = value;
    return 1;
}

static int parse_float_bits(const char *text, size_t length, uint32_t *bits)
{
    double value;
    if (!wn_token_number(text, length, &value)) {
        return 0;
    }
    {
        float narrow = (float)value;
        uint32_t raw;
        memcpy(&raw, &narrow, sizeof(raw));
        *bits = raw;
    }
    return 1;
}

/* -------------------------------------------------------------- lengths */

typedef struct {
    int allow_auto;
    int allow_percent;
    int allow_number;
    int allow_units;
} WnLengthRules;

/* Mirrors the frontend class_values length grammar per property. */
static int length_rules(uint16_t property, WnLengthRules *rules)
{
    rules->allow_auto = 0;
    rules->allow_percent = 0;
    rules->allow_number = 0;
    rules->allow_units = 1;
    if (property >= WN_BLOB_PROP_BORDER_TOP_WIDTH &&
        property <= WN_BLOB_PROP_BORDER_LEFT_WIDTH) {
        return 1;
    }
    if (property == WN_BLOB_PROP_BORDER_RADIUS) {
        return 1;
    }
    if (property >= WN_BLOB_PROP_MARGIN_TOP &&
        property <= WN_BLOB_PROP_MARGIN_LEFT) {
        rules->allow_auto = 1;
        rules->allow_percent = 1;
        return 1;
    }
    if (property >= WN_BLOB_PROP_PADDING_TOP &&
        property <= WN_BLOB_PROP_PADDING_LEFT) {
        rules->allow_percent = 1;
        return 1;
    }
    if (property == WN_BLOB_PROP_WIDTH || property == WN_BLOB_PROP_HEIGHT) {
        rules->allow_auto = 1;
        rules->allow_percent = 1;
        return 1;
    }
    if (property >= WN_BLOB_PROP_GAP && property <= WN_BLOB_PROP_COLUMN_GAP) {
        rules->allow_percent = 1;
        return 1;
    }
    if (property == WN_BLOB_PROP_LINE_HEIGHT) {
        rules->allow_percent = 1;
        rules->allow_number = 1;
        return 1;
    }
    if (property == WN_BLOB_PROP_FLEX_BASIS) {
        rules->allow_auto = 1;
        rules->allow_units = 1;
        rules->allow_percent = 0;
        return 1;
    }
    if (property == WN_BLOB_PROP_FONT_SIZE) {
        rules->allow_percent = 1;
        return 1;
    }
    if (property >= WN_BLOB_PROP_TOP && property <= WN_BLOB_PROP_LEFT) {
        rules->allow_auto = 1;
        rules->allow_percent = 1;
        rules->allow_units = 0;
        return 1;
    }
    if (property == WN_BLOB_PROP_GRID_AUTO_ROWS) {
        rules->allow_auto = 1;
        rules->allow_units = 0;
        return 1;
    }
    return 0;
}

/* Numeric part + unit suffix; bare numbers are px (like parse_rel_length). */
static int parse_length_span(const char *text, size_t length,
                             const WnLengthRules *rules, uint16_t *flags,
                             uint32_t *bits)
{
    double value;
    size_t number_length = length;
    uint16_t unit = WN_BLOB_DECL_UNIT_PX;
    if (length == 0u) {
        return 0;
    }
    if (rules->allow_auto && wn_token_span_ieq(text, length, "auto")) {
        *flags = WN_BLOB_DECL_AUTO;
        *bits = 0;
        return 1;
    }
    if (rules->allow_number && wn_token_number(text, length, &value)) {
        *flags = WN_BLOB_DECL_UNIT_NUMBER;
        *bits = 0;
        {
            float narrow = (float)value;
            memcpy(bits, &narrow, sizeof(narrow));
        }
        return 1;
    }
    if (rules->allow_percent && text[length - 1u] == '%') {
        if (!parse_float_bits(text, length - 1u, bits)) {
            return 0;
        }
        *flags = WN_BLOB_DECL_UNIT_PCT;
        return 1;
    }
    if (length >= 2u && wn_token_span_ieq(text + length - 2u, 2u, "px")) {
        number_length = length - 2u;
    } else if (rules->allow_units && length >= 3u &&
               wn_token_span_ieq(text + length - 3u, 3u, "rem")) {
        number_length = length - 3u;
        unit = WN_BLOB_DECL_UNIT_REM;
    } else if (rules->allow_units && length >= 2u &&
               wn_token_span_ieq(text + length - 2u, 2u, "em")) {
        number_length = length - 2u;
        unit = WN_BLOB_DECL_UNIT_EM;
    } else if (rules->allow_units && length >= 2u &&
               wn_token_span_ieq(text + length - 2u, 2u, "vh")) {
        number_length = length - 2u;
        unit = WN_BLOB_DECL_UNIT_VH;
    } else if (rules->allow_units && length >= 2u &&
               wn_token_span_ieq(text + length - 2u, 2u, "vw")) {
        number_length = length - 2u;
        unit = WN_BLOB_DECL_UNIT_VW;
    }
    if (!parse_float_bits(text, number_length, bits)) {
        return 0;
    }
    *flags = unit;
    return 1;
}

/* -------------------------------------------------------------- keywords */

static int enum_code(uint16_t property, const char *text, size_t length,
                     uint32_t *out)
{
    uint32_t code = 0u;
    int known = 1;
    if (property == WN_BLOB_PROP_DISPLAY) {
        if (wn_token_span_ieq(text, length, "block")) code = 0u;
        else if (wn_token_span_ieq(text, length, "flex")) code = 1u;
        else if (wn_token_span_ieq(text, length, "grid")) code = 2u;
        else if (wn_token_span_ieq(text, length, "none")) code = 3u;
        else if (wn_token_span_ieq(text, length, "inline")) code = 4u;
        else known = 0;
    } else if (property == WN_BLOB_PROP_FLEX_DIRECTION) {
        if (wn_token_span_ieq(text, length, "row")) code = 0u;
        else if (wn_token_span_ieq(text, length, "column")) code = 1u;
        else known = 0;
    } else if (property == WN_BLOB_PROP_JUSTIFY_CONTENT) {
        if (wn_token_span_ieq(text, length, "flex-start") ||
            wn_token_span_ieq(text, length, "start") ||
            wn_token_span_ieq(text, length, "normal")) code = 0u;
        else if (wn_token_span_ieq(text, length, "center")) code = 1u;
        else if (wn_token_span_ieq(text, length, "flex-end") ||
                 wn_token_span_ieq(text, length, "end")) code = 2u;
        else if (wn_token_span_ieq(text, length, "space-between")) code = 3u;
        else known = 0;
    } else if (property == WN_BLOB_PROP_ALIGN_ITEMS) {
        if (wn_token_span_ieq(text, length, "flex-start") ||
            wn_token_span_ieq(text, length, "start") ||
            wn_token_span_ieq(text, length, "normal")) code = 0u;
        else if (wn_token_span_ieq(text, length, "center")) code = 1u;
        else if (wn_token_span_ieq(text, length, "flex-end") ||
                 wn_token_span_ieq(text, length, "end")) code = 2u;
        else if (wn_token_span_ieq(text, length, "stretch")) code = 3u;
        else known = 0;
    } else if (property == WN_BLOB_PROP_FLEX_WRAP) {
        if (wn_token_span_ieq(text, length, "nowrap")) code = 0u;
        else if (wn_token_span_ieq(text, length, "wrap") ||
                 wn_token_span_ieq(text, length, "wrap-reverse")) code = 1u;
        else known = 0;
    } else if (property == WN_BLOB_PROP_OVERFLOW) {
        if (wn_token_span_ieq(text, length, "visible")) code = 0u;
        else if (wn_token_span_ieq(text, length, "hidden")) code = 1u;
        else if (wn_token_span_ieq(text, length, "scroll")) code = 2u;
        else if (wn_token_span_ieq(text, length, "auto")) code = 3u;
        else known = 0;
    } else if (property == WN_BLOB_PROP_TEXT_OVERFLOW) {
        if (wn_token_span_ieq(text, length, "clip")) code = 0u;
        else if (wn_token_span_ieq(text, length, "ellipsis")) code = 1u;
        else known = 0;
    } else if (property == WN_BLOB_PROP_OBJECT_FIT) {
        if (wn_token_span_ieq(text, length, "fill")) code = 0u;
        else if (wn_token_span_ieq(text, length, "cover")) code = 1u;
        else if (wn_token_span_ieq(text, length, "contain")) code = 2u;
        else known = 0;
    } else if (property == WN_BLOB_PROP_TEXT_ALIGN) {
        if (wn_token_span_ieq(text, length, "left")) code = 0u;
        else if (wn_token_span_ieq(text, length, "center")) code = 1u;
        else if (wn_token_span_ieq(text, length, "right")) code = 2u;
        else known = 0;
    } else if (property == WN_BLOB_PROP_BOX_SIZING) {
        if (wn_token_span_ieq(text, length, "content-box")) code = 0u;
        else if (wn_token_span_ieq(text, length, "border-box")) code = 1u;
        else known = 0;
    } else if (property >= WN_BLOB_PROP_BORDER_TOP_STYLE &&
               property <= WN_BLOB_PROP_BORDER_LEFT_STYLE) {
        /* The subset only paints solid; anything else means none. */
        code = wn_token_span_ieq(text, length, "solid") ? 1u : 0u;
    } else {
        known = 0;
    }
    if (!known) {
        return 0;
    }
    *out = code;
    return 1;
}

static int set_keyword(uint16_t property, const char *text, size_t length,
                       uint16_t *flags, uint32_t *value)
{
    uint32_t code;
    if (!enum_code(property, text, length, &code)) {
        return 0;
    }
    *flags = 0u;
    *value = code;
    return 1;
}

/* --------------------------------------------------------------- parsing */

static int parse_font_weight(const char *text, size_t length, uint32_t *out)
{
    double value;
    if (wn_token_span_ieq(text, length, "normal")) {
        *out = 400u;
        return 1;
    }
    if (wn_token_span_ieq(text, length, "bold")) {
        *out = 700u;
        return 1;
    }
    /* Integer only, like the frontend: no fraction and no unit. */
    if (length == 0u || length >= 32u) {
        return 0;
    }
    {
        char buffer[32];
        size_t i;
        memcpy(buffer, text, length);
        buffer[length] = '\0';
        for (i = 0; i < length; ++i) {
            if ((i == 0u && (buffer[i] == '+' || buffer[i] == '-')) ||
                (buffer[i] >= '0' && buffer[i] <= '9')) {
                continue;
            }
            return 0;
        }
        value = strtod(buffer, NULL);
    }
    if (value < 100.0 || value > 900.0) {
        return 0;
    }
    *out = (uint32_t)(int)value;
    return 1;
}

static int parse_z_index(const char *text, size_t length, uint16_t *flags,
                         uint32_t *out)
{
    double value;
    if (wn_token_span_ieq(text, length, "auto")) {
        *flags = WN_BLOB_DECL_AUTO;
        *out = 0u;
        return 1;
    }
    if (length == 0u || length >= 32u) {
        return 0;
    }
    {
        char buffer[32];
        char *end = NULL;
        size_t i;
        memcpy(buffer, text, length);
        buffer[length] = '\0';
        for (i = 0; i < length; ++i) {
            if ((i == 0u && (buffer[i] == '+' || buffer[i] == '-')) ||
                (buffer[i] >= '0' && buffer[i] <= '9')) {
                continue;
            }
            return 0;
        }
        value = strtod(buffer, &end);
        if (end == NULL || *end != '\0' || value < -2147483648.0 ||
            value > 2147483647.0 || value == -2147483648.0) {
            return 0;
        }
    }
    *flags = 0u;
    *out = (uint32_t)(int32_t)value;
    return 1;
}

static int family_valid(const char *text, size_t length)
{
    size_t i;
    if (length == 0u || length > 95u) {
        return 0;
    }
    for (i = 0; i < length; ++i) {
        unsigned char c = (unsigned char)text[i];
        if (c < 0x20u || c == 0x7Fu) {
            return 0;
        }
    }
    return 1;
}

static int prop_is_color(uint16_t property)
{
    return property == WN_BLOB_PROP_BACKGROUND ||
           property == WN_BLOB_PROP_COLOR ||
           (property >= WN_BLOB_PROP_BORDER_TOP_COLOR &&
            property <= WN_BLOB_PROP_BORDER_LEFT_COLOR) ||
           property == WN_BLOB_PROP_SHADOW_COLOR;
}

static int prop_allows_current_color(uint16_t property)
{
    return (property >= WN_BLOB_PROP_BORDER_TOP_COLOR &&
            property <= WN_BLOB_PROP_BORDER_LEFT_COLOR) ||
           property == WN_BLOB_PROP_SHADOW_COLOR;
}

static int prop_is_number(uint16_t property)
{
    return property == WN_BLOB_PROP_OPACITY ||
           property == WN_BLOB_PROP_FLEX_GROW ||
           property == WN_BLOB_PROP_FLEX_SHRINK;
}

static int prop_is_enum(uint16_t property)
{
    return property == WN_BLOB_PROP_DISPLAY ||
           property == WN_BLOB_PROP_FLEX_DIRECTION ||
           property == WN_BLOB_PROP_JUSTIFY_CONTENT ||
           property == WN_BLOB_PROP_ALIGN_ITEMS ||
           property == WN_BLOB_PROP_FLEX_WRAP ||
           property == WN_BLOB_PROP_OVERFLOW ||
           property == WN_BLOB_PROP_TEXT_OVERFLOW ||
           property == WN_BLOB_PROP_OBJECT_FIT ||
           property == WN_BLOB_PROP_TEXT_ALIGN ||
           property == WN_BLOB_PROP_BOX_SIZING ||
           (property >= WN_BLOB_PROP_BORDER_TOP_STYLE &&
            property <= WN_BLOB_PROP_BORDER_LEFT_STYLE);
}

/* Parses one value against the contract of one declaration. Only the unit and
 * value/flags lanes change; property, token id and !important are preserved
 * by the caller. */
int wn_token_parse_value(const WnBlobRuleDecl *decl, const char *value,
                            WnBlobRuleDecl *out, char **out_text)
{
    uint16_t property = decl->property;
    uint16_t flags = 0u;
    uint32_t value_a = 0u;
    uint32_t value_b = 0u;
    const char *text = value;
    size_t length = strlen(value);
    WnLengthRules rules;

    *out_text = NULL;
    span_trim(&text, &length);
    if (length == 0u) {
        return WN_TOKEN_VALUE_INVALID;
    }
    if (prop_is_color(property)) {
        uint32_t argb;
        int current;
        if (!wn_token_parse_color(text, length, &argb, &current)) {
            return WN_TOKEN_VALUE_INVALID;
        }
        if (current && !prop_allows_current_color(property)) {
            return WN_TOKEN_VALUE_INVALID;
        }
        if (current) {
            flags = WN_BLOB_DECL_CURRENT_COLOR;
        } else if (property == WN_BLOB_PROP_COLOR && argb == 0u) {
            value_a = 0xFF000000u; /* same default the compile cascade uses */
        } else {
            value_a = argb;
        }
    } else if (prop_is_enum(property)) {
        if (!set_keyword(property, text, length, &flags, &value_a)) {
            return WN_TOKEN_VALUE_INVALID;
        }
    } else if (prop_is_number(property)) {
        double number;
        if (!wn_token_number(text, length, &number)) {
            return WN_TOKEN_VALUE_INVALID;
        }
        if (property == WN_BLOB_PROP_OPACITY) {
            if (number < 0.0 || number > 1.0) {
                return WN_TOKEN_VALUE_INVALID;
            }
        } else if (number < 0.0) {
            return WN_TOKEN_VALUE_INVALID;
        }
        flags = WN_BLOB_DECL_UNIT_NUMBER;
        {
            float narrow = (float)number;
            memcpy(&value_a, &narrow, sizeof(narrow));
        }
    } else if (property == WN_BLOB_PROP_FONT_WEIGHT) {
        if (!parse_font_weight(text, length, &value_a)) {
            return WN_TOKEN_VALUE_INVALID;
        }
    } else if (property == WN_BLOB_PROP_Z_INDEX) {
        if (!parse_z_index(text, length, &flags, &value_a)) {
            return WN_TOKEN_VALUE_INVALID;
        }
    } else if (property == WN_BLOB_PROP_FONT_FAMILY) {
        if (!family_valid(text, length)) {
            return WN_TOKEN_VALUE_INVALID;
        }
        {
            char *copy = (char *)malloc(length + 1u);
            if (copy == NULL) {
                return WN_TOKEN_VALUE_OOM;
            }
            memcpy(copy, text, length);
            copy[length] = '\0';
            *out_text = copy;
        }
    } else if (property == WN_BLOB_PROP_GRID_COLUMNS ||
               property == WN_BLOB_PROP_SHADOW_OFFSET ||
               property == WN_BLOB_PROP_SHADOW_SHAPE) {
        /* Composite records: the blob keeps values, not the shorthand text. */
        return WN_TOKEN_VALUE_UNSUPPORTED;
    } else if (length_rules(property, &rules)) {
        if (property == WN_BLOB_PROP_LINE_HEIGHT &&
            wn_token_span_ieq(text, length, "normal")) {
            flags = WN_BLOB_DECL_NORMAL;
            value_a = 0u;
        } else if (property >= WN_BLOB_PROP_BORDER_TOP_WIDTH &&
                   property <= WN_BLOB_PROP_BORDER_LEFT_WIDTH) {
            if (wn_token_span_ieq(text, length, "thin")) {
                flags = WN_BLOB_DECL_UNIT_PX;
                value_a = 0x3F800000u; /* 1.0f */
            } else if (wn_token_span_ieq(text, length, "medium")) {
                flags = WN_BLOB_DECL_UNIT_PX;
                value_a = 0x40400000u; /* 3.0f */
            } else if (wn_token_span_ieq(text, length, "thick")) {
                flags = WN_BLOB_DECL_UNIT_PX;
                value_a = 0x40A00000u; /* 5.0f */
            } else if (!parse_length_span(text, length, &rules, &flags,
                                          &value_a)) {
                return WN_TOKEN_VALUE_INVALID;
            }
        } else if (!parse_length_span(text, length, &rules, &flags,
                                      &value_a)) {
            return WN_TOKEN_VALUE_INVALID;
        }
        if (property == WN_BLOB_PROP_GRID_AUTO_ROWS) {
            float resolved;
            memcpy(&resolved, &value_a, sizeof(resolved));
            if ((flags & WN_BLOB_DECL_AUTO) == 0u && resolved < 0.0f) {
                return WN_TOKEN_VALUE_INVALID;
            }
        }
    } else {
        return WN_TOKEN_VALUE_UNSUPPORTED;
    }
    out->property = property;
    out->flags = (uint16_t)((decl->flags &
                             (WN_BLOB_DECL_IMPORTANT | WN_BLOB_DECL_TOKEN)) |
                            flags);
    out->value_a = value_a;
    out->value_b = value_b;
    out->token_id = decl->token_id;
    return WN_TOKEN_VALUE_OK;
}

