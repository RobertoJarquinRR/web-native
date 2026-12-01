//! Blob v9 min/max box encoding (16 bytes per box).
//!
//! Kept out of `blob.rs` so the node writer stays under the file-size ceiling.
//! The layout is documented in `docs/blob-v9.md`: px fallback, percentage
//! lane, relative-unit kind + value, flags and reserved.

use crate::style::calc::{CALC_MAX_HEIGHT, CALC_MAX_WIDTH, CALC_MIN_HEIGHT, CALC_MIN_WIDTH};
use crate::style::style_ext::{RelLength, StyleV3, Unit};

fn push_u16(out: &mut Vec<u8>, value: u16) {
    out.extend_from_slice(&value.to_le_bytes());
}

fn push_f32(out: &mut Vec<u8>, value: f64) {
    out.extend_from_slice(&(value as f32).to_le_bytes());
}

/// Blob v10: the three lanes are a calc() sum (see docs/blob-v10.md).
const BOX_CALC: u8 = 0x02;

/// Writes the four min/max boxes in record order (min-width, max-width,
/// min-height, max-height), each with its own calc() sum flag.
pub(crate) fn push_box_lengths(out: &mut Vec<u8>, css3: &StyleV3) {
    let boxes = [
        (css3.min_width, css3.min_width_pct, css3.min_width_rel, CALC_MIN_WIDTH),
        (css3.max_width, css3.max_width_pct, css3.max_width_rel, CALC_MAX_WIDTH),
        (css3.min_height, css3.min_height_pct, css3.min_height_rel, CALC_MIN_HEIGHT),
        (css3.max_height, css3.max_height_pct, css3.max_height_rel, CALC_MAX_HEIGHT),
    ];
    for (px, pct, rel, flag) in boxes {
        push_box_length(out, px, pct, rel, css3.calc_flags & flag != 0);
    }
}

/// Writes one `WnBlobBoxLength`. An undeclared box is all zero.
pub(crate) fn push_box_length(
    out: &mut Vec<u8>,
    px: Option<f64>,
    pct: f64,
    rel: Option<RelLength>,
    calc: bool,
) {
    let declared = px.is_some() || pct != 0.0 || rel.is_some();
    let (unit, rel_value) = match rel {
        Some(rel) => {
            let unit = match rel.unit {
                Unit::Em => 1,
                Unit::Rem => 2,
                Unit::Vh => 3,
                Unit::Vw => 4,
                Unit::Px => 0,
            };
            (unit, rel.value)
        }
        None => (0, 0.0),
    };
    let (value, percentage, rel_value) = if declared {
        (px.unwrap_or(0.0), pct, rel_value)
    } else {
        (0.0, 0.0, 0.0)
    };
    push_f32(out, value);
    push_f32(out, percentage);
    push_f32(out, rel_value);
    out.push(unit);
    let mut flags = if declared { 0x01 } else { 0 };
    if declared && calc {
        flags |= BOX_CALC;
    }
    out.push(flags);
    push_u16(out, 0);
}
