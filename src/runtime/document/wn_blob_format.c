/*
 * wn_blob_format.c - canonical description and identity of the on-disk format.
 *
 * The blob header carries a 16-byte `schema_id`. It is a hash of a canonical
 * description of the format (record sizes, record field layout, section ids and
 * order), never of the file being written: two documents compiled by the same
 * build share it, and any layout change moves it.
 *
 * The frontend owns the same description in src/frontend/src/emit/format.rs.
 * This file derives its copy from the C structs (sizeof/offsetof) so a C-side
 * layout change cannot silently keep the old id; the blob suite proves the two
 * derivations agree by loading a freshly emitted document.
 */
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "document/wn_blob.h"

_Static_assert(sizeof(WnBlobHeader) == 52, "WnBlobHeader must stay 52 bytes");
_Static_assert(offsetof(WnBlobHeader, schema_id) == 28, "schema_id offset");
_Static_assert(offsetof(WnBlobHeader, build_id) == 44, "build_id offset");
_Static_assert(sizeof(WnBlobSection) == 16, "WnBlobSection must stay 16 bytes");
_Static_assert(sizeof(WnBlobNode) == 404, "WnBlobNode must stay 404 bytes");
_Static_assert(offsetof(WnBlobNode, background) == 72, "background offset");
_Static_assert(offsetof(WnBlobNode, fill) == 372, "fill offset");
_Static_assert(offsetof(WnBlobNode, aspect_ratio) == 396, "aspect offset");
_Static_assert(sizeof(WnBlobBoxLength) == 16, "WnBlobBoxLength must stay 16 bytes");
_Static_assert(sizeof(WnBlobFill) == 24, "WnBlobFill must stay 24 bytes");
_Static_assert(sizeof(WnBlobStop) == 8, "WnBlobStop must stay 8 bytes");
_Static_assert(sizeof(WnBlobInput) == 20, "WnBlobInput must stay 20 bytes");
_Static_assert(sizeof(WnBlobStateRecord) == 8, "WnBlobStateRecord must stay 8 bytes");
_Static_assert(sizeof(WnBlobStateStyle) == 16, "WnBlobStateStyle must stay 16 bytes");
_Static_assert(sizeof(WnBlobTextExtras) == 8, "WnBlobTextExtras must stay 8 bytes");
_Static_assert(sizeof(WnBlobMediaRecord) == 16, "WnBlobMediaRecord must stay 16 bytes");
_Static_assert(sizeof(WnBlobClass) == 8, "WnBlobClass must stay 8 bytes");
_Static_assert(sizeof(WnBlobRule) == 12, "WnBlobRule must stay 12 bytes");
_Static_assert(sizeof(WnBlobRuleDecl) == 16, "WnBlobRuleDecl must stay 16 bytes");
_Static_assert(sizeof(WnBlobRulesHeader) == 16, "WnBlobRulesHeader must stay 16 bytes");
_Static_assert(sizeof(WnBlobToken) == 8, "WnBlobToken must stay 8 bytes");

/* FNV-1a 64, two lanes. An identity tag, not a security primitive; the 128 bits
 * make an accidental collision irrelevant for a format check. */
#define SCHEMA_BASIS_0 UINT64_C(0xcbf29ce484222325)
#define SCHEMA_BASIS_1 UINT64_C(0x84222325cbf29ce4)
#define SCHEMA_PRIME   UINT64_C(0x00000100000001b3)

typedef struct {
    uint64_t lane[2];
} SchemaHash;

typedef struct {
    const char *name;
    size_t offset;
    size_t size;
} BlobField;

#define BLOB_FIELD(type, member) \
    { #member, offsetof(type, member), sizeof(((type *)0)->member) }

static void schema_bytes(SchemaHash *hash, const void *data, size_t size)
{
    const unsigned char *bytes = (const unsigned char *)data;
    int lane;
    size_t i;
    for (lane = 0; lane < 2; ++lane) {
        uint64_t value = hash->lane[lane];
        for (i = 0; i < size; ++i) {
            value ^= (uint64_t)bytes[i];
            value *= SCHEMA_PRIME;
        }
        hash->lane[lane] = value;
    }
}

static void schema_line(SchemaHash *hash, const char *format, ...)
{
    char buffer[256];
    va_list args;
    int length;
    va_start(args, format);
    length = vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    if (length > 0) {
        size_t used = (size_t)length < sizeof(buffer) ? (size_t)length : sizeof(buffer) - 1u;
        schema_bytes(hash, buffer, used);
    }
}

static void schema_record(SchemaHash *hash, const char *record, size_t size,
                          const BlobField *fields, size_t count)
{
    size_t i;
    schema_line(hash, "record=%s:%u\n", record, (unsigned)size);
    for (i = 0; i < count; ++i) {
        schema_line(hash, "field=%s:%s:%u:%u\n", record, fields[i].name,
                    (unsigned)fields[i].offset, (unsigned)fields[i].size);
    }
}

#define SCHEMA_RECORD(hash, name, type, fields) \
    schema_record((hash), (name), sizeof(type), (fields), \
                  sizeof(fields) / sizeof((fields)[0]))

static const BlobField HEADER_FIELDS[] = {
    BLOB_FIELD(WnBlobHeader, magic),
    BLOB_FIELD(WnBlobHeader, version),
    BLOB_FIELD(WnBlobHeader, section_count),
    BLOB_FIELD(WnBlobHeader, file_size),
    BLOB_FIELD(WnBlobHeader, node_count),
    BLOB_FIELD(WnBlobHeader, viewport_width),
    BLOB_FIELD(WnBlobHeader, viewport_height),
    BLOB_FIELD(WnBlobHeader, schema_id),
    BLOB_FIELD(WnBlobHeader, build_id),
    BLOB_FIELD(WnBlobHeader, reserved),
};

static const BlobField SECTION_FIELDS[] = {
    BLOB_FIELD(WnBlobSection, id),
    BLOB_FIELD(WnBlobSection, offset),
    BLOB_FIELD(WnBlobSection, size),
    BLOB_FIELD(WnBlobSection, reserved),
};

static const BlobField NODE_FIELDS[] = {
    BLOB_FIELD(WnBlobNode, parent),
    BLOB_FIELD(WnBlobNode, kind),
    BLOB_FIELD(WnBlobNode, direction),
    BLOB_FIELD(WnBlobNode, justify),
    BLOB_FIELD(WnBlobNode, align),
    BLOB_FIELD(WnBlobNode, wrap),
    BLOB_FIELD(WnBlobNode, width),
    BLOB_FIELD(WnBlobNode, height),
    BLOB_FIELD(WnBlobNode, width_pct),
    BLOB_FIELD(WnBlobNode, height_pct),
    BLOB_FIELD(WnBlobNode, margin),
    BLOB_FIELD(WnBlobNode, padding),
    BLOB_FIELD(WnBlobNode, background),
    BLOB_FIELD(WnBlobNode, text),
    BLOB_FIELD(WnBlobNode, hover_bg),
    BLOB_FIELD(WnBlobNode, press_bg),
    BLOB_FIELD(WnBlobNode, selected_bg),
    BLOB_FIELD(WnBlobNode, action),
    BLOB_FIELD(WnBlobNode, gap),
    BLOB_FIELD(WnBlobNode, font_size),
    BLOB_FIELD(WnBlobNode, text_color),
    BLOB_FIELD(WnBlobNode, grid_mode),
    BLOB_FIELD(WnBlobNode, grid_column_px),
    BLOB_FIELD(WnBlobNode, grid_auto_rows),
    BLOB_FIELD(WnBlobNode, row_gap),
    BLOB_FIELD(WnBlobNode, column_gap),
    BLOB_FIELD(WnBlobNode, overflow),
    BLOB_FIELD(WnBlobNode, image_width),
    BLOB_FIELD(WnBlobNode, image_height),
    BLOB_FIELD(WnBlobNode, image_src),
    BLOB_FIELD(WnBlobNode, image_alt),
    BLOB_FIELD(WnBlobNode, object_fit),
    BLOB_FIELD(WnBlobNode, border_width),
    BLOB_FIELD(WnBlobNode, border_color),
    BLOB_FIELD(WnBlobNode, border_radius),
    BLOB_FIELD(WnBlobNode, shadow_x),
    BLOB_FIELD(WnBlobNode, shadow_y),
    BLOB_FIELD(WnBlobNode, shadow_blur),
    BLOB_FIELD(WnBlobNode, shadow_spread),
    BLOB_FIELD(WnBlobNode, shadow_color),
    BLOB_FIELD(WnBlobNode, text_align),
    BLOB_FIELD(WnBlobNode, line_height),
    BLOB_FIELD(WnBlobNode, margin_auto),
    BLOB_FIELD(WnBlobNode, box_sizing),
    BLOB_FIELD(WnBlobNode, flex_grow),
    BLOB_FIELD(WnBlobNode, flex_shrink),
    BLOB_FIELD(WnBlobNode, flex_basis),
    BLOB_FIELD(WnBlobNode, font_family),
    BLOB_FIELD(WnBlobNode, font_weight),
    BLOB_FIELD(WnBlobNode, opacity),
    BLOB_FIELD(WnBlobNode, position),
    BLOB_FIELD(WnBlobNode, inset),
    BLOB_FIELD(WnBlobNode, inset_mask),
    BLOB_FIELD(WnBlobNode, z_index),
    BLOB_FIELD(WnBlobNode, class_mask),
    BLOB_FIELD(WnBlobNode, min_width),
    BLOB_FIELD(WnBlobNode, max_width),
    BLOB_FIELD(WnBlobNode, min_height),
    BLOB_FIELD(WnBlobNode, max_height),
    BLOB_FIELD(WnBlobNode, fill),
    BLOB_FIELD(WnBlobNode, aspect_ratio),
    BLOB_FIELD(WnBlobNode, aspect_flags),
    BLOB_FIELD(WnBlobNode, calc_flags),
    BLOB_FIELD(WnBlobNode, aspect_reserved),
};

static const BlobField BOX_FIELDS[] = {
    BLOB_FIELD(WnBlobBoxLength, value),
    BLOB_FIELD(WnBlobBoxLength, pct),
    BLOB_FIELD(WnBlobBoxLength, rel_value),
    BLOB_FIELD(WnBlobBoxLength, rel_unit),
    BLOB_FIELD(WnBlobBoxLength, flags),
    BLOB_FIELD(WnBlobBoxLength, reserved),
};

static const BlobField FILL_FIELDS[] = {
    BLOB_FIELD(WnBlobFill, kind),
    BLOB_FIELD(WnBlobFill, stop_count),
    BLOB_FIELD(WnBlobFill, flags),
    BLOB_FIELD(WnBlobFill, reserved),
    BLOB_FIELD(WnBlobFill, p0),
    BLOB_FIELD(WnBlobFill, p1),
    BLOB_FIELD(WnBlobFill, p2),
    BLOB_FIELD(WnBlobFill, p3),
    BLOB_FIELD(WnBlobFill, stop_offset),
};

static const BlobField STOP_FIELDS[] = {
    BLOB_FIELD(WnBlobStop, pos),
    BLOB_FIELD(WnBlobStop, argb),
};

static const BlobField INPUT_FIELDS[] = {
    BLOB_FIELD(WnBlobInput, node),
    BLOB_FIELD(WnBlobInput, value),
    BLOB_FIELD(WnBlobInput, placeholder),
    BLOB_FIELD(WnBlobInput, max_length),
    BLOB_FIELD(WnBlobInput, password),
};

static const BlobField STATE_RECORD_FIELDS[] = {
    BLOB_FIELD(WnBlobStateRecord, node),
    BLOB_FIELD(WnBlobStateRecord, state_count),
    BLOB_FIELD(WnBlobStateRecord, initial_state),
    BLOB_FIELD(WnBlobStateRecord, reserved),
};

static const BlobField STATE_STYLE_FIELDS[] = {
    BLOB_FIELD(WnBlobStateStyle, state),
    BLOB_FIELD(WnBlobStateStyle, present),
    BLOB_FIELD(WnBlobStateStyle, reserved),
    BLOB_FIELD(WnBlobStateStyle, background),
    BLOB_FIELD(WnBlobStateStyle, text),
    BLOB_FIELD(WnBlobStateStyle, border_color),
};

static const BlobField TEXT_EXTRAS_FIELDS[] = {
    BLOB_FIELD(WnBlobTextExtras, node),
    BLOB_FIELD(WnBlobTextExtras, flags),
    BLOB_FIELD(WnBlobTextExtras, reserved),
};

static const BlobField MEDIA_FIELDS[] = {
    BLOB_FIELD(WnBlobMediaRecord, node),
    BLOB_FIELD(WnBlobMediaRecord, src),
    BLOB_FIELD(WnBlobMediaRecord, poster),
    BLOB_FIELD(WnBlobMediaRecord, flags),
    BLOB_FIELD(WnBlobMediaRecord, preload),
    BLOB_FIELD(WnBlobMediaRecord, reserved),
};

static const BlobField CLASS_FIELDS[] = {
    BLOB_FIELD(WnBlobClass, name),
    BLOB_FIELD(WnBlobClass, class_id),
};

static const BlobField RULE_FIELDS[] = {
    BLOB_FIELD(WnBlobRule, class_id),
    BLOB_FIELD(WnBlobRule, decl_offset),
    BLOB_FIELD(WnBlobRule, decl_count),
    BLOB_FIELD(WnBlobRule, specificity),
};

static const BlobField RULE_DECL_FIELDS[] = {
    BLOB_FIELD(WnBlobRuleDecl, property),
    BLOB_FIELD(WnBlobRuleDecl, flags),
    BLOB_FIELD(WnBlobRuleDecl, value_a),
    BLOB_FIELD(WnBlobRuleDecl, value_b),
    BLOB_FIELD(WnBlobRuleDecl, token_id),
};

static const BlobField RULES_HEADER_FIELDS[] = {
    BLOB_FIELD(WnBlobRulesHeader, rule_count),
    BLOB_FIELD(WnBlobRulesHeader, decl_count),
    BLOB_FIELD(WnBlobRulesHeader, reserved),
};

static const BlobField TOKEN_FIELDS[] = {
    BLOB_FIELD(WnBlobToken, name),
    BLOB_FIELD(WnBlobToken, value),
};

typedef enum {
    SECTION_LAYOUT_VARIABLE,
    SECTION_LAYOUT_NODE,
    SECTION_LAYOUT_NAMES,
    SECTION_LAYOUT_INPUTS,
    SECTION_LAYOUT_STATES,
    SECTION_LAYOUT_TEXT_EXTRAS,
    SECTION_LAYOUT_MEDIA,
    SECTION_LAYOUT_CLASSES,
    SECTION_LAYOUT_RULES,
    SECTION_LAYOUT_TOKENS,
    SECTION_LAYOUT_STOPS
} SectionLayout;

typedef struct {
    uint32_t id;
    const char *name;
    SectionLayout layout;
} BlobSectionSpec;

/* Writer order. The frontend sorts its payloads by the same table. */
static const BlobSectionSpec SECTIONS[] = {
    { WN_BLOB_SECTION_NODES, "nodes", SECTION_LAYOUT_NODE },
    { WN_BLOB_SECTION_NAMES, "names", SECTION_LAYOUT_NAMES },
    { WN_BLOB_SECTION_STRINGS, "strings", SECTION_LAYOUT_VARIABLE },
    { WN_BLOB_SECTION_INPUTS, "inputs", SECTION_LAYOUT_INPUTS },
    { WN_BLOB_SECTION_STATES, "states", SECTION_LAYOUT_STATES },
    { WN_BLOB_SECTION_TEXT_EXTRAS, "text_extras", SECTION_LAYOUT_TEXT_EXTRAS },
    { WN_BLOB_SECTION_MEDIA, "media", SECTION_LAYOUT_MEDIA },
    { WN_BLOB_SECTION_STOPS, "stops", SECTION_LAYOUT_STOPS },
    { WN_BLOB_SECTION_CLASSES, "classes", SECTION_LAYOUT_CLASSES },
    { WN_BLOB_SECTION_RULES, "rules", SECTION_LAYOUT_RULES },
    { WN_BLOB_SECTION_TOKENS, "tokens", SECTION_LAYOUT_TOKENS },
};

static void schema_sections(SchemaHash *hash)
{
    size_t i;
    for (i = 0; i < sizeof(SECTIONS) / sizeof(SECTIONS[0]); ++i) {
        const BlobSectionSpec *section = &SECTIONS[i];
        switch (section->layout) {
        case SECTION_LAYOUT_VARIABLE:
            schema_line(hash, "section=%u:%s:variable\n", (unsigned)section->id,
                        section->name);
            break;
        case SECTION_LAYOUT_NODE:
            schema_line(hash, "section=%u:%s:%u\n", (unsigned)section->id,
                        section->name, (unsigned)sizeof(WnBlobNode));
            break;
        case SECTION_LAYOUT_NAMES:
            schema_line(hash, "section=%u:%s:%u\n", (unsigned)section->id,
                        section->name, (unsigned)sizeof(uint32_t));
            break;
        case SECTION_LAYOUT_INPUTS:
            schema_line(hash, "section=%u:%s:%u\n", (unsigned)section->id,
                        section->name, (unsigned)sizeof(WnBlobInput));
            break;
        case SECTION_LAYOUT_STATES:
            schema_line(hash, "section=%u:%s:%u+%u\n", (unsigned)section->id,
                        section->name, (unsigned)sizeof(WnBlobStateRecord),
                        (unsigned)sizeof(WnBlobStateStyle));
            break;
        case SECTION_LAYOUT_TEXT_EXTRAS:
            schema_line(hash, "section=%u:%s:%u\n", (unsigned)section->id,
                        section->name, (unsigned)sizeof(WnBlobTextExtras));
            break;
        case SECTION_LAYOUT_MEDIA:
            schema_line(hash, "section=%u:%s:%u\n", (unsigned)section->id,
                        section->name, (unsigned)sizeof(WnBlobMediaRecord));
            break;
        case SECTION_LAYOUT_CLASSES:
            schema_line(hash, "section=%u:%s:%u\n", (unsigned)section->id,
                        section->name, (unsigned)sizeof(WnBlobClass));
            break;
        case SECTION_LAYOUT_RULES:
            schema_line(hash, "section=%u:%s:%u+%u+%u\n", (unsigned)section->id,
                        section->name, (unsigned)sizeof(WnBlobRulesHeader),
                        (unsigned)sizeof(WnBlobRule),
                        (unsigned)sizeof(WnBlobRuleDecl));
            break;
        case SECTION_LAYOUT_TOKENS:
            schema_line(hash, "section=%u:%s:%u\n", (unsigned)section->id,
                        section->name, (unsigned)sizeof(WnBlobToken));
            break;
        case SECTION_LAYOUT_STOPS:
            schema_line(hash, "section=%u:%s:%u\n", (unsigned)section->id,
                        section->name, (unsigned)sizeof(WnBlobStop));
            break;
        default:
            break;
        }
    }
}

void wn_blob_schema_id(uint8_t out[WN_BLOB_SCHEMA_ID_SIZE])
{
    SchemaHash hash;
    int lane;
    hash.lane[0] = SCHEMA_BASIS_0;
    hash.lane[1] = SCHEMA_BASIS_1;
    schema_line(&hash, "wnui-format=%u\n", (unsigned)WN_BLOB_VERSION);
    SCHEMA_RECORD(&hash, "header", WnBlobHeader, HEADER_FIELDS);
    SCHEMA_RECORD(&hash, "section_entry", WnBlobSection, SECTION_FIELDS);
    SCHEMA_RECORD(&hash, "node", WnBlobNode, NODE_FIELDS);
    SCHEMA_RECORD(&hash, "box", WnBlobBoxLength, BOX_FIELDS);
    SCHEMA_RECORD(&hash, "fill", WnBlobFill, FILL_FIELDS);
    SCHEMA_RECORD(&hash, "stop", WnBlobStop, STOP_FIELDS);
    SCHEMA_RECORD(&hash, "input", WnBlobInput, INPUT_FIELDS);
    SCHEMA_RECORD(&hash, "state_record", WnBlobStateRecord, STATE_RECORD_FIELDS);
    SCHEMA_RECORD(&hash, "state_style", WnBlobStateStyle, STATE_STYLE_FIELDS);
    SCHEMA_RECORD(&hash, "text_extras", WnBlobTextExtras, TEXT_EXTRAS_FIELDS);
    SCHEMA_RECORD(&hash, "media", WnBlobMediaRecord, MEDIA_FIELDS);
    SCHEMA_RECORD(&hash, "class", WnBlobClass, CLASS_FIELDS);
    SCHEMA_RECORD(&hash, "rule", WnBlobRule, RULE_FIELDS);
    SCHEMA_RECORD(&hash, "rule_decl", WnBlobRuleDecl, RULE_DECL_FIELDS);
    SCHEMA_RECORD(&hash, "rules_header", WnBlobRulesHeader, RULES_HEADER_FIELDS);
    SCHEMA_RECORD(&hash, "token", WnBlobToken, TOKEN_FIELDS);
    schema_sections(&hash);
    for (lane = 0; lane < 2; ++lane) {
        uint64_t value = hash.lane[lane];
        int byte;
        for (byte = 0; byte < 8; ++byte) {
            out[lane * 8 + byte] = (uint8_t)(value >> (byte * 8));
        }
    }
}

void wn_blob_schema_id_hex(const uint8_t id[WN_BLOB_SCHEMA_ID_SIZE], char out[33])
{
    static const char digits[] = "0123456789abcdef";
    int i;
    for (i = 0; i < (int)WN_BLOB_SCHEMA_ID_SIZE; ++i) {
        out[i * 2] = digits[id[i] >> 4];
        out[i * 2 + 1] = digits[id[i] & 0x0Fu];
    }
    out[32] = '\0';
}

void wn_blob_header_identity(WnBlobHeader *header)
{
    if (header == NULL) {
        return;
    }
    header->magic = WN_BLOB_MAGIC;
    header->version = WN_BLOB_VERSION;
    wn_blob_schema_id(header->schema_id);
    header->build_id = 0u;
    header->reserved = 0u;
}
