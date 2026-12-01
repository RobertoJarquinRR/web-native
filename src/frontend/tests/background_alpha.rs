//! `background` / `background-color` alpha contract.
//!
//! The v1 background path used to normalize every color to an opaque
//! `#rrggbb`, so `background: rgba(0, 0, 0, .5)` compiled to opaque black. A
//! translucent surface now travels as `#rrggbbaa` (the same representation the
//! v3 border/shadow path already used) and reaches the blob as `0xAARRGGBB`.
//!
//! `transparent` and `rgba(…, 0)` still mean "no background": the normalized
//! value is `None` and the blob field stays 0, exactly like before.

use std::fs;
use std::path::{Path, PathBuf};

use frontend_rust::{build_tree, check_document_pilot, Tree};

fn temp_dir(name: &str) -> PathBuf {
    // A pid-scoped child keeps two concurrent `cargo test` runs (two gates on
    // one machine) from deleting each other's fixtures under target/tmp.
    let dir = Path::new(env!("CARGO_TARGET_TMPDIR"))
        .join(format!("{name}-{}", std::process::id()));
    let _ = fs::remove_dir_all(&dir);
    fs::create_dir_all(&dir).unwrap();
    dir
}

fn build(dir: &Path, html: &str) -> Tree {
    build_tree(html, dir, (200, 100)).unwrap_or_else(|err| panic!("pipeline failed: {err}"))
}

fn node_with_id<'a>(tree: &'a Tree, element_id: &str) -> &'a frontend_rust::NodeOut {
    tree.nodes
        .iter()
        .find(|node| node.element_id.as_deref() == Some(element_id))
        .unwrap_or_else(|| panic!("no node #{element_id}"))
}

/// The record size and the background offset come from the crate: a format
/// change must not leave a copied number behind in a test.
const NODE_RECORD_SIZE: usize = frontend_rust::NODE_RECORD_SIZE;
const BACKGROUND_OFFSET: usize = frontend_rust::NODE_BACKGROUND_OFFSET;

fn nodes_offset(blob: &[u8]) -> usize {
    let section_count = u32::from_le_bytes(blob[8..12].try_into().unwrap()) as usize;
    for index in 0..section_count {
        let entry = frontend_rust::HEADER_SIZE + index * 16;
        let id = u32::from_le_bytes(blob[entry..entry + 4].try_into().unwrap());
        if id == 1 {
            return u32::from_le_bytes(blob[entry + 4..entry + 8].try_into().unwrap()) as usize;
        }
    }
    panic!("blob has no node section");
}

fn blob_background(blob: &[u8], node: usize) -> u32 {
    let base = nodes_offset(blob) + node * NODE_RECORD_SIZE + BACKGROUND_OFFSET;
    u32::from_le_bytes(blob[base..base + 4].try_into().unwrap())
}

fn page(body_rules: &str, box_rules: &str, extra: &str) -> String {
    format!(
        r##"<!doctype html>
<html><head><style>
  body {{ margin: 0; width: 200px; height: 100px; background: #ffffff; {body_rules} }}
  .box {{ width: 50px; height: 50px; {box_rules} }}
  {extra}
</style></head>
<body><div id="box" class="box"></div></body></html>
"##
    )
}

#[test]
fn translucent_background_keeps_its_alpha_in_the_tree_and_the_blob() {
    let html = page("", "background: rgba(0, 0, 0, 0.5);", "");
    let dir = temp_dir("background-alpha-rgba");
    let tree = build(&dir, &html);

    let box_node = node_with_id(&tree, "box");
    assert_eq!(
        box_node.style.background.as_deref(),
        Some("#00000080"),
        "the cascade keeps the alpha byte"
    );
    assert_eq!(box_node.argb.background, 0x8000_0000, "ARGB keeps 50 % alpha");
    // Opaque ancestors are unchanged.
    let root = &tree.nodes[0];
    assert_eq!(root.style.background.as_deref(), Some("#ffffff"));
    assert_eq!(root.argb.background, 0xFFFF_FFFF);

    let blob = dir.join("background-alpha.wnui");
    tree.write_blob(&blob).unwrap();
    let bytes = fs::read(&blob).unwrap();
    assert_eq!(&bytes[0..4], b"WNUI");
    // The colour survives to the emitted blob, in the node's own record.
    let box_index = tree
        .nodes
        .iter()
        .position(|node| node.element_id.as_deref() == Some("box"))
        .unwrap();
    assert_eq!(blob_background(&bytes, box_index), 0x8000_0000);
    assert_eq!(blob_background(&bytes, 0), 0xFFFF_FFFF);
}

#[test]
fn every_declared_alpha_form_reaches_the_blob() {
    let dir = temp_dir("background-alpha-forms");
    let cases = [
        ("#00000080", 0x8000_0000u32),
        ("rgba(0, 0, 0, 50%)", 0x8000_0000),
        ("rgb(0 0 0 / 0.5)", 0x8000_0000),
        ("hsla(0, 0%, 0%, 0.5)", 0x8000_0000),
        ("rgba(255, 255, 255, 0.25)", 0x40FF_FFFF),
    ];
    for (value, expected) in cases {
        let html = page("", &format!("background: {value};"), "");
        let tree = build(&dir, &html);
        let box_node = node_with_id(&tree, "box");
        assert_eq!(box_node.argb.background, expected, "{value}");
        let blob = dir.join(format!("alpha-{expected:08x}.wnui"));
        tree.write_blob(&blob).unwrap();
        let bytes = fs::read(&blob).unwrap();
        let box_index = tree
            .nodes
            .iter()
            .position(|node| node.element_id.as_deref() == Some("box"))
            .unwrap();
        assert_eq!(blob_background(&bytes, box_index), expected, "{value}");
    }
}

#[test]
fn transparent_and_zero_alpha_still_mean_no_background() {
    let dir = temp_dir("background-alpha-zero");
    for value in ["transparent", "rgba(0, 0, 0, 0)", "#00000000", "#0000"] {
        let html = page("", &format!("background: {value};"), "");
        let tree = build(&dir, &html);
        let box_node = node_with_id(&tree, "box");
        assert_eq!(box_node.style.background, None, "{value}");
        assert_eq!(box_node.argb.background, 0, "{value}");
        let blob = dir.join("zero.wnui");
        tree.write_blob(&blob).unwrap();
        let bytes = fs::read(&blob).unwrap();
        let box_index = tree
            .nodes
            .iter()
            .position(|node| node.element_id.as_deref() == Some("box"))
            .unwrap();
        assert_eq!(blob_background(&bytes, box_index), 0, "{value}");
    }
}

#[test]
fn opaque_backgrounds_stay_six_digit_hex() {
    // Pinned goldens compile with opaque values; the fix must not rewrite them.
    let dir = temp_dir("background-alpha-opaque");
    for value in [
        "#3366cc",
        "rgb(51, 102, 204)",
        "rgba(51, 102, 204, 1)",
        "hsl(220, 60%, 50%)",
    ] {
        let html = page("", &format!("background: {value};"), "");
        let tree = build(&dir, &html);
        let box_node = node_with_id(&tree, "box");
        let stored = box_node.style.background.clone().unwrap();
        assert_eq!(stored.len(), 7, "{value} -> {stored}");
        assert_eq!(box_node.argb.background, 0xFF33_66CC, "{value}");
    }
}

#[test]
fn background_color_longhand_wins_and_keeps_alpha() {
    let html = page(
        "",
        "background: #112233; background-color: rgba(255, 0, 0, 0.5);",
        "",
    );
    let dir = temp_dir("background-alpha-longhand");
    let tree = build(&dir, &html);
    let box_node = node_with_id(&tree, "box");
    assert_eq!(box_node.style.background.as_deref(), Some("#ff000080"));
    assert_eq!(box_node.argb.background, 0x80FF_0000);
}

#[test]
fn state_background_keeps_alpha() {
    let html = page(
        "",
        "background: #ffffff;",
        ".box:hover { background: rgba(0, 0, 0, 0.5); }",
    );
    let dir = temp_dir("background-alpha-state");
    let tree = build(&dir, &html);
    let hover = node_with_id(&tree, "box")
        .states
        .hover
        .as_ref()
        .expect("hover state");
    // The blob writer emits this field through `argb()`, so the eight-digit
    // form becomes 0x80000000 in the state record (same path the base
    // background test covers above).
    assert_eq!(hover.background.as_deref(), Some("#00000080"));
}

#[test]
fn text_color_stays_opaque() {
    // Deliberate scope: the text contract is unchanged by this fix.
    let html = page("", "background: #ffffff; color: rgba(255, 0, 0, 0.5);", "");
    let dir = temp_dir("background-alpha-text");
    let tree = build(&dir, &html);
    let box_node = node_with_id(&tree, "box");
    assert_eq!(box_node.style.color, "#ff0000");
    assert_eq!(box_node.argb.text, 0xFFFF_0000);
}

#[test]
fn subset_checker_accepts_every_color_the_cascade_accepts() {
    let dir = temp_dir("background-alpha-subset");
    let html = page(
        "",
        "background: rgba(0, 0, 0, 0.5); color: rgba(255, 255, 255, 0.8);",
        ".box:hover { background-color: rgba(0, 0, 0, 0.25); }",
    );
    let path = dir.join("page.html");
    let diagnostics: Vec<String> = check_document_pilot(&html, &path, &dir, true)
        .into_iter()
        .map(|diagnostic| diagnostic.render(false))
        .collect();
    for diagnostic in &diagnostics {
        assert!(
            !diagnostic.contains("'background'") && !diagnostic.contains("'background-color'"),
            "a translucent background must not be reported: {diagnostic}"
        );
    }
}
