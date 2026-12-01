//! Blob v10 calc(): the three length lanes are a sum.
//!
//! The pre-layout tree is the contract here (the C runtime suites cover the
//! resolved rects): each case checks which lane the cascade filled and which
//! flag the emitter writes into the node record.

use std::fs;
use std::path::{Path, PathBuf};

use frontend_rust::{
    build_tree, check_document_pilot, NodeOut, Tree, NODE_ASPECT_OFFSET, NODE_RECORD_SIZE,
};

fn temp_dir(name: &str) -> PathBuf {
    let dir = Path::new(env!("CARGO_TARGET_TMPDIR"))
        .join(format!("{name}-{}", std::process::id()));
    let _ = fs::remove_dir_all(&dir);
    fs::create_dir_all(&dir).unwrap();
    dir
}

fn build(dir: &Path, html: &str) -> Tree {
    fs::write(dir.join("page.html"), html).unwrap();
    build_tree(html, dir, (480, 320)).unwrap_or_else(|err| panic!("pipeline failed: {err}"))
}

fn node<'a>(tree: &'a Tree, name: &str) -> &'a NodeOut {
    tree.nodes
        .iter()
        .find(|node| node.name == name)
        .unwrap_or_else(|| panic!("node not found: {name}"))
}

fn diagnostics(html: &str, name: &str) -> Vec<String> {
    let dir = temp_dir(name);
    let path = dir.join("page.html");
    let base = Path::new(&dir);
    check_document_pilot(html, &path, base, false)
        .into_iter()
        .map(|diagnostic| diagnostic.render(false))
        .collect()
}

const CALC_PAGE: &str = r##"<!doctype html>
<html><head><style>
  body { display: block; }
  #a { width: calc(100% - 32px); }
  #b { height: calc(2 * 8px); }
  #c { width: calc(100% / 3); }
  #d { width: calc(1em + 2px); min-width: calc(1em + 2px); }
  #e { max-width: calc(100% - 32px); }
</style></head><body>
  <div id="a"></div><div id="b"></div><div id="c"></div>
  <div id="d"></div><div id="e"></div>
</body></html>
"##;

#[test]
fn calc_sums_reach_the_blob_lanes() {
    let dir = temp_dir("calc-lanes");
    let tree = build(&dir, CALC_PAGE);

    let a = node(&tree, "body.root/div#a");
    assert_eq!(a.style.width_px, -32.0, "calc(100% - 32px) px term");
    assert_eq!(a.style.width_pct, 100.0);
    assert_eq!(a.style.css3.calc_flags & 0x01, 0x01, "width sum flag");

    let b = node(&tree, "body.root/div#b");
    assert_eq!(b.style.height_px, 16.0, "calc(2 * 8px)");
    assert_eq!(b.style.css3.calc_flags & 0x02, 0, "single lane needs no flag");

    let c = node(&tree, "body.root/div#c");
    assert!((c.style.width_pct - 100.0 / 3.0).abs() < 1e-9);
    assert!(c.style.width_px < 0.0, "no px term");
    assert_eq!(c.style.css3.calc_flags & 0x01, 0);

    let d = node(&tree, "body.root/div#d");
    // 1em at the default 16px font + 2px, folded into the px lane (the node
    // record has no relative lane for width).
    assert_eq!(d.style.width_px, 18.0);
    // min-width keeps the relative lane declared; the runtime sums both.
    assert_eq!(d.style.css3.min_width, Some(2.0));
    assert_eq!(
        d.style.css3.min_width_rel.map(|rel| (rel.value, rel.unit)),
        Some((1.0, frontend_rust::Unit::Em))
    );
    assert_eq!(d.style.css3.calc_flags & 0x04, 0x04, "min-width sum flag");

    let e = node(&tree, "body.root/div#e");
    assert_eq!(e.style.css3.max_width, Some(-32.0));
    assert_eq!(e.style.css3.max_width_pct, 100.0);
    assert_eq!(e.style.css3.calc_flags & 0x08, 0x08, "max-width sum flag");
}

fn sections(blob: &[u8]) -> Vec<(u32, usize, usize)> {
    let count = u32::from_le_bytes(blob[8..12].try_into().unwrap()) as usize;
    (0..count)
        .map(|index| {
            let entry = frontend_rust::HEADER_SIZE + index * 16;
            (
                u32::from_le_bytes(blob[entry..entry + 4].try_into().unwrap()),
                u32::from_le_bytes(blob[entry + 4..entry + 8].try_into().unwrap()) as usize,
                u32::from_le_bytes(blob[entry + 8..entry + 12].try_into().unwrap()) as usize,
            )
        })
        .collect()
}

fn f32_at(blob: &[u8], offset: usize) -> f32 {
    f32::from_le_bytes(blob[offset..offset + 4].try_into().unwrap())
}

#[test]
fn calc_flags_and_boxes_reach_the_node_record() {
    let dir = temp_dir("calc-record");
    let tree = build(&dir, CALC_PAGE);
    let path = dir.join("app.wnui");
    tree.write_blob(&path).unwrap();
    let blob = fs::read(&path).unwrap();
    let nodes = sections(&blob)
        .into_iter()
        .find(|(id, _, _)| *id == 1)
        .map(|(_, offset, _)| offset)
        .expect("nodes section");

    // Node 0 is body; #a is node 1. Width/height live at 24/28 and the two
    // percentage lanes at 32/36.
    let a = nodes + NODE_RECORD_SIZE;
    assert_eq!(f32_at(&blob, a + 24), -32.0);
    assert_eq!(f32_at(&blob, a + 32), 100.0);
    assert_eq!(blob[a + NODE_ASPECT_OFFSET + 5], 0x01, "width sum bit");

    // #e is node 5: max-width is the second box, 16 bytes after min-width,
    // and the four boxes start after the 252-byte prefix + 56-byte mask.
    let e = nodes + 5 * NODE_RECORD_SIZE;
    let max_width = e + 308 + 16;
    assert_eq!(f32_at(&blob, max_width), -32.0);
    assert_eq!(f32_at(&blob, max_width + 4), 100.0);
    assert_eq!(blob[max_width + 13], 0x03, "declared + sum flags");

    let _ = fs::remove_dir_all(&dir);
}

#[test]
fn a_product_of_two_lengths_is_diagnosed() {
    let page = r##"<!doctype html>
<html><head><style>
  #bad { width: calc(10px * 10px); }
  #mixed { height: calc(1em + 1rem); }
  #zero { width: calc(100% / 0); }
</style></head><body>
  <div id="bad"></div><div id="mixed"></div><div id="zero"></div>
</body></html>
"##;
    let report = diagnostics(page, "calc-reject");
    assert_eq!(report.len(), 3, "{report:#?}");
    assert!(
        report
            .iter()
            .any(|item| item.contains("no puede multiplicar dos longitudes")),
        "{report:#?}"
    );
    assert!(
        report
            .iter()
            .any(|item| item.contains("mezcla unidades relativas")),
        "{report:#?}"
    );
    assert!(
        report.iter().any(|item| item.contains("divide por cero")),
        "{report:#?}"
    );

    // An invalid expression drops the declaration instead of compiling a
    // bogus length.
    let dir = temp_dir("calc-reject-tree");
    let tree = build(&dir, page);
    let bad = node(&tree, "body.root/div#bad");
    assert!(bad.style.width_px < 0.0);
    assert_eq!(bad.style.width_pct, 0.0);
}
