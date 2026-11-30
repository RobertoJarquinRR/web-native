//! Code/value helpers shared by the pre-layout tree builder.
//!
//! Kept out of ui_tree.rs so the v8 class plumbing does not grow that file past
//! its size ceiling; the helpers are a direct extraction, no behaviour change.

use crate::parse::dom::Node;

/// Hard cap of the edit buffer; the HTML maxlength may be lower.
pub(crate) const INPUT_MAX_BYTES: usize = 255;

pub(crate) fn justify_code(name: &str) -> u32 {
    match name {
        "flex-start" | "start" | "normal" => 0,
        "center" => 1,
        "flex-end" | "end" => 2,
        "space-between" => 3,
        _ => 0,
    }
}

pub(crate) fn align_code(name: &str) -> u32 {
    match name {
        "flex-start" | "start" | "normal" => 0,
        "center" => 1,
        "flex-end" | "end" => 2,
        "stretch" => 3,
        // The oracle uses `ALIGN.get(..., 3)`: unknown means stretch.
        _ => 3,
    }
}

pub(crate) fn wrap_code(name: &str) -> u32 {
    if name == "wrap" || name == "wrap-reverse" {
        1
    } else {
        0
    }
}

pub(crate) fn normalize_text(text: &str) -> String {
    text.split_whitespace().collect::<Vec<_>>().join(" ")
}

/// `<input type="text">` is the only v3 input widget. Without `type` it is
/// assumed to be `text` (like the browser); any other type is out of scope.
pub(crate) fn input_type_is_text(node: &Node) -> bool {
    match node.attr("type") {
        None => true,
        Some(value) => {
            let kind = value.trim();
            kind.is_empty() || kind.eq_ignore_ascii_case("text")
        }
    }
}

/// `maxlength` -> 0 (no limit) or 1..=255. Invalid values are ignored.
pub(crate) fn input_max_length(value: Option<&str>) -> u32 {
    value
        .and_then(|text| text.trim().parse::<u32>().ok())
        .map(|limit| limit.min(INPUT_MAX_BYTES as u32))
        .unwrap_or(0)
}

/// Printable ASCII only (32..126), without trimming words or normalizing
/// spaces. `limit == 0` does not truncate; the rest is dropped.
pub(crate) fn sanitize_input_text(text: &str, limit: u32) -> String {
    let max = if limit == 0 {
        INPUT_MAX_BYTES
    } else {
        (limit as usize).min(INPUT_MAX_BYTES)
    };
    text.chars()
        .filter(|ch| ch.is_ascii() && (32..=126).contains(&(*ch as u32)))
        .take(max)
        .collect()
}

/// Blob v7 media flags from the boolean HTML attributes. Presence (even an
/// empty value) is what matters, like a browser boolean attribute.
pub(crate) fn video_flags(node: &Node) -> u8 {
    let mut flags = 0u8;
    if node.attr("controls").is_some() {
        flags |= 0x01;
    }
    if node.attr("autoplay").is_some() {
        flags |= 0x02;
    }
    if node.attr("loop").is_some() {
        flags |= 0x04;
    }
    if node.attr("muted").is_some() {
        flags |= 0x08;
    }
    flags
}

/// `preload`: none=0, metadata=1 (default), auto=2. Unknown values fall back to
/// metadata; the subset diagnostic reports them.
pub(crate) fn video_preload(node: &Node) -> u8 {
    match node.attr("preload") {
        Some(value) if value.trim().eq_ignore_ascii_case("none") => 0,
        Some(value) if value.trim().eq_ignore_ascii_case("auto") => 2,
        _ => 1,
    }
}

/// A `<video>` is always a replaced element (kind 6). It may omit `src`: the
/// blob then carries `src = 0`, the host-bound player node documented in
/// docs/media-v1.md §2.2. A non-empty local `src` is still resolved here.
pub(crate) fn video_source(node: &Node) -> Option<&str> {
    if node.tag != "video" {
        return None;
    }
    node.attr("src")
        .map(str::trim)
        .filter(|value| !value.is_empty())
}

