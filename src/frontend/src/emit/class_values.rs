//! Interpretation of the class-rule declarations for blob v8.
//!
//! Values are converted here, not stored as text: colors become ARGB, lengths a
//! number plus a unit flag, enums a numeric code. Relative units are kept as
//! declared so the runtime can resolve them against the node's font-size, the
//! root font-size or the viewport; nothing is baked against a synthetic
//! context.

use crate::style::cascade::parse_font_weight;
use crate::style::color::{argb, color_with_alpha, length, parse_color};
use crate::style::grid::{parse_grid_auto_rows, parse_grid_template_columns};
use crate::style::style_ext::{
    parse_number, parse_rel_length, split_commas, split_components, RelLength, Unit,
};

use super::class_table::ClassDecl;

// Property ids. These numbers are the blob contract; append, never renumber.
const PROP_BACKGROUND: u16 = 1;
const PROP_COLOR: u16 = 2;
const PROP_BORDER_TOP_COLOR: u16 = 3;
const PROP_BORDER_RIGHT_COLOR: u16 = 4;
const PROP_BORDER_BOTTOM_COLOR: u16 = 5;
const PROP_BORDER_LEFT_COLOR: u16 = 6;
const PROP_BORDER_TOP_WIDTH: u16 = 7;
const PROP_BORDER_RIGHT_WIDTH: u16 = 8;
const PROP_BORDER_BOTTOM_WIDTH: u16 = 9;
const PROP_BORDER_LEFT_WIDTH: u16 = 10;
const PROP_BORDER_TOP_STYLE: u16 = 11;
const PROP_BORDER_RIGHT_STYLE: u16 = 12;
const PROP_BORDER_BOTTOM_STYLE: u16 = 13;
const PROP_BORDER_LEFT_STYLE: u16 = 14;
const PROP_BORDER_RADIUS: u16 = 15;
const PROP_MARGIN_TOP: u16 = 16;
const PROP_MARGIN_RIGHT: u16 = 17;
const PROP_MARGIN_BOTTOM: u16 = 18;
const PROP_MARGIN_LEFT: u16 = 19;
const PROP_PADDING_TOP: u16 = 20;
const PROP_PADDING_RIGHT: u16 = 21;
const PROP_PADDING_BOTTOM: u16 = 22;
const PROP_PADDING_LEFT: u16 = 23;
const PROP_WIDTH: u16 = 24;
const PROP_HEIGHT: u16 = 25;
const PROP_GAP: u16 = 26;
const PROP_ROW_GAP: u16 = 27;
const PROP_COLUMN_GAP: u16 = 28;
const PROP_DISPLAY: u16 = 29;
const PROP_FLEX_DIRECTION: u16 = 30;
const PROP_JUSTIFY_CONTENT: u16 = 31;
const PROP_ALIGN_ITEMS: u16 = 32;
const PROP_FLEX_WRAP: u16 = 33;
const PROP_OVERFLOW: u16 = 34;
const PROP_TEXT_OVERFLOW: u16 = 35;
const PROP_OBJECT_FIT: u16 = 36;
const PROP_TEXT_ALIGN: u16 = 37;
const PROP_LINE_HEIGHT: u16 = 38;
const PROP_BOX_SIZING: u16 = 39;
const PROP_OPACITY: u16 = 40;
const PROP_FLEX_GROW: u16 = 41;
const PROP_FLEX_SHRINK: u16 = 42;
const PROP_FLEX_BASIS: u16 = 43;
const PROP_FONT_SIZE: u16 = 44;
const PROP_FONT_WEIGHT: u16 = 45;
const PROP_FONT_FAMILY: u16 = 46;
const PROP_Z_INDEX: u16 = 47;
const PROP_TOP: u16 = 48;
const PROP_RIGHT: u16 = 49;
const PROP_BOTTOM: u16 = 50;
const PROP_LEFT: u16 = 51;
const PROP_GRID_COLUMNS: u16 = 52;
const PROP_GRID_AUTO_ROWS: u16 = 53;
const PROP_SHADOW_OFFSET: u16 = 54;
const PROP_SHADOW_SHAPE: u16 = 55;
const PROP_SHADOW_COLOR: u16 = 56;

// Declaration flags; must match wn_blob.h.
const UNIT_PX: u16 = 0;
const UNIT_EM: u16 = 1;
const UNIT_REM: u16 = 2;
const UNIT_VH: u16 = 3;
const UNIT_VW: u16 = 4;
const UNIT_PCT: u16 = 5;
const UNIT_NUMBER: u16 = 6;
const FLAG_AUTO: u16 = 0x0008;
const FLAG_NORMAL: u16 = 0x0010;
const FLAG_CURRENT: u16 = 0x0020;
const FLAG_IMPORTANT: u16 = 0x0040;
/// Blob v10: the declaration carries a token id (flag bit 7).
pub(crate) const FLAG_TOKEN: u16 = 0x0080;

fn decl(property: u16, flags: u16, value_a: u32, value_b: u32) -> ClassDecl {
    ClassDecl {
        property,
        flags,
        value_a,
        value_b,
        token_id: 0,
        text: String::new(),
    }
}

fn f32_bits(value: f64) -> u32 {
    (value as f32).to_bits()
}

fn flag(important: bool) -> u16 {
    if important {
        FLAG_IMPORTANT
    } else {
        0
    }
}

#[derive(Clone, Copy)]
struct LengthRules {
    auto_: bool,
    percent: bool,
    number: bool,
    units: bool,
}

fn length_rule(auto_: bool, percent: bool, number: bool, units: bool) -> LengthRules {
    LengthRules {
        auto_,
        percent,
        number,
        units,
    }
}

fn unit_code(unit: Unit) -> u16 {
    match unit {
        Unit::Px => UNIT_PX,
        Unit::Em => UNIT_EM,
        Unit::Rem => UNIT_REM,
        Unit::Vh => UNIT_VH,
        Unit::Vw => UNIT_VW,
    }
}

fn parse_length(text: &str, rules: LengthRules) -> Option<(u16, f64)> {
    let text = text.trim();
    if text.is_empty() {
        return None;
    }
    if rules.auto_ && text.eq_ignore_ascii_case("auto") {
        return Some((FLAG_AUTO, 0.0));
    }
    if rules.number {
        if let Some(number) = parse_number(text) {
            return Some((UNIT_NUMBER, number));
        }
    }
    if rules.percent {
        if let Some(number) = text.strip_suffix('%') {
            return parse_number(number).map(|value| (UNIT_PCT, value));
        }
    }
    if let Some(px) = length(Some(text)) {
        return Some((UNIT_PX, px));
    }
    if rules.units {
        let rel = parse_rel_length(text)?;
        return Some((unit_code(rel.unit), rel.value));
    }
    None
}

fn length_decls(property: u16, value: &str, rules: LengthRules, flags: u16) -> Vec<ClassDecl> {
    match parse_length(value, rules) {
        Some((unit, number)) => vec![decl(property, flags | unit, f32_bits(number), 0)],
        None => Vec::new(),
    }
}

fn color_decls(property: u16, value: &str, flags: u16, keep_alpha: bool) -> Vec<ClassDecl> {
    let parsed = if keep_alpha {
        color_with_alpha(Some(value))
    } else {
        parse_color(Some(value))
    };
    match parsed {
        Some(color) => vec![decl(property, flags, argb(Some(color.as_str())), 0)],
        None => {
            if keep_alpha {
                // currentColor and invalid values both resolve against the
                // node's computed color in the cascade.
                vec![decl(property, flags | FLAG_CURRENT, 0, 0)]
            } else {
                vec![decl(property, flags, 0, 0)]
            }
        }
    }
}

fn border_color_decls(property: u16, value: &str, flags: u16) -> Vec<ClassDecl> {
    let text = value.trim();
    if text.eq_ignore_ascii_case("currentcolor") {
        return vec![decl(property, flags | FLAG_CURRENT, 0, 0)];
    }
    color_decls(property, text, flags, true)
}

fn number_decls(property: u16, value: &str, flags: u16) -> Vec<ClassDecl> {
    match parse_number(value.trim()) {
        Some(number) => vec![decl(property, flags | UNIT_NUMBER, f32_bits(number), 0)],
        None => Vec::new(),
    }
}

fn enum_code(name: &str, value: &str) -> Option<u32> {
    let value = value.trim().to_ascii_lowercase();
    Some(match name {
        "display" => match value.as_str() {
            "block" => 0,
            "flex" => 1,
            "grid" => 2,
            "none" => 3,
            "inline" => 4,
            _ => return None,
        },
        "flex-direction" => match value.as_str() {
            "row" => 0,
            "column" => 1,
            _ => return None,
        },
        "justify-content" => match value.as_str() {
            "flex-start" | "start" | "normal" => 0,
            "center" => 1,
            "flex-end" | "end" => 2,
            "space-between" => 3,
            _ => return None,
        },
        "align-items" => match value.as_str() {
            "flex-start" | "start" | "normal" => 0,
            "center" => 1,
            "flex-end" | "end" => 2,
            "stretch" => 3,
            _ => return None,
        },
        "flex-wrap" => match value.as_str() {
            "nowrap" => 0,
            "wrap" | "wrap-reverse" => 1,
            _ => return None,
        },
        "overflow" => match value.as_str() {
            "visible" => 0,
            "hidden" => 1,
            "scroll" => 2,
            "auto" => 3,
            _ => return None,
        },
        "text-overflow" => match value.as_str() {
            "clip" => 0,
            "ellipsis" => 1,
            _ => return None,
        },
        "object-fit" => match value.as_str() {
            "fill" => 0,
            "cover" => 1,
            "contain" => 2,
            _ => return None,
        },
        "text-align" => match value.as_str() {
            "left" => 0,
            "center" => 1,
            "right" => 2,
            _ => return None,
        },
        "box-sizing" => match value.as_str() {
            "content-box" => 0,
            "border-box" => 1,
            _ => return None,
        },
        "border-top-style" | "border-right-style" | "border-bottom-style"
        | "border-left-style" => {
            // The subset only paints solid; every other value means none,
            // exactly like the cascade's resolve_border_side.
            if value.eq_ignore_ascii_case("solid") {
                1
            } else {
                0
            }
        }
        _ => return None,
    })
}

fn enum_decls(property: u16, name: &str, value: &str, flags: u16) -> Vec<ClassDecl> {
    match enum_code(name, value) {
        Some(code) => vec![decl(property, flags, code, 0)],
        None => Vec::new(),
    }
}

/// Uniform border-radius only: the blob carries a single radius, so a
/// per-corner declaration stays out of RULES instead of being approximated.
fn border_radius_decls(value: &str, flags: u16) -> Vec<ClassDecl> {
    let horizontal = value.split('/').next().unwrap_or(value);
    let components = split_components(horizontal);
    if components.is_empty() || components.len() > 4 {
        return Vec::new();
    }
    let mut lengths = Vec::with_capacity(components.len());
    for component in &components {
        let Some(rel) = parse_rel_length(component) else {
            return Vec::new();
        };
        lengths.push(rel);
    }
    if lengths.iter().any(|rel| *rel != lengths[0]) {
        return Vec::new();
    }
    let rel = lengths[0];
    vec![decl(
        PROP_BORDER_RADIUS,
        flags | unit_code(rel.unit),
        f32_bits(rel.value),
        0,
    )]
}

/// border-*-width: the CSS keywords map to the same px the cascade uses.
fn border_width_decls(property: u16, value: &str, flags: u16) -> Vec<ClassDecl> {
    let text = value.trim();
    match text.to_ascii_lowercase().as_str() {
        "thin" => return vec![decl(property, flags | UNIT_PX, f32_bits(1.0), 0)],
        "medium" => return vec![decl(property, flags | UNIT_PX, f32_bits(3.0), 0)],
        "thick" => return vec![decl(property, flags | UNIT_PX, f32_bits(5.0), 0)],
        _ => {}
    }
    length_decls(property, text, length_rule(false, false, false, true), flags)
}

/// The first non-inset box-shadow, when every length is absolute px. The
/// record pair covers offset (x, y) and shape (blur, spread); a shadow with
/// relative units stays out of RULES.
fn shadow_decls(value: &str, flags: u16) -> Vec<ClassDecl> {
    let text = value.trim();
    if text.is_empty() || text.eq_ignore_ascii_case("none") {
        return Vec::new();
    }
    let mut chosen: Option<(f64, f64, f64, f64, Option<u32>, bool)> = None;
    for part in split_commas(text) {
        let components = split_components(&part);
        let mut inset = false;
        let mut lengths: Vec<RelLength> = Vec::new();
        let mut color: Option<u32> = None;
        let mut current = false;
        let mut valid = true;
        for component in &components {
            if component.eq_ignore_ascii_case("inset") {
                if inset {
                    valid = false;
                }
                inset = true;
                continue;
            }
            if component.eq_ignore_ascii_case("currentcolor") {
                if color.is_some() || current {
                    valid = false;
                }
                current = true;
                continue;
            }
            if let Some(rel) = parse_rel_length(component) {
                lengths.push(rel);
                continue;
            }
            if let Some(parsed) = color_with_alpha(Some(component)) {
                if color.is_some() || current {
                    valid = false;
                }
                color = Some(argb(Some(parsed.as_str())));
                continue;
            }
            valid = false;
        }
        if !valid || lengths.len() < 2 || lengths.len() > 4 {
            return Vec::new();
        }
        if inset || chosen.is_some() {
            continue;
        }
        if lengths.iter().any(|rel| rel.unit != Unit::Px) {
            continue;
        }
        let blur = lengths.get(2).map(|rel| rel.value).unwrap_or(0.0);
        if blur < 0.0 {
            return Vec::new();
        }
        chosen = Some((
            lengths[0].value,
            lengths[1].value,
            blur,
            lengths.get(3).map(|rel| rel.value).unwrap_or(0.0),
            color,
            current,
        ));
    }
    let Some((x, y, blur, spread, color, current)) = chosen else {
        return Vec::new();
    };
    let mut out = vec![
        decl(PROP_SHADOW_OFFSET, flags, f32_bits(x), f32_bits(y)),
        decl(PROP_SHADOW_SHAPE, flags, f32_bits(blur), f32_bits(spread)),
    ];
    if current {
        out.push(decl(PROP_SHADOW_COLOR, flags | FLAG_CURRENT, 0, 0));
    } else {
        out.push(decl(
            PROP_SHADOW_COLOR,
            flags,
            color.unwrap_or(0xFF00_0000),
            0,
        ));
    }
    out
}

/// flex shorthand, mirroring cascade::resolve_flex: none is a no-op, one value
/// sets grow + basis 0, two set grow/shrink, three set all three.
fn flex_decls(value: &str, flags: u16) -> Vec<ClassDecl> {
    let text = value.trim();
    if text.is_empty() || text.eq_ignore_ascii_case("none") {
        return Vec::new();
    }
    let mut parts = text.split_whitespace();
    let Some(first) = parts.next() else {
        return Vec::new();
    };
    let Ok(grow) = first.parse::<f64>() else {
        return Vec::new();
    };
    let mut shrink = 1.0f64;
    let mut basis = 0.0f64;
    if let Some(second) = parts.next() {
        if let Ok(number) = second.parse::<f64>() {
            shrink = number;
            if let Some(third) = parts.next() {
                if let Some(px) = length(Some(third)) {
                    basis = px;
                } else if third.eq_ignore_ascii_case("auto") {
                    basis = -1.0;
                }
            }
        } else if let Some(px) = length(Some(second)) {
            basis = px;
        }
    }
    let mut out = vec![
        decl(PROP_FLEX_GROW, flags | UNIT_NUMBER, f32_bits(grow.max(0.0)), 0),
        decl(
            PROP_FLEX_SHRINK,
            flags | UNIT_NUMBER,
            f32_bits(shrink.max(0.0)),
            0,
        ),
    ];
    if basis < 0.0 {
        out.push(decl(PROP_FLEX_BASIS, flags | FLAG_AUTO, 0, 0));
    } else {
        out.push(decl(PROP_FLEX_BASIS, flags | UNIT_PX, f32_bits(basis), 0));
    }
    out
}

fn z_index_decls(value: &str, flags: u16) -> Vec<ClassDecl> {
    let text = value.trim();
    if text.eq_ignore_ascii_case("auto") {
        return vec![decl(PROP_Z_INDEX, flags | FLAG_AUTO, 0, 0)];
    }
    match text.parse::<i64>() {
        Ok(number) if number >= i64::from(i32::MIN) && number <= i64::from(i32::MAX) => {
            if number == i64::from(i32::MIN) {
                Vec::new()
            } else {
                vec![decl(PROP_Z_INDEX, flags, (number as i32) as u32, 0)]
            }
        }
        _ => Vec::new(),
    }
}

/// Interprets one longhand declaration into zero or more fixed-size records.
pub(crate) fn interpret(name: &str, value: &str, important: bool) -> Vec<ClassDecl> {
    let flags = flag(important);
    match name {
        "background" | "background-color" => color_decls(PROP_BACKGROUND, value, flags, false),
        "color" => {
            let mut out = color_decls(PROP_COLOR, value, flags, false);
            if let Some(declaration) = out.first_mut() {
                // The cascade defaults an unparsable color to black.
                if declaration.value_a == 0 {
                    declaration.value_a = 0xFF00_0000;
                }
            }
            out
        }
        "border-top-color" => border_color_decls(PROP_BORDER_TOP_COLOR, value, flags),
        "border-right-color" => border_color_decls(PROP_BORDER_RIGHT_COLOR, value, flags),
        "border-bottom-color" => border_color_decls(PROP_BORDER_BOTTOM_COLOR, value, flags),
        "border-left-color" => border_color_decls(PROP_BORDER_LEFT_COLOR, value, flags),
        "border-top-width" => border_width_decls(PROP_BORDER_TOP_WIDTH, value, flags),
        "border-right-width" => border_width_decls(PROP_BORDER_RIGHT_WIDTH, value, flags),
        "border-bottom-width" => border_width_decls(PROP_BORDER_BOTTOM_WIDTH, value, flags),
        "border-left-width" => border_width_decls(PROP_BORDER_LEFT_WIDTH, value, flags),
        "border-top-style" => enum_decls(PROP_BORDER_TOP_STYLE, name, value, flags),
        "border-right-style" => enum_decls(PROP_BORDER_RIGHT_STYLE, name, value, flags),
        "border-bottom-style" => enum_decls(PROP_BORDER_BOTTOM_STYLE, name, value, flags),
        "border-left-style" => enum_decls(PROP_BORDER_LEFT_STYLE, name, value, flags),
        "border-radius" => border_radius_decls(value, flags),
        "margin-top" => length_decls(
            PROP_MARGIN_TOP,
            value,
            length_rule(true, true, false, true),
            flags,
        ),
        "margin-right" => length_decls(
            PROP_MARGIN_RIGHT,
            value,
            length_rule(true, true, false, true),
            flags,
        ),
        "margin-bottom" => length_decls(
            PROP_MARGIN_BOTTOM,
            value,
            length_rule(true, true, false, true),
            flags,
        ),
        "margin-left" => length_decls(
            PROP_MARGIN_LEFT,
            value,
            length_rule(true, true, false, true),
            flags,
        ),
        "padding-top" => length_decls(
            PROP_PADDING_TOP,
            value,
            length_rule(false, true, false, true),
            flags,
        ),
        "padding-right" => length_decls(
            PROP_PADDING_RIGHT,
            value,
            length_rule(false, true, false, true),
            flags,
        ),
        "padding-bottom" => length_decls(
            PROP_PADDING_BOTTOM,
            value,
            length_rule(false, true, false, true),
            flags,
        ),
        "padding-left" => length_decls(
            PROP_PADDING_LEFT,
            value,
            length_rule(false, true, false, true),
            flags,
        ),
        "width" => length_decls(PROP_WIDTH, value, length_rule(true, true, false, true), flags),
        "height" => length_decls(PROP_HEIGHT, value, length_rule(true, true, false, true), flags),
        "gap" => length_decls(PROP_GAP, value, length_rule(false, true, false, true), flags),
        "row-gap" => length_decls(
            PROP_ROW_GAP,
            value,
            length_rule(false, true, false, true),
            flags,
        ),
        "column-gap" => length_decls(
            PROP_COLUMN_GAP,
            value,
            length_rule(false, true, false, true),
            flags,
        ),
        "display" => enum_decls(PROP_DISPLAY, name, value, flags),
        "flex-direction" => enum_decls(PROP_FLEX_DIRECTION, name, value, flags),
        "justify-content" => enum_decls(PROP_JUSTIFY_CONTENT, name, value, flags),
        "align-items" => enum_decls(PROP_ALIGN_ITEMS, name, value, flags),
        "flex-wrap" => enum_decls(PROP_FLEX_WRAP, name, value, flags),
        "overflow" => enum_decls(PROP_OVERFLOW, name, value, flags),
        "text-overflow" => enum_decls(PROP_TEXT_OVERFLOW, name, value, flags),
        "object-fit" => enum_decls(PROP_OBJECT_FIT, name, value, flags),
        "text-align" => enum_decls(PROP_TEXT_ALIGN, name, value, flags),
        "line-height" => {
            if value.trim().eq_ignore_ascii_case("normal") {
                vec![decl(PROP_LINE_HEIGHT, flags | FLAG_NORMAL, 0, 0)]
            } else {
                length_decls(
                    PROP_LINE_HEIGHT,
                    value,
                    length_rule(false, true, true, true),
                    flags,
                )
            }
        }
        "box-sizing" => enum_decls(PROP_BOX_SIZING, name, value, flags),
        "opacity" => number_decls(PROP_OPACITY, value, flags)
            .into_iter()
            .map(|mut declaration| {
                let value = f32::from_bits(declaration.value_a).clamp(0.0, 1.0);
                declaration.value_a = value.to_bits();
                declaration
            })
            .collect(),
        "flex-grow" => number_decls(PROP_FLEX_GROW, value, flags)
            .into_iter()
            .map(|mut declaration| {
                let value = f32::from_bits(declaration.value_a).max(0.0);
                declaration.value_a = value.to_bits();
                declaration
            })
            .collect(),
        "flex-shrink" => number_decls(PROP_FLEX_SHRINK, value, flags)
            .into_iter()
            .map(|mut declaration| {
                let value = f32::from_bits(declaration.value_a).max(0.0);
                declaration.value_a = value.to_bits();
                declaration
            })
            .collect(),
        "flex-basis" => {
            let text = value.trim();
            if text.eq_ignore_ascii_case("auto") {
                vec![decl(PROP_FLEX_BASIS, flags | FLAG_AUTO, 0, 0)]
            } else {
                length_decls(
                    PROP_FLEX_BASIS,
                    text,
                    length_rule(false, false, false, true),
                    flags,
                )
            }
        }
        "flex" => flex_decls(value, flags),
        "font-size" => length_decls(
            PROP_FONT_SIZE,
            value,
            length_rule(false, true, false, true),
            flags,
        ),
        "font-weight" => match parse_font_weight(value) {
            Some(weight) => vec![decl(PROP_FONT_WEIGHT, flags, weight as u32, 0)],
            None => Vec::new(),
        },
        "font-family" => {
            let text = value.trim();
            if text.is_empty() {
                Vec::new()
            } else {
                let mut declaration = decl(PROP_FONT_FAMILY, flags, 0, 0);
                declaration.text = text.to_string();
                vec![declaration]
            }
        }
        "z-index" => z_index_decls(value, flags),
        "top" => length_decls(PROP_TOP, value, length_rule(true, true, false, false), flags),
        "right" => length_decls(PROP_RIGHT, value, length_rule(true, true, false, false), flags),
        "bottom" => length_decls(
            PROP_BOTTOM,
            value,
            length_rule(true, true, false, false),
            flags,
        ),
        "left" => length_decls(PROP_LEFT, value, length_rule(true, true, false, false), flags),
        "grid-template-columns" => parse_grid_template_columns(value)
            .map(|grid| vec![decl(PROP_GRID_COLUMNS, flags, 1, f32_bits(grid.size_px))])
            .unwrap_or_default(),
        "grid-auto-rows" => match parse_grid_auto_rows(value) {
            Some(crate::style::grid::GridAutoRows::Px(px)) => vec![decl(
                PROP_GRID_AUTO_ROWS,
                flags | UNIT_PX,
                f32_bits(px.max(0.0)),
                0,
            )],
            Some(crate::style::grid::GridAutoRows::Auto) => {
                vec![decl(PROP_GRID_AUTO_ROWS, flags | FLAG_AUTO, 0, 0)]
            }
            None => Vec::new(),
        },
        "box-shadow" => shadow_decls(value, flags),
        _ => Vec::new(),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn lengths_and_units_are_interpreted() {
        let width = length_decls(PROP_WIDTH, "25%", length_rule(true, true, false, true), 0);
        assert_eq!(width[0].flags & 0x7, UNIT_PCT);
        assert_eq!(f32::from_bits(width[0].value_a), 25.0);
        let height = length_decls(PROP_HEIGHT, "2em", length_rule(true, true, false, true), 0);
        assert_eq!(height[0].flags & 0x7, UNIT_EM);
        assert_eq!(f32::from_bits(height[0].value_a), 2.0);
        let margin = length_decls(PROP_MARGIN_LEFT, "auto", length_rule(true, true, false, true), 0);
        assert_eq!(margin[0].flags & FLAG_AUTO, FLAG_AUTO);
        let gap = length_decls(PROP_GAP, "12px", length_rule(false, true, false, true), 0);
        assert_eq!(f32::from_bits(gap[0].value_a), 12.0);
    }

    #[test]
    fn font_family_travels_as_text_and_shorthands_are_values() {
        let family = interpret("font-family", "'Segoe UI'", false);
        assert_eq!(family.len(), 1);
        assert_eq!(family[0].text, "'Segoe UI'");
        let color = interpret("color", "#112233", false);
        assert_eq!(color[0].property, PROP_COLOR);
        assert_eq!(color[0].value_a, 0xFF11_2233);
        assert!(interpret("transition", "all 1s", false).is_empty());
    }

    #[test]
    fn flex_and_shadow_fit_their_records() {
        let flex = interpret("flex", "1 0 auto", false);
        assert_eq!(flex.len(), 3);
        assert_eq!(flex[0].flags & FLAG_AUTO, 0);
        assert_eq!(flex[2].flags & FLAG_AUTO, FLAG_AUTO);
        let shadow = interpret("box-shadow", "0 0 0 3px rgba(111, 147, 104, 0.16)", false);
        assert_eq!(shadow.len(), 3);
        assert_eq!(shadow[0].property, PROP_SHADOW_OFFSET);
        assert_eq!(shadow[2].value_a, argb(Some("#6f936829")));
        assert!(interpret("box-shadow", "0 1em 2px #000000", false).is_empty());
    }
}
