//! Value grammars for the subset property checker.
//!
//! Split out of `subset/properties.rs` so the dispatch and the grammars stay
//! under the file-size cap. Every helper is crate-private.

use crate::style::color::is_declared_color;
use crate::style::style_ext::is_relative_length;

pub(super) fn check_keyword(
    name: &str,
    value: &str,
    allowed: &[&str],
    description: &str,
    report: &mut impl FnMut(String),
) {
    if !allowed.contains(&value) {
        report(format!(
            "valor '{value}' no soportado en '{name}' (subset v1: {description})"
        ));
    }
}

/// Valid component of `border`/`border-<side>`: width (px or relative),
/// style (`solid`/`none`) or color.
pub(super) fn border_component_is_valid(component: &str) -> bool {
    component.eq_ignore_ascii_case("solid")
        || component.eq_ignore_ascii_case("none")
        || is_relative_length(component)
        || is_length(component, false, false)
        || is_supported_color(component)
}

#[allow(clippy::too_many_arguments)]
pub(super) fn check_lengths(
    name: &str,
    value: &str,
    max_count: usize,
    allow_percent: bool,
    allow_negative: bool,
    allow_auto: bool,
    allow_relative: bool,
    pilot: bool,
    description: &str,
    report: &mut impl FnMut(String),
) -> bool {
    if allow_auto && value.eq_ignore_ascii_case("auto") {
        return true;
    }
    let components = split_components(value);
    if components.is_empty() || components.len() > max_count {
        report(format!(
            "valor '{value}' no soportado en '{name}' (subset v1: {description})"
        ));
        return false;
    }
    let mut relative_reported = false;
    for component in components {
        if allow_auto && component.eq_ignore_ascii_case("auto") {
            continue;
        }
        if allow_relative && is_relative_length(component) {
            if !pilot && !relative_reported {
                report(format!(
                    "unidad relativa '{component}' (em/rem/vh/vw) es una extension del piloto v3 (estilos CSS, fuera de subset v1); usa --pilot para permitirla"
                ));
                relative_reported = true;
            }
            continue;
        }
        if !is_length(component, allow_percent, allow_negative) {
            report(format!(
                "unidad o valor '{component}' no soportado en '{name}' (subset v1: {description})"
            ));
            return false;
        }
    }
    true
}

pub(super) fn split_components(value: &str) -> Vec<&str> {
    let bytes = value.as_bytes();
    let mut out = Vec::new();
    let mut depth = 0i32;
    let mut quote: Option<u8> = None;
    let mut start: Option<usize> = None;
    let mut index = 0usize;
    while index < bytes.len() {
        let byte = bytes[index];
        if let Some(active) = quote {
            if byte == b'\\' {
                index += 2;
                continue;
            }
            if byte == active {
                quote = None;
            }
            index += 1;
            continue;
        }
        match byte {
            b'"' | b'\'' => {
                quote = Some(byte);
                if start.is_none() {
                    start = Some(index);
                }
            }
            b'(' => {
                depth += 1;
                if start.is_none() {
                    start = Some(index);
                }
            }
            b')' => {
                depth -= 1;
                if start.is_none() {
                    start = Some(index);
                }
            }
            b'\\' => {
                if start.is_none() {
                    start = Some(index);
                }
                index += 2;
                continue;
            }
            _ if byte.is_ascii_whitespace() && depth == 0 => {
                if let Some(begin) = start.take() {
                    out.push(&value[begin..index]);
                }
            }
            _ => {
                if start.is_none() {
                    start = Some(index);
                }
            }
        }
        index += 1;
    }
    if let Some(begin) = start {
        out.push(&value[begin..]);
    }
    out
}

fn is_length(token: &str, allow_percent: bool, allow_negative: bool) -> bool {
    let trimmed = token.trim();
    if trimmed.is_empty() {
        return false;
    }
    if trimmed == "0" {
        return true;
    }
    if let Some(number) = trimmed.strip_suffix("px") {
        if let Some(value) = parse_css_number(number) {
            return allow_negative || value >= 0.0;
        }
        return false;
    }
    if allow_percent {
        if let Some(number) = trimmed.strip_suffix('%') {
            if let Some(value) = parse_css_number(number) {
                return allow_negative || value >= 0.0;
            }
        }
    }
    false
}

/// Blob v10 `aspect-ratio` grammar: `auto`, `<number>` or
/// `<number> / <number>` (positive finite numbers). The checker accepts
/// `auto` because it leaves the field undeclared; the cascade parser shares
/// the same shape.
pub(super) fn aspect_ratio_value_is_valid(value: &str) -> bool {
    let text = value.trim();
    if text.eq_ignore_ascii_case("auto") {
        return true;
    }
    let (width, height) = match text.split_once('/') {
        Some((width, height)) => (width.trim(), height.trim()),
        None => (text, "1"),
    };
    aspect_ratio_component_is_valid(width) && aspect_ratio_component_is_valid(height)
}

fn aspect_ratio_component_is_valid(text: &str) -> bool {
    text.parse::<f64>()
        .is_ok_and(|value| value.is_finite() && value > 0.0)
}

/// `auto` or an ASCII integer inside int32. `INT32_MIN` is the blob's `auto`
/// sentinel, so it is not a representable explicit value.
pub(super) fn z_index_value_is_valid(value: &str) -> bool {
    let text = value.trim();
    if text.eq_ignore_ascii_case("auto") {
        return true;
    }
    let digits = text.strip_prefix(['+', '-']).unwrap_or(text);
    if digits.is_empty() || !digits.bytes().all(|byte| byte.is_ascii_digit()) {
        return false;
    }
    match text.parse::<i64>() {
        Ok(number) => number != i64::from(i32::MIN) && i32::try_from(number).is_ok(),
        Err(_) => false,
    }
}

pub(super) fn parse_css_number(text: &str) -> Option<f64> {
    let trimmed = text.trim();
    if trimmed.is_empty() {
        return None;
    }
    if !trimmed
        .chars()
        .all(|character| character.is_ascii_digit() || matches!(character, '.' | '-' | '+'))
    {
        return None;
    }
    if matches!(trimmed, "-" | "+" | ".") {
        return None;
    }
    trimmed.parse::<f64>().ok()
}

/// Exactly the declared-color grammar used by `background`, `color`,
/// `border*` and `box-shadow`. Keeping this as a delegation (and
/// not a second list) is what guarantees a value the cascade drops (`lab()`,
/// `color-mix()`, …) is always diagnosed by `--strict-subset`, while every
/// accepted form stays silent.
pub(super) fn is_supported_color(token: &str) -> bool {
    is_declared_color(token)
}
