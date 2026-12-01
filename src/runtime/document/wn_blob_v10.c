/*
 * wn_blob_v10.c - gradients, aspect-ratio and token references (format only).
 *
 * The v10 reader validates the new fields before a document exists: a corrupt
 * gradient kind, an out-of-range stop, a non-finite parameter or an undeclared
 * aspect ratio with a value rejects the whole load. Nothing here paints or lays
 * out: the behaviour waves consume the fields.
 */
#include <math.h>
#include <string.h>

#include "document/wn_blob_section.h"
#include "document/wn_blob_v10.h"
#include "document/wn_document_internal.h"
#include "wn_internal.h"

_Static_assert(sizeof(WnBlobFill) == 24, "WnBlobFill must stay 24 bytes");
_Static_assert(sizeof(WnBlobStop) == 8, "WnBlobStop must stay 8 bytes");

const WnBlobSection *wn_blob_find_section(const WnBlobSection *sections,
                                          uint32_t count, uint32_t id,
                                          uint32_t file_size,
                                          uint32_t *out_size)
{
    uint32_t i;
    for (i = 0; i < count; ++i) {
        const WnBlobSection *section = &sections[i];
        if (section->id != id) {
            continue;
        }
        if (section->offset > file_size || section->size > file_size - section->offset) {
            return NULL;
        }
        *out_size = section->size;
        return section;
    }
    return NULL;
}

static int stop_valid(const WnBlobStop *stop, uint32_t index,
                      const char *origin)
{
    if (!isfinite(stop->pos) || stop->pos < 0.0f || stop->pos > 1.0f) {
        return wn_blob_fail(WN_BLOB_ERROR_STOPS, origin,
                            "stop %u has position %.4f (expected 0..1)", index,
                            (double)stop->pos);
    }
    return 1;
}

/* Positions must not decrease inside one gradient's range. The STOPS table is
 * a concatenation of per-node ranges in node order, so each gradient restarts
 * at its own first position: the ordering rule is per range, not across the
 * whole section. */
static int stops_ordered(const WnBlobStop *records, const WnBlobFill *fill,
                         uint32_t node, const char *origin)
{
    uint32_t i;
    for (i = 1; i < fill->stop_count; ++i) {
        const WnBlobStop *previous = &records[fill->stop_offset + i - 1u];
        const WnBlobStop *current = &records[fill->stop_offset + i];
        if (current->pos < previous->pos) {
            return wn_blob_fail(WN_BLOB_ERROR_STOPS, origin,
                                "node %u stop %u (%.4f) is below the previous stop (%.4f)",
                                node, fill->stop_offset + i,
                                (double)current->pos, (double)previous->pos);
        }
    }
    return 1;
}

static int fill_valid(const WnBlobFill *fill, uint32_t node,
                      uint32_t stop_count, const WnBlobStop *records,
                      const char *origin)
{
    if ((fill->flags & (uint8_t)(0xFFu ^ WN_BLOB_FILL_FLAG_ALL)) != 0u ||
        fill->reserved != 0u) {
        return wn_blob_fail(WN_BLOB_ERROR_NODE_FILL, origin,
                            "node %u has fill flags 0x%x/reserved %u", node,
                            (unsigned)fill->flags, (unsigned)fill->reserved);
    }
    if (fill->kind > WN_BLOB_FILL_RADIAL) {
        return wn_blob_fail(WN_BLOB_ERROR_NODE_FILL, origin,
                            "node %u has fill kind %u (expected 0..%u)", node,
                            (unsigned)fill->kind, (unsigned)WN_BLOB_FILL_RADIAL);
    }
    if (!isfinite(fill->p0) || !isfinite(fill->p1) || !isfinite(fill->p2) ||
        !isfinite(fill->p3)) {
        return wn_blob_fail(WN_BLOB_ERROR_NODE_FILL, origin,
                            "node %u has a non-finite fill parameter", node);
    }
    if (fill->kind == WN_BLOB_FILL_SOLID) {
        if (fill->stop_count != 0u || fill->stop_offset != 0u ||
            fill->p0 != 0.0f || fill->p1 != 0.0f || fill->p2 != 0.0f ||
            fill->p3 != 0.0f) {
            return wn_blob_fail(WN_BLOB_ERROR_NODE_FILL, origin,
                                "node %u is solid but carries gradient data", node);
        }
        return 1;
    }
    if (fill->stop_count < 2u || fill->stop_count > WN_BLOB_MAX_STOPS) {
        return wn_blob_fail(WN_BLOB_ERROR_NODE_FILL, origin,
                            "node %u has %u stops (expected 2..%u)", node,
                            (unsigned)fill->stop_count,
                            (unsigned)WN_BLOB_MAX_STOPS);
    }
    if (fill->stop_offset > stop_count ||
        fill->stop_count > stop_count - fill->stop_offset) {
        return wn_blob_fail(WN_BLOB_ERROR_NODE_FILL, origin,
                            "node %u stop range %u+%u is outside the %u stops",
                            node, fill->stop_offset, (unsigned)fill->stop_count,
                            stop_count);
    }
    if (!stops_ordered(records, fill, node, origin)) {
        return 0;
    }
    if (fill->kind == WN_BLOB_FILL_LINEAR) {
        if (fill->p0 < 0.0f || fill->p0 > 360.0f || fill->p1 != 0.0f ||
            fill->p2 != 0.0f || fill->p3 != 0.0f) {
            return wn_blob_fail(WN_BLOB_ERROR_NODE_FILL, origin,
                                "node %u has linear-gradient parameters %.2f/"
                                "%.2f/%.2f/%.2f", node, (double)fill->p0,
                                (double)fill->p1, (double)fill->p2,
                                (double)fill->p3);
        }
        return 1;
    }
    if (fill->p0 < 0.0f || fill->p0 > 1.0f || fill->p1 < 0.0f ||
        fill->p1 > 1.0f || fill->p2 < 0.0f || fill->p3 != 0.0f) {
        return wn_blob_fail(WN_BLOB_ERROR_NODE_FILL, origin,
                            "node %u has radial-gradient parameters %.2f/"
                            "%.2f/%.2f/%.2f", node, (double)fill->p0,
                            (double)fill->p1, (double)fill->p2,
                            (double)fill->p3);
    }
    return 1;
}

static int aspect_valid(const WnBlobNode *node_blob, uint32_t node,
                        const char *origin)
{
    int declared = (node_blob->aspect_flags & WN_BLOB_ASPECT_DECLARED) != 0u;
    if ((node_blob->aspect_flags &
         (uint8_t)(0xFFu ^ WN_BLOB_ASPECT_DECLARED)) != 0u ||
        (node_blob->calc_flags & (uint8_t)(0xFFu ^ WN_BLOB_CALC_FLAG_ALL)) != 0u ||
        node_blob->aspect_reserved[0] != 0u ||
        node_blob->aspect_reserved[1] != 0u) {
        return wn_blob_fail(WN_BLOB_ERROR_NODE_RATIO, origin,
                            "node %u has aspect flags 0x%x", node,
                            (unsigned)node_blob->aspect_flags);
    }
    if (!declared) {
        if (node_blob->aspect_ratio != 0.0f) {
            return wn_blob_fail(WN_BLOB_ERROR_NODE_RATIO, origin,
                                "node %u carries a ratio without the declared bit",
                                node);
        }
        return 1;
    }
    if (!isfinite(node_blob->aspect_ratio) || node_blob->aspect_ratio <= 0.0f) {
        return wn_blob_fail(WN_BLOB_ERROR_NODE_RATIO, origin,
                            "node %u has aspect-ratio %.4f (expected > 0)", node,
                            (double)node_blob->aspect_ratio);
    }
    return 1;
}

int wn_blob_v10_prepare(const unsigned char *data, const WnBlobHeader *header,
                        const WnBlobSection *sections, const WnBlobNode *nodes,
                        WnBlobStops *out, const char *origin)
{
    const WnBlobSection *section;
    const WnBlobStop *records = NULL;
    uint32_t size = 0;
    uint32_t count = 0;
    uint32_t i;

    memset(out, 0, sizeof(*out));
    section = wn_blob_find_section(sections, header->section_count, WN_BLOB_SECTION_STOPS,
                          header->file_size, &size);
    if (section == NULL) {
        /* Distinguish "absent" from "out of bounds": a table entry with id 11
         * that points past the file is corrupt, not an empty section. */
        for (i = 0; i < header->section_count; ++i) {
            if (sections[i].id == WN_BLOB_SECTION_STOPS) {
                return wn_blob_fail(WN_BLOB_ERROR_STOPS, origin,
                                    "STOPS section is outside the file");
            }
        }
    } else {
        if (size % (uint32_t)sizeof(WnBlobStop) != 0u) {
            return wn_blob_fail(WN_BLOB_ERROR_STOPS, origin,
                                "STOPS size %u is not a multiple of %u", size,
                                (unsigned)sizeof(WnBlobStop));
        }
        count = size / (uint32_t)sizeof(WnBlobStop);
        records = (const WnBlobStop *)(data + section->offset);
        for (i = 0; i < count; ++i) {
            if (!stop_valid(&records[i], i, origin)) {
                return 0;
            }
        }
    }
    for (i = 0; i < header->node_count; ++i) {
        if (!fill_valid(&nodes[i].fill, i, count, records, origin) ||
            !aspect_valid(&nodes[i], i, origin)) {
            return 0;
        }
    }
    out->records = records;
    out->stop_count = count;
    out->section_size = size;
    return 1;
}

void wn_blob_v10_node(const WnBlobNode *src, UiNode *dst)
{
    dst->fill.kind = src->fill.kind;
    dst->fill.stop_count = src->fill.stop_count;
    dst->fill.flags = src->fill.flags;
    dst->fill.reserved = 0u;
    dst->fill.p0 = src->fill.p0;
    dst->fill.p1 = src->fill.p1;
    dst->fill.p2 = src->fill.p2;
    dst->fill.p3 = src->fill.p3;
    dst->fill.stop_offset = src->fill.stop_offset;
    dst->aspect_ratio = src->aspect_ratio;
    dst->aspect_declared =
        (unsigned char)((src->aspect_flags & WN_BLOB_ASPECT_DECLARED) != 0u);
    dst->calc_flags = (unsigned char)(src->calc_flags & WN_BLOB_CALC_FLAG_ALL);
}

void wn_blob_v10_attach(struct wn_document *document, const WnBlobStops *stops)
{
    document->stops = stops->records;
    document->stop_count = stops->stop_count;
    document->stops_section_size = stops->section_size;
}
