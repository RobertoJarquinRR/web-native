//! Value grammars for the subset property checker.
//!
//! Split out of `subset/properties.rs` so the dispatch and the grammars stay
//! under the file-size cap. Every helper is crate-private.

use crate::style::calc::{is_calc, parse_calc};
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
        if is_calc(component) {
            if !check_calc(
                name,
                component,
                allow_percent,
                allow_negative,
                allow_relative,
                pilot,
                report,
            ) {
                return false;
            }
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

/// Properties whose value grammar includes calc() (blob v10).
pub(super) fn calc_property(name: &str) -> bool {
    matches!(
        name,
        "width"
            | "height"
            | "min-width"
            | "max-width"
            | "min-height"
            | "max-height"
            | "margin"
            | "margin-top"
            | "margin-right"
            | "margin-bottom"
            | "margin-left"
            | "padding"
            | "padding-top"
            | "padding-right"
            | "padding-bottom"
            | "padding-left"
            | "gap"
            | "row-gap"
            | "column-gap"
            | "top"
            | "right"
            | "bottom"
            | "left"
            | "inset"
            | "border-width"
            | "border-top-width"
            | "border-right-width"
            | "border-bottom-width"
            | "border-left-width"
            | "font-size"
    )
}

/// `calc()` for one length property: the expression must parse and fit the
/// lanes the property has (px always, % only when declared, relative units
/// only where the pilot allows them).
#[allow(clippy::too_many_arguments)]
fn check_calc(
    name: &str,
    component: &str,
    allow_percent: bool,
    allow_negative: bool,
    allow_relative: bool,
    pilot: bool,
    report: &mut impl FnMut(String),
) -> bool {
    let calc = match parse_calc(component) {
        Some(Ok(calc)) => calc,
        Some(Err(error)) => {
            report(format!(
                "valor '{component}' no soportado en '{name}': {}",
                error.message()
            ));
            return false;
        }
        None => return false,
    };
    if calc.pct != 0.0 && !allow_percent {
        report(format!(
            "calc() con porcentaje no soportado en '{name}' (el blob no guarda % en esta propiedad)"
        ));
        return false;
    }
    // An inset stores px or a percentage, never both, so a mixed sum has no
    // lane (resolve_insets leaves the side at auto).
    if calc.pct != 0.0
        && calc.px != 0.0
        && matches!(name, "top" | "right" | "bottom" | "left" | "inset")
    {
        report(format!(
            "calc() con px y % no soportado en '{name}' (inset guarda una sola vía)"
        ));
        return false;
    }
    // A negative px offset is the normal subtraction form of a sum; only a
    // value that is negative on its own has no representation.
    if !allow_negative && calc.px < 0.0 && calc.pct == 0.0 && calc.rel.is_none() {
        report(format!(
            "valor '{component}' no soportado en '{name}': el resultado es negativo"
        ));
        return false;
    }
    if calc.rel.is_some() {
        if !allow_relative {
            report(format!(
                "unidad relativa en calc() no soportada en '{name}' (solo px)"
            ));
            return false;
        }
        if !pilot {
            report(
                "unidad relativa (em/rem/vh/vw) en calc() es una extension del piloto v3 \
                 (estilos CSS, fuera de subset v1); usa --pilot para permitirla"
                    .to_string(),
            );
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
