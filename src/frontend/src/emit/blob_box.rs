//! Blob v9 min/max box encoding (16 bytes per box).
//!
//! Kept out of `blob.rs` so the node writer stays under the file-size ceiling.
//! The layout is documented in `docs/blob-v9.md`: px fallback, percentage
//! lane, relative-unit kind + value, flags and reserved.

use crate::style::style_ext::{RelLength, Unit};

fn push_u16(out: &mut Vec<u8>, value: u16) {
    out.extend_from_slice(&value.to_le_bytes());
}

fn push_f32(out: &mut Vec<u8>, value: f64) {
    out.extend_from_slice(&(value as f32).to_le_bytes());
}

/// Writes one `WnBlobBoxLength`. An undeclared box is all zero.
pub(crate) fn push_box_length(
    out: &mut Vec<u8>,
    px: Option<f64>,
    pct: f64,
    rel: Option<RelLength>,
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
    out.push(if declared { 0x01 } else { 0 });
    push_u16(out, 0);
}
