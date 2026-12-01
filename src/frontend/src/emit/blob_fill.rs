//! Blob v10 fill descriptor and STOPS section.
//!
//! The node record gains a fixed 24-byte `WnBlobFill` and the blob gains an
//! optional `STOPS` section of 8-byte records (`pos`, `argb`). A solid node
//! writes an all-zero descriptor and keeps using the historical `background`
//! ARGB field; a gradient node writes the descriptor plus a range of stops.
//! Stops are emitted in node order, so `stop_offset` is a record index inside
//! the section. Layout and limits live in `docs/blob-v10.md`.

use crate::emit::ui_tree::NodeOut;
use crate::style::gradient::{Gradient, MAX_STOPS};

/// Bytes of one on-disk node fill descriptor.
pub(crate) const FILL_BYTES: usize = 24;
/// Bytes of one on-disk gradient stop.
pub(crate) const STOP_BYTES: usize = 8;

fn push_u32(out: &mut Vec<u8>, value: u32) {
    out.extend_from_slice(&value.to_le_bytes());
}

fn push_f32(out: &mut Vec<u8>, value: f32) {
    out.extend_from_slice(&value.to_le_bytes());
}

/// The STOPS payload plus, per node, the `(offset, count)` of its gradient.
pub(crate) struct StopTable {
    pub data: Vec<u8>,
    pub ranges: Vec<(u32, u8)>,
}

/// Collects every gradient's stops in node order.
pub(crate) fn collect_stops(nodes: &[NodeOut]) -> StopTable {
    let mut data = Vec::new();
    let mut ranges = Vec::with_capacity(nodes.len());
    for node in nodes {
        match node.style.gradient.as_ref() {
            Some(gradient) if gradient.stops.len() >= 2 => {
                let offset = (data.len() / STOP_BYTES) as u32;
                for stop in &gradient.stops {
                    push_f32(&mut data, stop.pos);
                    push_u32(&mut data, stop.argb);
                }
                ranges.push((offset, gradient.stops.len() as u8));
            }
            _ => ranges.push((0, 0)),
        }
    }
    StopTable { data, ranges }
}

/// Writes the 24-byte fill descriptor. `stop_range` comes from
/// [`collect_stops`]; a solid node writes zeros.
pub(crate) fn push_fill(out: &mut Vec<u8>, gradient: Option<&Gradient>, stop_range: (u32, u8)) {
    let Some(gradient) = gradient.filter(|gradient| gradient.stops.len() >= 2) else {
        out.resize(out.len() + FILL_BYTES, 0);
        return;
    };
    debug_assert!(gradient.stops.len() <= MAX_STOPS);
    out.push(gradient.kind);
    out.push(stop_range.1);
    out.push(gradient.flags);
    out.push(0);
    for parameter in gradient.params {
        push_f32(out, parameter);
    }
    push_u32(out, stop_range.0);
}

/// Writes the 8-byte aspect-ratio field: `ratio`, a declared flag, the blob
/// v10 `calc()` width/height flag byte (bits 0/1) and two reserved zero bytes.
/// A page without calc() writes the same zeros as before.
pub(crate) fn push_aspect(out: &mut Vec<u8>, ratio: Option<f64>, calc_flags: u8) {
    push_f32(
        out,
        match ratio {
            Some(ratio) if ratio.is_finite() && ratio > 0.0 => ratio as f32,
            _ => 0.0,
        },
    );
    out.push(u8::from(ratio.is_some_and(|ratio| ratio.is_finite() && ratio > 0.0)));
    out.push(calc_flags & 0x03);
    out.extend_from_slice(&[0, 0]);
}
