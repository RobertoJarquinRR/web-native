//! Canonical description of the `.wnui` on-disk format (blob v11).
//!
//! The header carries a 16-byte `schema_id`: a hash of this description. The
//! writer reads the record sizes and the section order from this module, so a
//! layout change cannot leave the id behind. The runtime derives the same
//! description from its C structs (`document/wn_blob_format.c`) and rejects a
//! document whose id differs, naming both ids.
//!
//! The description is data, not the file being written: two builds of the same
//! tree produce the same id, and a record size, a field or a section id/order
//! change produces a different one. `build_id` is separate: it identifies the
//! compiler build, not the format.

/// `WNUI` magic.
pub const BLOB_MAGIC: u32 = 0x4955_4E57;

/// Public format contract number. It moves only when a format train lands; the
/// train's commits keep it and change `schema_id` instead.
pub const BLOB_VERSION: u32 = 11;

/// Fixed header: seven u32 scalars, the 16-byte schema id, the build id and a
/// reserved u32.
pub const HEADER_SIZE: usize = 52;
/// Section table entry: `id`, `offset`, `size`, `reserved`.
pub const SECTION_ENTRY_SIZE: usize = 16;

pub const SECTION_NODES: u32 = 1;
pub const SECTION_NAMES: u32 = 2;
pub const SECTION_STRINGS: u32 = 3;
pub const SECTION_INPUTS: u32 = 4;
pub const SECTION_STATES: u32 = 5;
pub const SECTION_TEXT_EXTRAS: u32 = 6;
pub const SECTION_MEDIA: u32 = 7;
pub const SECTION_CLASSES: u32 = 8;
pub const SECTION_RULES: u32 = 9;
pub const SECTION_TOKENS: u32 = 10;
pub const SECTION_STOPS: u32 = 11;

/// One field of an on-disk record: name and width in bytes. The offset is the
/// running sum of the preceding widths.
#[derive(Clone, Copy)]
pub(crate) struct Field {
    pub name: &'static str,
    pub width: usize,
}

macro_rules! field {
    ($name:ident, $width:expr) => {
        Field {
            name: stringify!($name),
            width: $width,
        }
    };
}

/// Numeric sizes of the canonical format. Kept in one struct so the schema
/// test can change one size and prove the id moves; the public constants below
/// are views of it.
#[derive(Clone, Copy)]
pub(crate) struct FormatSpec {
    pub version: u32,
    pub header_size: usize,
    pub section_entry_size: usize,
    pub node_record_size: usize,
    pub box_size: usize,
    pub fill_size: usize,
    pub stop_size: usize,
    pub input_size: usize,
    pub state_record_size: usize,
    pub state_style_size: usize,
    pub text_extras_size: usize,
    pub media_size: usize,
    pub class_size: usize,
    pub rule_size: usize,
    pub rule_decl_size: usize,
    pub rules_header_size: usize,
    pub token_size: usize,
}

pub(crate) const FORMAT: FormatSpec = FormatSpec {
    version: BLOB_VERSION,
    header_size: HEADER_SIZE,
    section_entry_size: SECTION_ENTRY_SIZE,
    node_record_size: 404,
    box_size: 16,
    fill_size: 24,
    stop_size: 8,
    input_size: 20,
    state_record_size: 8,
    state_style_size: 16,
    text_extras_size: 8,
    media_size: 16,
    class_size: 8,
    rule_size: 12,
    rule_decl_size: 16,
    rules_header_size: 16,
    token_size: 8,
};

pub const NODE_RECORD_SIZE: usize = FORMAT.node_record_size;
/// Offset of the v10 fill descriptor inside a node record.
pub const NODE_FILL_OFFSET: usize = 372;
/// Offset of the v10 aspect-ratio field inside a node record.
pub const NODE_ASPECT_OFFSET: usize = 396;
/// Offset of the ARGB `background` field inside a node record.
pub const NODE_BACKGROUND_OFFSET: usize = 72;

pub const NAME_RECORD_SIZE: usize = 4;
pub const INPUT_RECORD_SIZE: usize = FORMAT.input_size;
pub const STATE_RECORD_SIZE: usize = FORMAT.state_record_size;
pub const STATE_STYLE_SIZE: usize = FORMAT.state_style_size;
pub const TEXT_EXTRAS_SIZE: usize = FORMAT.text_extras_size;
pub const MEDIA_RECORD_SIZE: usize = FORMAT.media_size;
pub const CLASS_RECORD_SIZE: usize = FORMAT.class_size;
pub const RULES_HEADER_SIZE: usize = FORMAT.rules_header_size;
pub const RULE_RECORD_SIZE: usize = FORMAT.rule_size;
pub const RULE_DECL_SIZE: usize = FORMAT.rule_decl_size;
pub const TOKEN_RECORD_SIZE: usize = FORMAT.token_size;
pub const STOP_RECORD_SIZE: usize = FORMAT.stop_size;

pub(crate) const HEADER_FIELDS: &[Field] = &[
    field!(magic, 4),
    field!(version, 4),
    field!(section_count, 4),
    field!(file_size, 4),
    field!(node_count, 4),
    field!(viewport_width, 4),
    field!(viewport_height, 4),
    field!(schema_id, 16),
    field!(build_id, 4),
    field!(reserved, 4),
];

pub(crate) const SECTION_FIELDS: &[Field] = &[
    field!(id, 4),
    field!(offset, 4),
    field!(size, 4),
    field!(reserved, 4),
];

/// Node record in write order. Widths are the on-disk sizes; a field reorder or
/// resize here changes `schema_id`.
pub(crate) const NODE_FIELDS: &[Field] = &[
    field!(parent, 4),
    field!(kind, 4),
    field!(direction, 4),
    field!(justify, 4),
    field!(align, 4),
    field!(wrap, 4),
    field!(width, 4),
    field!(height, 4),
    field!(width_pct, 4),
    field!(height_pct, 4),
    field!(margin, 16),
    field!(padding, 16),
    field!(background, 4),
    field!(text, 4),
    field!(hover_bg, 4),
    field!(press_bg, 4),
    field!(selected_bg, 4),
    field!(action, 4),
    field!(gap, 4),
    field!(font_size, 4),
    field!(text_color, 4),
    field!(grid_mode, 4),
    field!(grid_column_px, 4),
    field!(grid_auto_rows, 4),
    field!(row_gap, 4),
    field!(column_gap, 4),
    field!(overflow, 4),
    field!(image_width, 4),
    field!(image_height, 4),
    field!(image_src, 4),
    field!(image_alt, 4),
    field!(object_fit, 4),
    field!(border_width, 4),
    field!(border_color, 4),
    field!(border_radius, 4),
    field!(shadow_x, 4),
    field!(shadow_y, 4),
    field!(shadow_blur, 4),
    field!(shadow_spread, 4),
    field!(shadow_color, 4),
    field!(text_align, 4),
    field!(line_height, 4),
    field!(margin_auto, 4),
    field!(box_sizing, 4),
    field!(flex_grow, 4),
    field!(flex_shrink, 4),
    field!(flex_basis, 4),
    field!(font_family, 4),
    field!(font_weight, 4),
    field!(opacity, 4),
    field!(position, 4),
    field!(inset, 16),
    field!(inset_mask, 4),
    field!(z_index, 4),
    field!(class_mask, 56),
    field!(min_width, 16),
    field!(max_width, 16),
    field!(min_height, 16),
    field!(max_height, 16),
    field!(fill, 24),
    field!(aspect_ratio, 4),
    field!(aspect_flags, 1),
    field!(calc_flags, 1),
    field!(aspect_reserved, 2),
];

pub(crate) const BOX_FIELDS: &[Field] = &[
    field!(value, 4),
    field!(pct, 4),
    field!(rel_value, 4),
    field!(rel_unit, 1),
    field!(flags, 1),
    field!(reserved, 2),
];

pub(crate) const FILL_FIELDS: &[Field] = &[
    field!(kind, 1),
    field!(stop_count, 1),
    field!(flags, 1),
    field!(reserved, 1),
    field!(p0, 4),
    field!(p1, 4),
    field!(p2, 4),
    field!(p3, 4),
    field!(stop_offset, 4),
];

pub(crate) const STOP_FIELDS: &[Field] = &[field!(pos, 4), field!(argb, 4)];

pub(crate) const INPUT_FIELDS: &[Field] = &[
    field!(node, 4),
    field!(value, 4),
    field!(placeholder, 4),
    field!(max_length, 4),
    field!(password, 4),
];

pub(crate) const STATE_RECORD_FIELDS: &[Field] = &[
    field!(node, 4),
    field!(state_count, 1),
    field!(initial_state, 1),
    field!(reserved, 2),
];

pub(crate) const STATE_STYLE_FIELDS: &[Field] = &[
    field!(state, 1),
    field!(present, 1),
    field!(reserved, 2),
    field!(background, 4),
    field!(text, 4),
    field!(border_color, 4),
];

pub(crate) const TEXT_EXTRAS_FIELDS: &[Field] =
    &[field!(node, 4), field!(flags, 1), field!(reserved, 3)];

pub(crate) const MEDIA_FIELDS: &[Field] = &[
    field!(node, 4),
    field!(src, 4),
    field!(poster, 4),
    field!(flags, 1),
    field!(preload, 1),
    field!(reserved, 2),
];

pub(crate) const CLASS_FIELDS: &[Field] = &[field!(name, 4), field!(class_id, 4)];

pub(crate) const RULE_FIELDS: &[Field] = &[
    field!(class_id, 4),
    field!(decl_offset, 4),
    field!(decl_count, 2),
    field!(specificity, 2),
];

pub(crate) const RULE_DECL_FIELDS: &[Field] = &[
    field!(property, 2),
    field!(flags, 2),
    field!(value_a, 4),
    field!(value_b, 4),
    field!(token_id, 4),
];

pub(crate) const RULES_HEADER_FIELDS: &[Field] = &[
    field!(rule_count, 4),
    field!(decl_count, 4),
    field!(reserved, 8),
];

pub(crate) const TOKEN_FIELDS: &[Field] = &[field!(name, 4), field!(value, 4)];

#[derive(Clone, Copy)]
pub(crate) enum RecordLayout {
    Variable,
    Node,
    Names,
    Inputs,
    States,
    TextExtras,
    Media,
    Classes,
    Rules,
    Tokens,
    Stops,
}

pub(crate) struct SectionSpec {
    pub id: u32,
    pub name: &'static str,
    pub layout: RecordLayout,
}

/// Sections in the order the writer emits them. The writer sorts its payloads
/// by this table, so the table is the single source for both order and ids.
pub(crate) const SECTIONS: &[SectionSpec] = &[
    SectionSpec {
        id: SECTION_NODES,
        name: "nodes",
        layout: RecordLayout::Node,
    },
    SectionSpec {
        id: SECTION_NAMES,
        name: "names",
        layout: RecordLayout::Names,
    },
    SectionSpec {
        id: SECTION_STRINGS,
        name: "strings",
        layout: RecordLayout::Variable,
    },
    SectionSpec {
        id: SECTION_INPUTS,
        name: "inputs",
        layout: RecordLayout::Inputs,
    },
    SectionSpec {
        id: SECTION_STATES,
        name: "states",
        layout: RecordLayout::States,
    },
    SectionSpec {
        id: SECTION_TEXT_EXTRAS,
        name: "text_extras",
        layout: RecordLayout::TextExtras,
    },
    SectionSpec {
        id: SECTION_MEDIA,
        name: "media",
        layout: RecordLayout::Media,
    },
    SectionSpec {
        id: SECTION_STOPS,
        name: "stops",
        layout: RecordLayout::Stops,
    },
    SectionSpec {
        id: SECTION_CLASSES,
        name: "classes",
        layout: RecordLayout::Classes,
    },
    SectionSpec {
        id: SECTION_RULES,
        name: "rules",
        layout: RecordLayout::Rules,
    },
    SectionSpec {
        id: SECTION_TOKENS,
        name: "tokens",
        layout: RecordLayout::Tokens,
    },
];

/// Position of a section id in the canonical order, or `None` for an unknown
/// id (the writer treats that as a programming error).
pub(crate) fn section_rank(id: u32) -> Option<usize> {
    SECTIONS.iter().position(|section| section.id == id)
}

fn push_record(out: &mut String, name: &str, size: usize, fields: &[Field]) {
    out.push_str(&format!("record={name}:{size}\n"));
    let mut offset = 0usize;
    for field in fields {
        out.push_str(&format!(
            "field={name}:{}:{offset}:{}\n",
            field.name, field.width
        ));
        offset += field.width;
    }
}

fn layout_text(layout: RecordLayout, spec: &FormatSpec) -> String {
    match layout {
        RecordLayout::Variable => "variable".to_string(),
        RecordLayout::Node => spec.node_record_size.to_string(),
        RecordLayout::Names => NAME_RECORD_SIZE.to_string(),
        RecordLayout::Inputs => spec.input_size.to_string(),
        RecordLayout::States => format!("{}+{}", spec.state_record_size, spec.state_style_size),
        RecordLayout::TextExtras => spec.text_extras_size.to_string(),
        RecordLayout::Media => spec.media_size.to_string(),
        RecordLayout::Classes => spec.class_size.to_string(),
        RecordLayout::Rules => format!(
            "{}+{}+{}",
            spec.rules_header_size, spec.rule_size, spec.rule_decl_size
        ),
        RecordLayout::Tokens => spec.token_size.to_string(),
        RecordLayout::Stops => spec.stop_size.to_string(),
    }
}

/// The canonical text whose bytes the schema id hashes. Keep this in lockstep
/// with `wn_blob_format.c`: same lines, same order, same decimal formatting.
pub(crate) fn canonical_description(spec: &FormatSpec) -> String {
    let mut out = String::new();
    out.push_str(&format!("wnui-format={}\n", spec.version));
    push_record(&mut out, "header", spec.header_size, HEADER_FIELDS);
    push_record(
        &mut out,
        "section_entry",
        spec.section_entry_size,
        SECTION_FIELDS,
    );
    push_record(&mut out, "node", spec.node_record_size, NODE_FIELDS);
    push_record(&mut out, "box", spec.box_size, BOX_FIELDS);
    push_record(&mut out, "fill", spec.fill_size, FILL_FIELDS);
    push_record(&mut out, "stop", spec.stop_size, STOP_FIELDS);
    push_record(&mut out, "input", spec.input_size, INPUT_FIELDS);
    push_record(
        &mut out,
        "state_record",
        spec.state_record_size,
        STATE_RECORD_FIELDS,
    );
    push_record(
        &mut out,
        "state_style",
        spec.state_style_size,
        STATE_STYLE_FIELDS,
    );
    push_record(
        &mut out,
        "text_extras",
        spec.text_extras_size,
        TEXT_EXTRAS_FIELDS,
    );
    push_record(&mut out, "media", spec.media_size, MEDIA_FIELDS);
    push_record(&mut out, "class", spec.class_size, CLASS_FIELDS);
    push_record(&mut out, "rule", spec.rule_size, RULE_FIELDS);
    push_record(&mut out, "rule_decl", spec.rule_decl_size, RULE_DECL_FIELDS);
    push_record(
        &mut out,
        "rules_header",
        spec.rules_header_size,
        RULES_HEADER_FIELDS,
    );
    push_record(&mut out, "token", spec.token_size, TOKEN_FIELDS);
    for section in SECTIONS {
        out.push_str(&format!(
            "section={}:{}:{}\n",
            section.id,
            section.name,
            layout_text(section.layout, spec)
        ));
    }
    out
}

fn fnv1a64(data: &[u8], basis: u64) -> u64 {
    let mut hash = basis;
    for byte in data {
        hash ^= u64::from(*byte);
        hash = hash.wrapping_mul(0x0000_0100_0000_01B3);
    }
    hash
}

/// Schema id for a given spec. The two FNV-1a 64 lanes give the 16 bytes; the
/// hash is an identity tag, not a security primitive.
pub(crate) fn schema_id_for(spec: &FormatSpec) -> [u8; 16] {
    let description = canonical_description(spec);
    let mut id = [0u8; 16];
    id[..8].copy_from_slice(&fnv1a64(description.as_bytes(), 0xCBF2_9CE4_8422_2325).to_le_bytes());
    id[8..].copy_from_slice(&fnv1a64(description.as_bytes(), 0x8422_2325_CBF2_9CE4).to_le_bytes());
    id
}

/// The schema id this compiler writes and the runtime expects.
pub fn schema_id() -> [u8; 16] {
    schema_id_for(&FORMAT)
}

/// Compiler build id: the leading 32 bits of `WN_BUILD_COMMIT` (8 hex
/// digits), or 0 when the build does not provide it. Release tooling sets the
/// variable; a plain local build leaves it unset so the pinned blobs stay
/// reproducible.
pub fn build_id() -> u32 {
    let Some(commit) = option_env!("WN_BUILD_COMMIT") else {
        return 0;
    };
    let commit = commit.trim();
    if commit.len() < 8 || !commit[..8].chars().all(|c| c.is_ascii_hexdigit()) {
        return 0;
    }
    u32::from_str_radix(&commit[..8], 16).unwrap_or(0)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn width_sum(fields: &[Field]) -> usize {
        fields.iter().map(|field| field.width).sum()
    }

    fn offset_of(fields: &[Field], name: &str) -> Option<usize> {
        let mut offset = 0usize;
        for field in fields {
            if field.name == name {
                return Some(offset);
            }
            offset += field.width;
        }
        None
    }

    #[test]
    fn field_tables_match_their_record_sizes() {
        assert_eq!(width_sum(HEADER_FIELDS), HEADER_SIZE);
        assert_eq!(width_sum(SECTION_FIELDS), SECTION_ENTRY_SIZE);
        assert_eq!(width_sum(NODE_FIELDS), NODE_RECORD_SIZE);
        assert_eq!(width_sum(BOX_FIELDS), FORMAT.box_size);
        assert_eq!(width_sum(FILL_FIELDS), FORMAT.fill_size);
        assert_eq!(width_sum(STOP_FIELDS), FORMAT.stop_size);
        assert_eq!(width_sum(INPUT_FIELDS), FORMAT.input_size);
        assert_eq!(width_sum(STATE_RECORD_FIELDS), FORMAT.state_record_size);
        assert_eq!(width_sum(STATE_STYLE_FIELDS), FORMAT.state_style_size);
        assert_eq!(width_sum(TEXT_EXTRAS_FIELDS), FORMAT.text_extras_size);
        assert_eq!(width_sum(MEDIA_FIELDS), FORMAT.media_size);
        assert_eq!(width_sum(CLASS_FIELDS), FORMAT.class_size);
        assert_eq!(width_sum(RULE_FIELDS), FORMAT.rule_size);
        assert_eq!(width_sum(RULE_DECL_FIELDS), FORMAT.rule_decl_size);
        assert_eq!(width_sum(RULES_HEADER_FIELDS), FORMAT.rules_header_size);
        assert_eq!(width_sum(TOKEN_FIELDS), FORMAT.token_size);
        assert_eq!(offset_of(NODE_FIELDS, "background"), Some(NODE_BACKGROUND_OFFSET));
        assert_eq!(offset_of(NODE_FIELDS, "fill"), Some(NODE_FILL_OFFSET));
        assert_eq!(offset_of(NODE_FIELDS, "aspect_ratio"), Some(NODE_ASPECT_OFFSET));
    }

    #[test]
    fn schema_is_stable_for_the_same_format() {
        assert_eq!(schema_id(), schema_id());
        assert_eq!(
            canonical_description(&FORMAT),
            canonical_description(&FORMAT)
        );
        assert_eq!(schema_id_for(&FORMAT), schema_id());
    }

    #[test]
    fn schema_changes_when_a_record_size_changes() {
        let base = schema_id();
        let mut spec = FORMAT;
        spec.node_record_size += 4;
        assert_ne!(schema_id_for(&spec), base, "node record size");
        let mut spec = FORMAT;
        spec.fill_size += 4;
        assert_ne!(schema_id_for(&spec), base, "fill record size");
        let mut spec = FORMAT;
        spec.state_style_size += 4;
        assert_ne!(schema_id_for(&spec), base, "state style size");
    }

    #[test]
    fn schema_changes_when_the_version_changes() {
        let base = schema_id();
        let mut spec = FORMAT;
        spec.version += 1;
        assert_ne!(schema_id_for(&spec), base);
    }

    #[test]
    fn sections_have_stable_ids_and_order() {
        let ids: Vec<u32> = SECTIONS.iter().map(|section| section.id).collect();
        assert_eq!(ids, vec![1, 2, 3, 4, 5, 6, 7, 11, 8, 9, 10]);
        assert_eq!(section_rank(SECTION_STOPS), Some(7));
        assert_eq!(section_rank(12), None);
    }

    #[test]
    fn build_id_is_zero_without_a_commit() {
        if option_env!("WN_BUILD_COMMIT").is_none() {
            assert_eq!(build_id(), 0);
        }
    }
}
