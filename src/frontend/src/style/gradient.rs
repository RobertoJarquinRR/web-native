//! CSS gradients -> blob v10 fill descriptors.
//!
//! The runtime does not paint gradients yet (the behaviour wave adds the
//! shader); this module only turns a `linear-gradient()`/`radial-gradient()`
//! value into the bounded, already-normalized form the blob stores: a kind, a
//! small parameter block and at most [`MAX_STOPS`] stops with a position in
//! `0..=1`.
//!
//! Encoding (docs/blob-v10.md):
//! - linear: `params[0]` is the angle in CSS degrees (0 = to top, 90 = to
//!   right). The remaining parameters are zero.
//! - radial: `params[0..2]` are the centre as fractions of the box;
//!   `params[2]` is a radius fraction when the declaration gave one, 0 means
//!   "farthest corner" at paint time.
//! - flags bit 0 marks `repeating-*`; bit 1 marks a circle (ellipse default).
//!
//! Anything outside the supported subset (multiple backgrounds, stop
//! positions in absolute lengths, more than eight stops) makes the whole
//! declaration invalid, exactly like an unparsable CSS value.

use crate::style::color::{argb, color_with_alpha};
use crate::style::style_ext::{parse_number, split_commas, split_components};

/// Maximum stops one gradient may carry (blob v10 cap).
pub(crate) const MAX_STOPS: usize = 8;

pub(crate) const KIND_LINEAR: u8 = 1;
pub(crate) const KIND_RADIAL: u8 = 2;

pub(crate) const FLAG_REPEATING: u8 = 0x01;
pub(crate) const FLAG_CIRCLE: u8 = 0x02;

#[derive(Debug, Clone, Copy, PartialEq)]
pub(crate) struct GradientStop {
    pub pos: f32,
    pub argb: u32,
}

#[derive(Debug, Clone, PartialEq)]
pub(crate) struct Gradient {
    /// 1 linear, 2 radial.
    pub kind: u8,
    /// FLAG_REPEATING / FLAG_CIRCLE.
    pub flags: u8,
    /// Angle (linear) or centre + radius (radial).
    pub params: [f32; 4],
    pub stops: Vec<GradientStop>,
}

/// Extracts the first linear/radial gradient of a `background` or
/// `background-image` value. Returns `None` for anything else (colors,
/// `none`, url(), unsupported shapes).
pub(crate) fn parse_background_image(value: &str) -> Option<Gradient> {
    let lower = value.to_ascii_lowercase();
    let candidates = [
        ("repeating-linear-gradient", KIND_LINEAR, true),
        ("repeating-radial-gradient", KIND_RADIAL, true),
        ("linear-gradient", KIND_LINEAR, false),
        ("radial-gradient", KIND_RADIAL, false),
    ];
    let mut found: Option<(usize, &str, u8, bool)> = None;
    for (name, kind, repeating) in candidates {
        if let Some(index) = lower.find(name) {
            if found.is_none_or(|(best, _, _, _)| index < best) {
                found = Some((index, name, kind, repeating));
            }
        }
    }
    let (index, name, kind, repeating) = found?;
    let open = index + name.len();
    if lower.as_bytes().get(open) != Some(&b'(') {
        return None;
    }
    let close = matching_paren(&lower, open)?;
    let arguments = &value[open + 1..close - 1];
    let parts = split_commas(arguments);
    if parts.len() < 2 {
        return None;
    }
    let mut flags = if repeating { FLAG_REPEATING } else { 0 };
    let params;
    let stops_start;
    if kind == KIND_LINEAR {
        if let Some(degrees) = direction_degrees(&parts[0]) {
            params = [degrees, 0.0, 0.0, 0.0];
            stops_start = 1;
        } else {
            params = [180.0, 0.0, 0.0, 0.0];
            stops_start = 0;
        }
    } else {
        let (radial, start) = radial_prelude(&parts)?;
        if radial.circle {
            flags |= FLAG_CIRCLE;
        }
        params = [radial.center.0, radial.center.1, radial.radius, 0.0];
        stops_start = start;
    }
    let stops = parse_stops(&parts[stops_start..])?;
    Some(Gradient {
        kind,
        flags,
        params,
        stops,
    })
}

/// Index just after the `)` matching the `(` at `open`.
fn matching_paren(text: &str, open: usize) -> Option<usize> {
    let bytes = text.as_bytes();
    let mut depth = 0i32;
    let mut index = open;
    while index < bytes.len() {
        match bytes[index] {
            b'(' => depth += 1,
            b')' => {
                depth -= 1;
                if depth == 0 {
                    return Some(index + 1);
                }
            }
            _ => {}
        }
        index += 1;
    }
    None
}

/// `<angle>` or `to <side>` in CSS degrees; `None` when the token is a stop.
fn direction_degrees(token: &str) -> Option<f32> {
    let text = token.trim().to_ascii_lowercase();
    if let Some(rest) = text.strip_prefix("to ") {
        let mut horizontal = 0i32;
        let mut vertical = 0i32;
        for word in rest.split_whitespace() {
            match word {
                "left" => horizontal -= 1,
                "right" => horizontal += 1,
                "top" => vertical -= 1,
                "bottom" => vertical += 1,
                _ => return None,
            }
        }
        // CSS convention: 0 = to top, 90 = to right. Corner angles are the
        // box-independent 45-degree diagonals (the exact CSS corner angle
        // depends on the box size; documented in docs/blob-v10.md).
        return Some(match (horizontal, vertical) {
            (0, -1) => 0.0,
            (1, -1) => 45.0,
            (1, 0) => 90.0,
            (1, 1) => 135.0,
            (0, 1) => 180.0,
            (-1, 1) => 225.0,
            (-1, 0) => 270.0,
            (-1, -1) => 315.0,
            _ => return None,
        });
    }
    parse_angle(&text)
}

/// `deg`, `turn`, `grad` and `rad` -> degrees.
fn parse_angle(text: &str) -> Option<f32> {
    let text = text.trim().to_ascii_lowercase();
    let (number, factor) = if let Some(rest) = text.strip_suffix("deg") {
        (rest, 1.0f32)
    } else if let Some(rest) = text.strip_suffix("turn") {
        (rest, 360.0)
    } else if let Some(rest) = text.strip_suffix("grad") {
        (rest, 0.9)
    } else if let Some(rest) = text.strip_suffix("rad") {
        (rest, 180.0 / std::f32::consts::PI)
    } else {
        return None;
    };
    let value = parse_number(number)? as f32 * factor;
    Some(value.rem_euclid(360.0))
}

struct RadialPrelude {
    center: (f32, f32),
    /// Radius fraction of the reference axis; 0 = farthest corner.
    radius: f32,
    circle: bool,
}

/// Reads the optional radial prelude and returns it with the index of the
/// first stop. A gradient without a prelude starts at part 0.
fn radial_prelude(parts: &[String]) -> Option<(RadialPrelude, usize)> {
    let mut prelude = RadialPrelude {
        center: (0.5, 0.5),
        radius: 0.0,
        circle: false,
    };
    let first = parts[0].trim().to_ascii_lowercase();
    let prelude_like = first.starts_with("at ")
        || first.contains(" at ")
        || split_components(&first).iter().any(|component| {
            matches!(
                component.as_str(),
                "circle"
                    | "ellipse"
                    | "closest-side"
                    | "closest-corner"
                    | "farthest-side"
                    | "farthest-corner"
            )
        })
        || split_components(&first)
            .iter()
            .any(|component| is_length_percentage(component));
    if !prelude_like {
        return Some((prelude, 0));
    }
    let components = split_components(&first);
    let mut at = false;
    let mut positions: Vec<PositionValue> = Vec::new();
    for component in components {
        match component.as_str() {
            "circle" => prelude.circle = true,
            "ellipse" => prelude.circle = false,
            "closest-side" | "closest-corner" | "farthest-side" | "farthest-corner" => {}
            "at" => at = true,
            _ if at => match position_word(&component) {
                Some(position) => positions.push(position),
                None => return None,
            },
            _ => {
                // Size keyword or a single explicit radius. Only percentages
                // are box-independent enough to store as a fraction.
                if let Some(number) = component.strip_suffix('%') {
                    prelude.radius = (parse_number(number)? as f32 / 100.0).max(0.0);
                }
            }
        }
    }
    if at {
        prelude.center = resolve_center(&positions)?;
    }
    Some((prelude, 1))
}

#[derive(PartialEq, Clone, Copy)]
enum PositionValue {
    /// A percentage or `center`: the axis is decided by its position.
    Bare(f32),
    Left(f32),
    Right(f32),
    Top(f32),
    Bottom(f32),
}

fn position_word(component: &str) -> Option<PositionValue> {
    if let Some(number) = component.strip_suffix('%') {
        return Some(PositionValue::Bare(parse_number(number)? as f32 / 100.0));
    }
    Some(match component {
        "left" => PositionValue::Left(0.0),
        "right" => PositionValue::Right(1.0),
        "top" => PositionValue::Top(0.0),
        "bottom" => PositionValue::Bottom(1.0),
        "center" => PositionValue::Bare(0.5),
        _ => return None,
    })
}

fn value_of(value: PositionValue) -> f32 {
    match value {
        PositionValue::Bare(value)
        | PositionValue::Left(value)
        | PositionValue::Right(value)
        | PositionValue::Top(value)
        | PositionValue::Bottom(value) => value,
    }
}

/// CSS position: one keyword applies to its own axis; two values may come in
/// either order (`left top` == `top left`); a bare percentage is horizontal.
fn resolve_center(positions: &[PositionValue]) -> Option<(f32, f32)> {
    match positions {
        [] => Some((0.5, 0.5)),
        [single] => Some(match single {
            PositionValue::Top(value) | PositionValue::Bottom(value) => (0.5, *value),
            _ => (value_of(*single), 0.5),
        }),
        [first, second] => {
            let (x, y) = match (first, second) {
                (PositionValue::Top(y) | PositionValue::Bottom(y), other) => (value_of(*other), *y),
                (PositionValue::Left(x) | PositionValue::Right(x), other) => (*x, value_of(*other)),
                (other, PositionValue::Top(y) | PositionValue::Bottom(y)) => (value_of(*other), *y),
                (other, PositionValue::Left(x) | PositionValue::Right(x)) => (*x, value_of(*other)),
                (first, second) => (value_of(*first), value_of(*second)),
            };
            Some((x, y))
        }
        _ => None,
    }
}

fn is_length_percentage(component: &str) -> bool {
    component.ends_with('%')
        || component.ends_with("px")
        || component.ends_with("em")
        || component.ends_with("rem")
        || component.ends_with("vh")
        || component.ends_with("vw")
        || component == "0"
}

/// Parses the stop list, fills implicit positions and clamps to `0..=1`.
fn parse_stops(parts: &[String]) -> Option<Vec<GradientStop>> {
    if parts.len() < 2 || parts.len() > MAX_STOPS {
        return None;
    }
    let mut parsed: Vec<(u32, Option<f32>)> = Vec::with_capacity(parts.len());
    for part in parts {
        parsed.push(parse_stop(part)?);
    }
    let mut positions: Vec<Option<f32>> = parsed.iter().map(|(_, pos)| *pos).collect();
    if positions[0].is_none() {
        positions[0] = Some(0.0);
    }
    let last = positions.len() - 1;
    if positions[last].is_none() {
        positions[last] = Some(1.0);
    }
    let mut index = 0usize;
    while index < positions.len() {
        if positions[index].is_some() {
            index += 1;
            continue;
        }
        let start = index - 1;
        let mut end = index;
        while end < positions.len() && positions[end].is_none() {
            end += 1;
        }
        let from = positions[start]?;
        let to = positions[end]?;
        let steps = (end - start) as f32;
        for offset in 1..(end - start) {
            positions[start + offset] = Some(from + (to - from) * offset as f32 / steps);
        }
        index = end;
    }
    let mut out = Vec::with_capacity(parsed.len());
    let mut previous = 0.0f32;
    for (index, (color, _)) in parsed.iter().enumerate() {
        let position = positions[index]?.clamp(0.0, 1.0).max(previous);
        previous = position;
        out.push(GradientStop {
            pos: position,
            argb: *color,
        });
    }
    Some(out)
}

/// `<color> [<percentage>]` -> ARGB and an optional normalized position.
fn parse_stop(text: &str) -> Option<(u32, Option<f32>)> {
    let components = split_components(text);
    if components.is_empty() {
        return None;
    }
    let mut color = None;
    let mut position = None;
    for component in &components {
        if color.is_none() {
            if let Some(parsed) = color_with_alpha(Some(component)) {
                color = Some(argb(Some(parsed.as_str())));
                continue;
            }
        }
        if position.is_some() {
            continue; /* second position of a double-position stop: ignored */
        }
        if let Some(number) = component.strip_suffix('%') {
            position = Some(parse_number(number)? as f32 / 100.0);
            continue;
        }
        if component == "0" {
            position = Some(0.0);
            continue;
        }
        return None;
    }
    Some((color?, position))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn linear_gradients_keep_direction_and_stops() {
        let gradient = parse_background_image("linear-gradient(to right, #000000, #ffffff)")
            .expect("linear");
        assert_eq!(gradient.kind, KIND_LINEAR);
        assert_eq!(gradient.params[0], 90.0);
        assert_eq!(gradient.stops.len(), 2);
        assert_eq!(gradient.stops[0].pos, 0.0);
        assert_eq!(gradient.stops[1].pos, 1.0);
        assert_eq!(gradient.stops[0].argb, 0xFF00_0000);
        assert_eq!(gradient.stops[1].argb, 0xFFFF_FFFF);
    }

    #[test]
    fn angles_turns_and_implicit_positions_are_normalized() {
        let gradient = parse_background_image(
            "linear-gradient(0.25turn, red 25%, rgba(0,0,0,.5), blue 150%)",
        )
        .expect("gradient");
        assert_eq!(gradient.params[0], 90.0);
        assert_eq!(gradient.stops.len(), 3);
        assert_eq!(gradient.stops[0].pos, 0.25);
        assert_eq!(gradient.stops[1].pos, 0.875);
        assert_eq!(gradient.stops[2].pos, 1.0, "out-of-range stops clamp");
        assert_eq!(gradient.stops[1].argb, 0x8000_0000);
    }

    #[test]
    fn radial_center_shape_and_radius_are_stored() {
        let gradient = parse_background_image(
            "radial-gradient(circle at 20% 30%, #fff, #000)",
        )
        .expect("radial");
        assert_eq!(gradient.kind, KIND_RADIAL);
        assert_eq!(gradient.flags & FLAG_CIRCLE, FLAG_CIRCLE);
        assert!((gradient.params[0] - 0.2).abs() < 1e-6);
        assert!((gradient.params[1] - 0.3).abs() < 1e-6);
        assert_eq!(gradient.params[2], 0.0);
    }

    #[test]
    fn repeating_is_flagged_and_unsupported_forms_are_rejected() {
        let gradient = parse_background_image(
            "repeating-linear-gradient(45deg, red, blue 10px)",
        );
        assert!(gradient.is_none(), "absolute stop positions are unsupported");
        let repeating = parse_background_image(
            "repeating-linear-gradient(45deg, red, blue 10%)",
        )
        .expect("repeating");
        assert_eq!(repeating.flags & FLAG_REPEATING, FLAG_REPEATING);
        assert!(parse_background_image("nine stops").is_none());
        assert!(parse_background_image(
            "linear-gradient(red, blue) , linear-gradient(red, blue)"
        )
        .is_some(), "the first gradient wins");
        let eight = "linear-gradient(red, orange, yellow, green, blue, indigo, violet, black)";
        assert_eq!(parse_background_image(eight).unwrap().stops.len(), 8);
        let nine = "linear-gradient(red, orange, yellow, green, blue, indigo, violet, black, white)";
        assert!(parse_background_image(nine).is_none());
    }
}
