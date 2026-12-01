//! `--emit-blob`: the `.wnui` v10 document. NODES/NAMES/STRINGS keep the
//! historical layout (the node record gains the v8 mask, v9 boxes and v10
//! fill + aspect-ratio); CLASSES, RULES and TOKENS are the v8 class model and
//! are always written, and STOPS carries the gradient stops.
//!
//! The tree is already parsed into `NodeOut`; this module only reproduces the
//! normalizations the emitter applies when reading the pre-layout tree, so the
//! blob is byte-for-byte identical. `detailed == false` (historical schema
//! `/1`) keeps grid and the image extras at zero, but `row_gap`/`column_gap`
//! are always emitted resolved (the compact variant no longer collapses them
//! into `gap`). `overflow` is v1, so it is always emitted.

use std::collections::HashMap;
use std::fs;
use std::path::Path;

use crate::emit::class_table::{ClassTable, CLASS_MASK_WORDS, MAX_CLASSES};
use crate::emit::blob_box::push_box_length;
use crate::emit::blob_fill::{collect_stops, push_aspect, push_fill};
use crate::emit::ui_tree::{NodeOut, KIND_TEXT, KIND_VIDEO};
use crate::style::color::argb;
use crate::style::grid::{GridAutoRows, GridTemplateColumns};

const BLOB_MAGIC: u32 = 0x4955_4E57; // "WNUI"
const BLOB_VERSION: u32 = 10;

/// Blob v5: `z-index: auto` sentinel (INT32_MIN). Every other int32 is an
/// explicit stacking level.
const Z_INDEX_AUTO: i32 = i32::MIN;
const BLOB_HEADER_SIZE: usize = 32;
const BLOB_SECTION_SIZE: usize = 16;

const SECTION_NODES: u32 = 1;

/// Size of one `WnBlobNode` record in the v10 NODES section (252 bytes in v7
/// plus the 56-byte v8 class mask, four 16-byte v9 min/max boxes, a 24-byte
/// v10 fill descriptor and the 8-byte v10 aspect-ratio field). Tests must
/// import this instead of copying the number, or a format change silently
/// mis-reads every record.
pub const NODE_RECORD_SIZE: usize = 404;

/// Offset of the v10 fill descriptor inside a node record.
pub const NODE_FILL_OFFSET: usize = 372;
/// Offset of the v10 aspect-ratio field inside a node record.
pub const NODE_ASPECT_OFFSET: usize = 396;

/// Offset of the ARGB `background` field inside a node record. The v8 mask and
/// the v9 boxes are appended at the end, so this offset is unchanged from v7.
pub const NODE_BACKGROUND_OFFSET: usize = 72;
const SECTION_NAMES: u32 = 2;
const SECTION_STRINGS: u32 = 3;
const SECTION_INPUTS: u32 = 4;
const SECTION_STATES: u32 = 5;
/// Blob v6 optional text extras (`text-overflow: ellipsis`). Additive section;
/// the header version stays 6.
const SECTION_TEXT_EXTRAS: u32 = 6;
/// Blob v7 optional per-video media intent (`WnBlobMediaRecord`, 16 bytes).
const SECTION_MEDIA: u32 = 7;
/// Blob v8 class model. A v8 writer always emits the three sections (an empty
/// document still carries the RULES header).
const SECTION_CLASSES: u32 = 8;
const SECTION_RULES: u32 = 9;
const SECTION_TOKENS: u32 = 10;
/// Blob v10 optional gradient stops (8 bytes each). Absent when no node has a
/// gradient.
const SECTION_STOPS: u32 = 11;

/// Property id of `font-family`; its value_a is a string-pool offset.
const PROP_FONT_FAMILY: u16 = 46;

/// Blob v7 media flags (WnBlobMediaRecord.flags). The individual bits are
/// produced by `ui_tree`; the writer only masks them to the defined range.
const MEDIA_FLAG_ALL: u8 = 0x0F;

/// Blob v6 state style presence bits.
const STATE_FIELD_BACKGROUND: u8 = 1 << 0;
const STATE_FIELD_TEXT: u8 = 1 << 1;
const STATE_FIELD_BORDER: u8 = 1 << 2;
/// Additive under v6: the state `font-weight` travels in the record's reserved
/// u16, so the 16-byte entry does not grow.
const STATE_FIELD_FONT_WEIGHT: u8 = 1 << 3;

/// Blob v6 optional text extras flags.
const TEXT_FLAG_ELLIPSIS: u8 = 1 << 0;

/// Blob string pool: byte 0 is NUL, deduped in first-use order.
struct StringPool {
    data: Vec<u8>,
    offsets: HashMap<String, u32>,
}

impl StringPool {
    fn new() -> Self {
        StringPool {
            data: vec![0],
            offsets: HashMap::new(),
        }
    }

    /// String offset in the pool; `None` and `""` are both 0 (NULL).
    fn offset(&mut self, value: Option<&str>) -> u32 {
        let Some(text) = value else {
            return 0;
        };
        if text.is_empty() {
            return 0;
        }
        if let Some(offset) = self.offsets.get(text) {
            return *offset;
        }
        let offset = self.data.len() as u32;
        self.data.extend_from_slice(text.as_bytes());
        self.data.push(0);
        self.offsets.insert(text.to_string(), offset);
        offset
    }
}

fn push_u16(out: &mut Vec<u8>, value: u16) {
    out.extend_from_slice(&value.to_le_bytes());
}

fn push_u32(out: &mut Vec<u8>, value: u32) {
    out.extend_from_slice(&value.to_le_bytes());
}

fn push_i32(out: &mut Vec<u8>, value: i32) {
    out.extend_from_slice(&value.to_le_bytes());
}

fn push_f32(out: &mut Vec<u8>, value: f64) {
    out.extend_from_slice(&(value as f32).to_le_bytes());
}

pub(crate) fn action_code(value: Option<&str>) -> i32 {
    match value {
        Some(text) if text.trim().eq_ignore_ascii_case("select") => 1,
        _ => 0,
    }
}

pub(crate) fn overflow_code(value: Option<&str>) -> i32 {
    match value.map(|text| text.trim().to_ascii_lowercase()) {
        Some(text) if text == "auto" || text == "scroll" => 2,
        Some(text) if text == "hidden" => 1,
        _ => 0,
    }
}

pub(crate) fn object_fit_code(value: Option<&str>) -> i32 {
    match value.map(|text| text.trim().to_ascii_lowercase()) {
        Some(text) if text == "cover" => 1,
        Some(text) if text == "contain" => 2,
        _ => 0,
    }
}

pub(crate) fn position_code(value: &str) -> i32 {
    match value.trim().to_ascii_lowercase().as_str() {
        "relative" => 1,
        "absolute" => 2,
        "fixed" => 3,
        "sticky" => 4,
        _ => 0,
    }
}

pub(crate) fn text_align_code(value: &str) -> i32 {
    match value.trim().to_ascii_lowercase().as_str() {
        "center" => 1,
        "right" => 2,
        _ => 0,
    }
}

/// `font-weight` blob code: the cascade already normalizes to a canonical
/// integer string (`100..=900`). This keeps the archived Python oracle's
/// keyword/number compatibility for direct callers; an unparsable value falls
/// back to 400 and is clamped to the blob range.
pub(crate) fn font_weight_code(value: &str) -> i32 {
    let text = value.trim().to_ascii_lowercase();
    match text.as_str() {
        "normal" => 400,
        "bold" | "bolder" => 700,
        "lighter" => 300,
        _ => match text.parse::<f64>() {
            Ok(number) => (number as i32).clamp(100, 900),
            Err(_) => 400,
        },
    }
}

pub(crate) fn margin_auto_code(flags: &[bool; 4]) -> i32 {
    let mut mask = 0i32;
    for (index, flag) in flags.iter().enumerate() {
        if *flag {
            mask |= 1 << index;
        }
    }
    mask
}

pub(crate) fn grid_columns(columns: Option<&GridTemplateColumns>) -> (i32, f64) {
    match columns {
        Some(grid) if grid.mode == "auto_fill" && grid.size_px > 0.0 => (1, grid.size_px),
        _ => (0, 0.0),
    }
}

pub(crate) fn grid_rows(rows: Option<&GridAutoRows>) -> f64 {
    match rows {
        Some(GridAutoRows::Px(px)) => px.max(0.0),
        Some(GridAutoRows::Auto) | None => -1.0,
    }
}

/// `border_width_value()`: uniform width across the visible sides.
pub(crate) fn border_width(css3: &crate::style::style_ext::StyleV3) -> f64 {
    let (width, _) = css3.border.uniform_width();
    width.max(0.0)
}

/// `first_box_shadow()`: first non-`inset` shadow.
pub(crate) fn first_shadow(
    css3: &crate::style::style_ext::StyleV3,
) -> Option<&crate::style::style_ext::BoxShadow> {
    css3.box_shadow.iter().find(|shadow| !shadow.inset)
}

pub(crate) fn border_radius(css3: &crate::style::style_ext::StyleV3) -> f64 {
    css3.border_radius
        .iter()
        .copied()
        .fold(0.0f64, f64::max)
        .max(0.0)
}

fn png_size(data: &[u8]) -> Option<(u32, u32)> {
    if data.len() >= 24
        && data[..8] == [0x89, b'P', b'N', b'G', b'\r', b'\n', 0x1a, b'\n']
        && &data[12..16] == b"IHDR"
    {
        let width = u32::from_be_bytes([data[16], data[17], data[18], data[19]]);
        let height = u32::from_be_bytes([data[20], data[21], data[22], data[23]]);
        if width > 0 && height > 0 {
            return Some((width, height));
        }
    }
    None
}

fn jpeg_size(data: &[u8]) -> Option<(u32, u32)> {
    if data.len() < 4 || data[0..2] != [0xFF, 0xD8] {
        return None;
    }
    let mut index = 2usize;
    while index + 9 < data.len() {
        if data[index] != 0xFF {
            index += 1;
            continue;
        }
        let marker = data[index + 1];
        index += 2;
        while index < data.len() && data[index] == 0xFF {
            index += 1;
        }
        if index >= data.len() || marker == 0xD8 || marker == 0xD9 {
            continue;
        }
        if index + 2 > data.len() {
            return None;
        }
        let length = usize::from(u16::from_be_bytes([data[index], data[index + 1]]));
        if length < 2 {
            return None;
        }
        if (0xC0..=0xCF).contains(&marker) && !matches!(marker, 0xC4 | 0xC8 | 0xCC) {
            if index + 7 > data.len() {
                return None;
            }
            let height = u32::from(u16::from_be_bytes([data[index + 3], data[index + 4]]));
            let width = u32::from(u16::from_be_bytes([data[index + 5], data[index + 6]]));
            if width > 0 && height > 0 {
                return Some((width, height));
            }
            return None;
        }
        index += length;
    }
    None
}

/// Intrinsic PNG/JPEG size resolved against the output directory, same as
/// the Python emitter's `image_size()`.
pub(crate) fn image_size(source: Option<&str>, base_dir: &Path) -> (f64, f64) {
    let Some(source) = source else {
        return (0.0, 0.0);
    };
    if source.is_empty() {
        return (0.0, 0.0);
    }
    let path = Path::new(source);
    let path = if path.is_absolute() {
        path.to_path_buf()
    } else {
        // Assets are rooted at the document's directory: a relative source may
        // not escape it. The pilot page references `../posters/...`, outside
        // its asset root, so those intrinsic sizes stay unresolved (0,0); the
        // pilot CSS fixes explicit sizes.
        let Ok(root) = fs::canonicalize(base_dir) else {
            return (0.0, 0.0);
        };
        let Ok(path) = fs::canonicalize(root.join(path)) else {
            return (0.0, 0.0);
        };
        if !path.starts_with(&root) {
            return (0.0, 0.0);
        }
        path
    };
    let Ok(data) = fs::read(&path) else {
        return (0.0, 0.0);
    };
    let data = &data[..data.len().min(65536)];
    match png_size(data).or_else(|| jpeg_size(data)) {
        Some((width, height)) => (f64::from(width), f64::from(height)),
        None => (0.0, 0.0),
    }
}

#[allow(clippy::too_many_arguments)]
fn push_node_record(
    out: &mut Vec<u8>,
    node: &NodeOut,
    pool: &mut StringPool,
    detailed: bool,
    asset_dir: &Path,
    class_mask: &[u32; CLASS_MASK_WORDS],
    stop_range: (u32, u8),
) {
    let style = &node.style;
    let is_text = node.kind == KIND_TEXT;
    let is_video = node.kind == KIND_VIDEO;
    let (width, height) = if is_text {
        (-1.0, -1.0)
    } else {
        (style.width_px, style.height_px)
    };
    let (grid_mode, grid_column_px) = if detailed {
        grid_columns(style.grid_template_columns.as_ref())
    } else {
        (0, 0.0)
    };
    let grid_auto_rows = if detailed {
        grid_rows(style.grid_auto_rows.as_ref())
    } else {
        -1.0
    };
    // Blob v10: the compact variant keeps the resolved per-axis gaps. The
    // runtime reads `row_gap`/`column_gap` directly, so collapsing them into
    // `gap` lost the longhand values on schema-/1 pages.
    let (row_gap, column_gap) = (style.row_gap, style.column_gap);
    /* `overflow` is a v1 field: `hidden` does not add scroll, so it must reach
     * the runtime even when the rest of the historical schema is untouched. */
    let overflow = overflow_code(style.overflow.as_deref());
    // Blob v7: a video node must keep all image fields at zero. Its source and
    // poster travel in the optional media section, never in image_src.
    let image_src = if is_video {
        None
    } else {
        node.image.as_ref().and_then(|image| image.src.as_deref())
    };
    let image_alt = if is_video {
        None
    } else {
        node.image.as_ref().and_then(|image| image.alt.as_deref())
    };
    let (image_width, image_height) = if is_video {
        (0.0, 0.0)
    } else {
        image_size(image_src, asset_dir)
    };
    let object_fit = if is_video {
        object_fit_code(style.object_fit.as_deref())
    } else {
        node.image
            .as_ref()
            .map(|image| object_fit_code(Some(image.object_fit.as_str())))
            .unwrap_or(0)
    };
    let shadow = first_shadow(&style.css3);

    push_i32(out, node.parent as i32);
    push_i32(out, node.kind as i32);
    push_i32(out, style.direction as i32);
    push_i32(out, style.justify as i32);
    push_i32(out, style.align as i32);
    push_i32(out, style.wrap as i32);
    push_f32(out, width);
    push_f32(out, height);
    push_f32(out, style.width_pct);
    push_f32(out, style.height_pct);
    for value in style.margin {
        push_f32(out, value);
    }
    for value in style.padding {
        push_f32(out, value);
    }
    push_u32(out, node.argb.background);
    push_u32(
        out,
        pool.offset(node.text.as_ref().map(|text| text.content.as_str())),
    );
    push_u32(out, node.argb.hover);
    push_u32(out, node.argb.press);
    push_u32(out, node.argb.selected);
    push_i32(out, action_code(node.data.action.as_deref()));
    push_f32(out, style.gap);
    push_f32(out, style.font_size);
    push_u32(out, node.argb.text);
    push_i32(out, grid_mode);
    push_f32(out, grid_column_px);
    push_f32(out, grid_auto_rows);
    push_f32(out, row_gap);
    push_f32(out, column_gap);
    push_i32(out, overflow);
    push_f32(out, image_width);
    push_f32(out, image_height);
    push_u32(out, pool.offset(image_src));
    push_u32(out, pool.offset(image_alt));
    push_i32(out, object_fit);
    push_f32(out, border_width(&style.css3));
    push_u32(out, argb(style.css3.border.visible_color()));
    push_f32(out, border_radius(&style.css3));
    let (shadow_x, shadow_y, shadow_blur, shadow_spread, shadow_color) = match shadow {
        Some(shadow) => (
            shadow.offset_x_px,
            shadow.offset_y_px,
            shadow.blur_px.max(0.0),
            shadow.spread_px,
            argb(Some(shadow.color.as_str())),
        ),
        None => (0.0, 0.0, 0.0, 0.0, 0),
    };
    push_f32(out, shadow_x);
    push_f32(out, shadow_y);
    push_f32(out, shadow_blur);
    push_f32(out, shadow_spread);
    push_u32(out, shadow_color);
    push_i32(out, text_align_code(&style.text_align));
    push_f32(out, style.line_height);
    push_i32(out, margin_auto_code(&style.margin_auto));
    push_i32(out, i32::from(style.box_sizing_border));
    push_f32(out, style.flex_grow.max(0.0));
    push_f32(out, style.flex_shrink.max(0.0));
    push_f32(out, style.flex_basis);
    let family = if style.font_family.is_empty() {
        "Segoe UI"
    } else {
        style.font_family.as_str()
    };
    push_u32(out, pool.offset(Some(family)));
    push_i32(out, font_weight_code(&style.font_weight));
    // Blob v3: CSS group opacity (0..1). The cascade already clamps it.
    push_f32(out, style.opacity.clamp(0.0, 1.0));
    // Blob v4: position + inset. Percentages stay as percentage numbers; the
    // mask marks declared sides (bits 0..3) and percentage units (bits 4..7).
    push_i32(out, position_code(&style.position));
    for value in style.inset {
        push_f32(out, value);
    }
    push_u32(out, style.inset_mask & 0xFF);
    // Blob v5: CSS z-index. INT32_MIN is the `auto` sentinel; every other
    // int32 (negative, zero, positive) is an explicit stacking level.
    push_i32(out, style.z_index.unwrap_or(Z_INDEX_AUTO));
    // Blob v8: compiled class mask, 14 little-endian words.
    for word in class_mask {
        push_u32(out, *word);
    }
    // Blob v9: min/max box constraints, in record order min-width, max-width,
    // min-height, max-height. Relative units keep their declared value/kind;
    // the px lane is the compile-time resolution used as a fallback.
    let css3 = &style.css3;
    push_box_length(out, css3.min_width, css3.min_width_pct, css3.min_width_rel);
    push_box_length(out, css3.max_width, css3.max_width_pct, css3.max_width_rel);
    push_box_length(out, css3.min_height, css3.min_height_pct, css3.min_height_rel);
    push_box_length(out, css3.max_height, css3.max_height_pct, css3.max_height_rel);
    // Blob v10: background fill descriptor (solid or a gradient range in
    // STOPS) and `aspect-ratio`.
    push_fill(out, style.gradient.as_ref(), stop_range);
    push_aspect(out, style.aspect_ratio);
}

/// Writes the v5 `.wnui` document. `asset_dir` is the directory the document's
/// asset references (image sources) resolve against; it comes from the
/// pipeline input, never from `path`, so the blob may be written anywhere.
pub(crate) fn write_blob(
    path: &Path,
    nodes: &[NodeOut],
    viewport: (u32, u32),
    detailed: bool,
    asset_dir: &Path,
    table: &ClassTable,
) -> Result<(), String> {
    if table.classes.len() > MAX_CLASSES {
        return Err(format!(
            "the document declares {} classes; blob v8 carries at most {}",
            table.classes.len(),
            MAX_CLASSES
        ));
    }
    let mut pool = StringPool::new();

    let id_by_name: HashMap<&str, u32> = table
        .classes
        .iter()
        .map(|entry| (entry.name.as_str(), entry.id))
        .collect();
    let mut masks: Vec<[u32; CLASS_MASK_WORDS]> = Vec::with_capacity(nodes.len());
    for node in nodes {
        let mut mask = [0u32; CLASS_MASK_WORDS];
        for class in &node.classes {
            let Some(&id) = id_by_name.get(class.as_str()) else {
                return Err(format!("internal: class '{class}' missing from the class table"));
            };
            let bit = (id - 1) as usize;
            mask[bit / 32] |= 1u32 << (bit % 32);
        }
        masks.push(mask);
    }

    let stops = collect_stops(nodes);
    let mut node_records = Vec::with_capacity(nodes.len() * NODE_RECORD_SIZE);
    for (index, node) in nodes.iter().enumerate() {
        push_node_record(
            &mut node_records,
            node,
            &mut pool,
            detailed,
            asset_dir,
            &masks[index],
            stops.ranges[index],
        );
    }

    let mut name_records = Vec::with_capacity(nodes.len() * 4);
    for node in nodes {
        let offset = pool.offset(Some(node.name.as_str()));
        push_u32(&mut name_records, offset);
    }

    let mut input_records = Vec::new();
    for (index, node) in nodes.iter().enumerate() {
        let Some(input) = &node.input else {
            continue;
        };
        push_i32(&mut input_records, index as i32);
        let value = pool.offset(Some(input.value.as_str()));
        push_u32(&mut input_records, value);
        let placeholder = pool.offset(Some(input.placeholder.as_str()));
        push_u32(&mut input_records, placeholder);
        push_i32(&mut input_records, input.max_length as i32);
        push_i32(&mut input_records, i32::from(input.password));
    }

    // Blob v6: compact optional `states` section. Only nodes with at least one
    // non-default state carry a record; each record is a node header (8 bytes)
    // followed by one 16-byte entry per present state.
    let mut state_records = Vec::new();
    for (index, node) in nodes.iter().enumerate() {
        if node.states.is_empty() && node.initial_state == 0 {
            continue;
        }
        let entries: Vec<(u8, &crate::style::state::StateStyle)> = node
            .states
            .entries()
            .into_iter()
            .filter_map(|(_, code, state)| state.as_ref().map(|state| (code, state)))
            .collect();
        push_i32(&mut state_records, index as i32);
        state_records.push(entries.len() as u8);
        // Reserved[0] is the initial runtime state mask (`disabled` from HTML).
        state_records.push(node.initial_state);
        state_records.extend_from_slice(&[0, 0]);
        for (code, state) in entries {
            state_records.push(code);
            let mut present = 0u8;
            if state.background.is_some() {
                present |= STATE_FIELD_BACKGROUND;
            }
            if state.text.is_some() {
                present |= STATE_FIELD_TEXT;
            }
            if state.border.is_some() {
                present |= STATE_FIELD_BORDER;
            }
            if state.font_weight.is_some() {
                present |= STATE_FIELD_FONT_WEIGHT;
            }
            state_records.push(present);
            let weight = state.font_weight.unwrap_or(0);
            state_records.extend_from_slice(&(weight as u16).to_le_bytes());
            push_u32(&mut state_records, argb(state.background.as_deref()));
            push_u32(&mut state_records, argb(state.text.as_deref()));
            push_u32(&mut state_records, argb(state.border.as_deref()));
        }
    }

    // Blob v6: optional `text_extras` records, 8 bytes each. Only text nodes
    // with a nonzero flag byte carry one.
    let mut text_extras = Vec::new();
    for (index, node) in nodes.iter().enumerate() {
        let flags = node.text_flags & TEXT_FLAG_ELLIPSIS;
        if flags == 0 {
            continue;
        }
        push_i32(&mut text_extras, index as i32);
        text_extras.push(flags);
        text_extras.extend_from_slice(&[0, 0, 0]);
    }

    // Blob v7: optional `media` section, one 16-byte record per video node in
    // strictly increasing node order. The section is absent when no node is a
    // video. `src` is 0 for the host-bound player node (no source yet) and a
    // non-empty local path otherwise; `poster` is 0 when the attribute is
    // absent.
    let mut media_records = Vec::new();
    for (index, node) in nodes.iter().enumerate() {
        let Some(media) = &node.media else {
            continue;
        };
        debug_assert_eq!(node.kind, KIND_VIDEO);
        push_i32(&mut media_records, index as i32);
        let src = pool.offset(Some(media.src.as_str()));
        let poster = pool.offset(media.poster.as_deref());
        push_u32(&mut media_records, src);
        push_u32(&mut media_records, poster);
        media_records.push(media.flags & MEDIA_FLAG_ALL);
        media_records.push(media.preload.min(2));
        media_records.extend_from_slice(&[0, 0]);
    }

    // Blob v8 CLASSES: sorted by name, ids 1..N.
    let mut class_records = Vec::with_capacity(table.classes.len() * 8);
    for entry in &table.classes {
        push_u32(&mut class_records, pool.offset(Some(entry.name.as_str())));
        push_u32(&mut class_records, entry.id);
    }

    // Blob v8 RULES: header, rule records, then the shared declaration array.
    let mut rule_records =
        Vec::with_capacity(16 + table.rules.len() * 12 + table.decls.len() * 12);
    push_u32(&mut rule_records, table.rules.len() as u32);
    push_u32(&mut rule_records, table.decls.len() as u32);
    push_u32(&mut rule_records, 0);
    push_u32(&mut rule_records, 0);
    for rule in &table.rules {
        push_u32(&mut rule_records, rule.class_id);
        push_u32(&mut rule_records, rule.decl_offset);
        push_u16(&mut rule_records, rule.decl_count);
        push_u16(&mut rule_records, rule.specificity);
    }
    for declaration in &table.decls {
        push_u16(&mut rule_records, declaration.property);
        push_u16(&mut rule_records, declaration.flags);
        let value_a = if declaration.property == PROP_FONT_FAMILY {
            pool.offset(Some(declaration.text.as_str()))
        } else {
            declaration.value_a
        };
        push_u32(&mut rule_records, value_a);
        push_u32(&mut rule_records, declaration.value_b);
        // Blob v10: token reference (0 = the value was resolved at compile
        // time and no later `wn_app_set_token` needs to revisit it).
        push_u32(&mut rule_records, declaration.token_id);
    }

    // Blob v8 TOKENS: global custom properties, sorted by name.
    let mut token_records = Vec::with_capacity(table.tokens.len() * 8);
    for token in &table.tokens {
        push_u32(&mut token_records, pool.offset(Some(token.name.as_str())));
        push_u32(&mut token_records, pool.offset(Some(token.value.as_str())));
    }

    let mut sections: Vec<(u32, Vec<u8>)> = vec![
        (SECTION_NODES, node_records),
        (SECTION_NAMES, name_records),
        (SECTION_STRINGS, pool.data),
    ];
    if !input_records.is_empty() {
        sections.push((SECTION_INPUTS, input_records));
    }
    if !state_records.is_empty() {
        sections.push((SECTION_STATES, state_records));
    }
    if !text_extras.is_empty() {
        sections.push((SECTION_TEXT_EXTRAS, text_extras));
    }
    if !media_records.is_empty() {
        sections.push((SECTION_MEDIA, media_records));
    }
    if !stops.data.is_empty() {
        sections.push((SECTION_STOPS, stops.data));
    }
    sections.push((SECTION_CLASSES, class_records));
    sections.push((SECTION_RULES, rule_records));
    sections.push((SECTION_TOKENS, token_records));

    let table_size = BLOB_HEADER_SIZE + sections.len() * BLOB_SECTION_SIZE;
    let mut offset = (table_size + 7) & !7;
    let mut table = Vec::with_capacity(sections.len() * BLOB_SECTION_SIZE);
    let mut payload = Vec::new();
    for (section_id, data) in &sections {
        push_u32(&mut table, *section_id);
        push_u32(&mut table, offset as u32);
        push_u32(&mut table, data.len() as u32);
        push_u32(&mut table, 0);
        payload.extend_from_slice(data);
        offset += data.len();
        let padding = (8 - (offset & 7)) & 7;
        payload.resize(payload.len() + padding, 0);
        offset += padding;
    }

    let mut file = Vec::with_capacity(offset);
    push_u32(&mut file, BLOB_MAGIC);
    push_u32(&mut file, BLOB_VERSION);
    push_u32(&mut file, sections.len() as u32);
    push_u32(&mut file, offset as u32);
    push_u32(&mut file, nodes.len() as u32);
    push_u32(&mut file, viewport.0);
    push_u32(&mut file, viewport.1);
    push_u32(&mut file, 0);
    file.extend_from_slice(&table);
    file.extend_from_slice(&payload);

    if let Some(parent) = path.parent() {
        if !parent.as_os_str().is_empty() {
            fs::create_dir_all(parent).map_err(|err| format!("{}: {err}", parent.display()))?;
        }
    }
    fs::write(path, file).map_err(|err| format!("{}: {err}", path.display()))
}

#[cfg(test)]
mod tests {
    use super::font_weight_code;
    use std::path::Path;

    #[test]
    fn class_mask_is_written_for_the_dom_classes() {
        let tree = crate::build_tree(
            "<html><body><div class='beta alpha'></div></body></html>",
            Path::new("."),
            (200, 100),
        )
        .expect("tree");
        assert_eq!(tree.classes.class_id("alpha"), Some(1));
        assert_eq!(tree.classes.class_id("beta"), Some(2));
        let dir = std::env::temp_dir().join(format!("wn-class-mask-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let blob_path = dir.join("app.wnui");
        tree.write_blob(&blob_path).unwrap();
        let bytes = std::fs::read(&blob_path).unwrap();
        let section_count =
            u32::from_le_bytes(bytes[8..12].try_into().unwrap()) as usize;
        let mut nodes_offset = None;
        for index in 0..section_count {
            let entry = 32 + index * 16;
            let id = u32::from_le_bytes(bytes[entry..entry + 4].try_into().unwrap());
            if id == 1 {
                nodes_offset = Some(
                    u32::from_le_bytes(bytes[entry + 4..entry + 8].try_into().unwrap()) as usize,
                );
            }
        }
        let nodes_offset = nodes_offset.expect("node section");
        let node_record = super::NODE_RECORD_SIZE;
        let mask_offset = 252usize;
        let mask = |node: usize| {
            let base = nodes_offset + node * node_record + mask_offset;
            u32::from_le_bytes(bytes[base..base + 4].try_into().unwrap())
        };
        assert_eq!(mask(0), 0, "body carries no class");
        assert_eq!(mask(1), 0b11, "div carries alpha and beta");
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn font_weight_code_keeps_every_css_weight() {
        for weight in [100, 300, 400, 500, 600, 700, 800, 900] {
            assert_eq!(font_weight_code(&weight.to_string()), weight);
        }
        assert_eq!(font_weight_code("normal"), 400);
        assert_eq!(font_weight_code("bold"), 700);
        // Out-of-range/direct callers still land on the int32 contract range.
        assert_eq!(font_weight_code("1000"), 900);
        assert_eq!(font_weight_code("bogus"), 400);
    }
}
