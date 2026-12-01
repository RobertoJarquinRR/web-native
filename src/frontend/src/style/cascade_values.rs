//! Length, keyword and shorthand resolution used by the cascade.
//!
//! Split out of `cascade.rs` (which sat on its reviewed file-size ceiling) so
//! the blob v10 format work can add `aspect-ratio` and gradients without
//! raising it. The helpers are the same code, only visible to the style
//! module: they turn already-cascaded raw declarations into computed numbers.

use std::collections::HashMap;

use crate::style::calc::parse_calc;
use crate::style::color::{length, percentage};
use crate::style::style_ext::{
    parse_number, parse_rel_length, resolve_border_side, LengthCtx, RelLength, Unit,
};

/// Side order shared with the cascade (top, right, bottom, left).
pub(crate) const SIDES: [&str; 4] = ["top", "right", "bottom", "left"];

pub(crate) fn resolve_side(
    raw: &HashMap<String, String>,
    side: &str,
    ctx: &LengthCtx,
    color: &str,
) -> crate::style::style_ext::BorderSide {
    resolve_border_side(
        raw.get(&format!("border-{side}-width")),
        raw.get(&format!("border-{side}-style")),
        raw.get(&format!("border-{side}-color")),
        ctx,
        color,
    )
}

/// One box-property declaration split into the blob's three length lanes.
///
/// A plain value fills a single lane; `calc()` (blob v10) can fill several
/// and sets `calc`, which the emitters use to write the sum flag.
#[derive(Debug, Clone, Copy)]
pub(crate) struct BoxLength {
    /// Px coefficient. Negative only for a calc() sum (used-value clamps).
    pub(crate) px: Option<f64>,
    /// Percentage coefficient (`30%` -> 30.0; 0 = no percentage).
    pub(crate) pct: f64,
    /// Single relative-unit term (em/rem/vh/vw), kept declared.
    pub(crate) rel: Option<RelLength>,
    /// The lanes are a calc() sum and must be read as one.
    pub(crate) calc: bool,
}

impl BoxLength {
    fn none() -> Self {
        BoxLength {
            px: None,
            pct: 0.0,
            rel: None,
            calc: false,
        }
    }

    pub(crate) fn is_declared(&self) -> bool {
        self.px.is_some() || self.pct != 0.0 || self.rel.is_some()
    }

    /// Px lane with the relative term folded at build time. Properties whose
    /// blob lane is px-only (margin, padding, gap, ...) use this; a pure
    /// percentage has no px lane and returns `None`, like before calc().
    pub(crate) fn flat_px(&self, ctx: &LengthCtx) -> Option<f64> {
        let rel = self.rel.map(|rel| ctx.resolve(rel));
        if self.px.is_none() && rel.is_none() {
            return None;
        }
        Some(self.px.unwrap_or(0.0) + rel.unwrap_or(0.0))
    }

    /// `(px, pct, rel, sum)` as one `WnBlobBoxLength` stores it. A plain
    /// relative declaration keeps its compile-time px fallback; a sum keeps
    /// the raw px term (the runtime adds every lane).
    pub(crate) fn box_parts(&self, ctx: &LengthCtx) -> (Option<f64>, f64, Option<RelLength>, bool) {
        if !self.is_declared() {
            return (None, 0.0, None, false);
        }
        if self.calc {
            return (Some(self.px.unwrap_or(0.0)), self.pct, self.rel, true);
        }
        if self.pct != 0.0 {
            return (None, self.pct, None, false);
        }
        if let Some(rel) = self.rel {
            return (Some(ctx.resolve(rel)), 0.0, Some(rel), false);
        }
        // A plain negative declaration keeps its historical bytes (the loader
        // rejects it); a calc() negative result carries the sum flag instead.
        (self.px, 0.0, None, false)
    }

    /// `(px, pct, sum)` for the two-lane width/height fields. The relative
    /// term is folded into px: the node record has no relative lane.
    pub(crate) fn size_parts(&self, ctx: &LengthCtx) -> (Option<f64>, f64, bool) {
        let px = self.flat_px(ctx);
        if self.pct != 0.0 {
            let offset = px.filter(|value| *value != 0.0);
            return (offset, self.pct, self.calc && offset.is_some());
        }
        // Only a calc() result clamps at 0 here; a plain negative declaration
        // keeps its bytes and the layout's historical auto behaviour.
        let px = px.map(|value| if self.calc { value.max(0.0) } else { value });
        (px, 0.0, false)
    }
}

/// Resolves a box property into the blob's lanes.
///
/// - `30%` -> px None, pct 30 (the v1 contract keeps the percentage).
/// - `2em` -> rel 2em (px is folded by the caller's `flat_px`).
/// - `12px`/`12` -> px 12.
/// - `calc(100% - 32px)` -> px -32, pct 100, `calc`.
/// - `auto`/`none`/unknown/invalid calc -> undeclared.
pub(crate) fn resolve_box_length(value: Option<&String>) -> BoxLength {
    let Some(raw) = value else {
        return BoxLength::none();
    };
    let text = raw.trim();
    if text.is_empty() || text.eq_ignore_ascii_case("auto") || text.eq_ignore_ascii_case("none") {
        return BoxLength::none();
    }
    if let Some(parsed) = parse_calc(text) {
        return match parsed {
            Ok(calc) => BoxLength {
                px: Some(calc.px),
                pct: calc.pct,
                rel: calc.rel,
                // A negative px-only result also needs the flag: the record
                // rejects a negative value otherwise (the used value clamps
                // to 0, as CSS).
                calc: calc.lanes() >= 2 || calc.px < 0.0,
            },
            Err(_) => BoxLength::none(),
        };
    }
    if text.ends_with('%') {
        return BoxLength {
            px: None,
            pct: percentage(Some(text)),
            rel: None,
            calc: false,
        };
    }
    if let Some(px) = length(Some(text)) {
        return BoxLength {
            px: Some(px),
            pct: 0.0,
            rel: None,
            calc: false,
        };
    }
    if let Some(rel) = parse_rel_length(text) {
        return BoxLength {
            px: None,
            pct: 0.0,
            rel: Some(rel),
            calc: false,
        };
    }
    BoxLength::none()
}

/// CSS `font-weight`: `normal | bold | <integer 100..=900>`.
///
/// CSS `font-weight` is inherited. A declaration outside the grammar or range
/// is invalid: `offer` drops it before winner selection, exactly like CSS's
/// parse step. The earlier valid declaration therefore still wins; with no
/// valid declaration the node keeps the inherited computed weight
/// (`parent_font_weight`). `subset` reports the value instead of letting it
/// disappear.
pub(crate) fn parse_font_weight(value: &str) -> Option<i32> {
    let text = value.trim();
    if text.eq_ignore_ascii_case("normal") {
        return Some(400);
    }
    if text.eq_ignore_ascii_case("bold") {
        return Some(700);
    }
    // Integers only: the blob field is int32 and DirectWrite weights are
    // integral, so `450.5`/`450px` are diagnosed instead of silently rounded.
    let integer = parse_css_integer(text)?;
    if (100..=900).contains(&integer) {
        Some(integer as i32)
    } else {
        None
    }
}

/// `auto | <integer>` -> `Some(value)` or `None` (auto/invalid).
///
/// CSS requires an integer (no fraction, no unit). The blob stores int32 with
/// `INT32_MIN` reserved for `auto`, so that one explicit value is rejected.
pub(crate) fn parse_z_index(value: &str) -> Option<i32> {
    let text = value.trim();
    if text.is_empty() || text.eq_ignore_ascii_case("auto") {
        return None;
    }
    let integer = parse_css_integer(text)?;
    if integer == i64::from(i32::MIN) {
        return None;
    }
    i32::try_from(integer).ok()
}

/// Optional sign followed by one or more ASCII digits. No exponent or unit.
pub(crate) fn parse_css_integer(text: &str) -> Option<i64> {
    let mut chars = text.chars();
    let first = chars.next()?;
    let digits = match first {
        '+' | '-' => chars.as_str(),
        _ => text,
    };
    if digits.is_empty() || !digits.bytes().all(|byte| byte.is_ascii_digit()) {
        return None;
    }
    text.parse::<i64>().ok()
}

/// `top`/`right`/`bottom`/`left` -> `(values, mask)`.
///
/// Bit `i` means side `i` (top,right,bottom,left) is declared; bit `4+i` means
/// that value is a percentage. Percentages stay as numbers: the runtime
/// resolves them against the containing block, never the frontend. Values the
/// cascade cannot parse are treated as `auto` (the subset reports them).
pub(crate) fn resolve_insets(raw: &HashMap<String, String>) -> ([f64; 4], u32) {
    let mut inset = [0.0f64; 4];
    let mut mask = 0u32;
    for (index, side) in SIDES.iter().enumerate() {
        let Some(value) = raw.get(*side) else {
            continue;
        };
        let text = value.trim();
        if text.is_empty() || text.eq_ignore_ascii_case("auto") {
            continue;
        }
        if let Some(parsed) = parse_calc(text) {
            // Blob v10: the inset lane stores px or a percentage, never both
            // and never a relative unit; a mixed or relative calc has no lane
            // and leaves the side at auto (the subset diagnoses it).
            if let Ok(calc) = parsed {
                let px = calc.px;
                if calc.rel.is_some() || (calc.pct != 0.0 && px != 0.0) {
                    continue;
                }
                if calc.pct != 0.0 {
                    inset[index] = calc.pct;
                    mask |= 1 << index;
                    mask |= 1 << (4 + index);
                } else {
                    inset[index] = px;
                    mask |= 1 << index;
                }
            }
            continue;
        }
        if let Some(number) = text.strip_suffix('%') {
            if let Some(percent) = parse_number(number) {
                inset[index] = percent;
                mask |= 1 << index;
                mask |= 1 << (4 + index);
            }
            continue;
        }
        if let Some(px) = length(Some(text)) {
            inset[index] = px;
            mask |= 1 << index;
        }
        // `em`/`rem`/`vh`/`vw` are not part of this lane: the subset reports
        // them and the cascade leaves the side at `auto`.
    }
    (inset, mask)
}

/// Computed `font-size`: px/number, `em` (parent), `rem` (root) or `%` (parent).
pub(crate) fn resolve_font_size(
    value: &str,
    parent: f64,
    root: f64,
    viewport: (f64, f64),
) -> Option<f64> {
    let text = value.trim().to_ascii_lowercase();
    if text.is_empty() {
        return None;
    }
    if let Some(parsed) = parse_calc(&text) {
        // CSS font-size: em/% use the parent, rem the root, vh/vw the viewport.
        let calc = parsed.ok()?;
        let mut px = calc.px + calc.pct * parent / 100.0;
        if let Some(rel) = calc.rel {
            px += match rel.unit {
                Unit::Em => rel.value * parent,
                Unit::Rem => rel.value * root,
                Unit::Vh => rel.value * viewport.1 / 100.0,
                Unit::Vw => rel.value * viewport.0 / 100.0,
                Unit::Px => rel.value,
            };
        }
        return Some(px.max(0.0));
    }
    if let Some(px) = length(Some(&text)) {
        return Some(px);
    }
    if let Some(number) = text.strip_suffix('%') {
        return parse_number(number).map(|value| parent * value / 100.0);
    }
    if let Some(number) = text.strip_suffix("rem") {
        return parse_number(number).map(|value| root * value);
    }
    if let Some(number) = text.strip_suffix("em") {
        return parse_number(number).map(|value| parent * value);
    }
    None
}

pub(crate) fn keyword(raw: &HashMap<String, String>, name: &str, default: &str) -> String {
    match raw.get(name) {
        Some(value) if !value.is_empty() => value.trim().to_ascii_lowercase(),
        _ => default.to_string(),
    }
}

/// `line-height: normal | <px> | <number> | <percentage>` -> px.
///
/// `normal` (or an unrecognized value) returns 0.0: the runtime then uses the
/// font's `ascender + descender`. A unitless number is a multiple of the
/// computed `font-size` (CSS), even though the subset only accepts px|normal.
pub(crate) fn resolve_line_height(value: Option<&String>, font_size: f64, root_font_size: f64) -> f64 {
    let Some(raw) = value else { return 0.0 };
    let text = raw.trim().to_ascii_lowercase();
    if text.is_empty() || text == "normal" {
        return 0.0;
    }
    // `24px` is absolute px; a bare number multiplies the font-size.
    if text.ends_with("px") {
        return match length(Some(&text)) {
            Some(px) if px > 0.0 => px,
            _ => 0.0,
        };
    }
    if let Some(number) = text.strip_suffix('%') {
        return parse_number(number)
            .map(|value| (font_size * value / 100.0).max(0.0))
            .unwrap_or(0.0);
    }
    if let Some((number, rest)) = parse_number_unitless(&text) {
        if rest.is_empty() {
            return (font_size * number).max(0.0);
        }
    }
    if let Some(px) = length(Some(&text)) {
        // Any other absolute length that `length` accepts.
        return if px > 0.0 { px } else { 0.0 };
    }
    // `1.5em`/`2rem`: a length relative to the node's computed font-size.
    if let Some(rel) = parse_rel_length(&text) {
        let ctx = LengthCtx {
            font_size,
            root_font_size,
            viewport_width: 0.0,
            viewport_height: 0.0,
        };
        return ctx.resolve(rel).max(0.0);
    }
    0.0
}

/// Unitless CSS number (accepts sign and decimals).
pub(crate) fn parse_number_unitless(text: &str) -> Option<(f64, &str)> {
    let trimmed = text.trim();
    if trimmed.is_empty() {
        return None;
    }
    let mut end = 0usize;
    let bytes = trimmed.as_bytes();
    if bytes[0] == b'+' || bytes[0] == b'-' {
        end = 1;
    }
    let mut digits = 0usize;
    while end < bytes.len() && bytes[end].is_ascii_digit() {
        end += 1;
        digits += 1;
    }
    if end < bytes.len() && bytes[end] == b'.' {
        end += 1;
        while end < bytes.len() && bytes[end].is_ascii_digit() {
            end += 1;
            digits += 1;
        }
    }
    if digits == 0 {
        return None;
    }
    let value = trimmed[..end].parse::<f64>().ok()?;
    Some((value, &trimmed[end..]))
}

/// `flex-grow`, `flex-shrink` and `flex-basis` (px; -1 = auto), including the
/// `flex: <grow> [<shrink>] [<basis>]` shorthand.
pub(crate) fn resolve_flex(raw: &HashMap<String, String>) -> (f64, f64, f64) {
    let mut grow = raw
        .get("flex-grow")
        .and_then(|v| v.trim().parse::<f64>().ok())
        .unwrap_or(0.0);
    let mut shrink = raw
        .get("flex-shrink")
        .and_then(|v| v.trim().parse::<f64>().ok())
        .unwrap_or(1.0);
    let mut basis = flex_basis_px(raw.get("flex-basis")).unwrap_or(-1.0);

    if let Some(value) = raw.get("flex") {
        let text = value.trim();
        if !text.is_empty() && !text.eq_ignore_ascii_case("none") {
            let mut parts = text.split_whitespace();
            if let Some(first) = parts.next() {
                if let Some(number) = first.parse::<f64>().ok() {
                    grow = number;
                    // `flex: <grow>` alone means basis 0 (CSS one-value form).
                    basis = 0.0;
                    if let Some(second) = parts.next() {
                        if let Some(number) = second.parse::<f64>().ok() {
                            shrink = number;
                            if let Some(third) = parts.next() {
                                basis = flex_basis_px(Some(&third.to_string())).unwrap_or(basis);
                            }
                        } else {
                            basis = flex_basis_px(Some(&second.to_string())).unwrap_or(basis);
                        }
                    }
                } else {
                    basis = flex_basis_px(Some(&first.to_string())).unwrap_or(basis);
                }
            }
        }
    }
    (grow.max(0.0), shrink.max(0.0), basis)
}

pub(crate) fn flex_basis_px(value: Option<&String>) -> Option<f64> {
    let text = value?.trim();
    if text.is_empty() || text.eq_ignore_ascii_case("auto") {
        return None;
    }
    let (number, unit) = parse_number_unitless(text)?;
    let unit = unit.trim().to_ascii_lowercase();
    if unit.is_empty() || unit == "px" {
        Some(number)
    } else {
        None
    }
}

/// Normalized keyword if it belongs to `allowed`; otherwise `None`.
pub(crate) fn keyword_value(value: Option<&String>, allowed: &[&str]) -> Option<String> {
    let keyword = value?.trim().to_ascii_lowercase();
    if allowed.contains(&keyword.as_str()) {
        Some(keyword)
    } else {
        None
    }
}

/// `aspect-ratio: <ratio> | <ratio> / <ratio> | auto`.
///
/// The blob stores a single `width / height` number; `auto` and invalid
/// declarations (zero, negative, non-numeric) leave the field undeclared.
pub(crate) fn parse_aspect_ratio(value: &str) -> Option<f64> {
    let text = value.trim();
    if text.is_empty() || text.eq_ignore_ascii_case("auto") {
        return None;
    }
    let (width, height) = match text.split_once('/') {
        Some((width, height)) => (width.trim(), height.trim()),
        None => (text, "1"),
    };
    let width = parse_number(width)?;
    let height = parse_number(height)?;
    if !width.is_finite() || !height.is_finite() || width <= 0.0 || height <= 0.0 {
        return None;
    }
    Some(width / height)
}
