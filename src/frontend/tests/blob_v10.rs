//! Blob v10 format contract: the four new payloads are emitted and the
//! compact variant keeps the per-axis gaps.
//!
//! These tests read the on-disk record directly instead of the pre-layout tree
//! so they cover the encoding the runtime validates, not just the cascade.

use std::path::Path;

use frontend_rust::{
    build_tree, NODE_ASPECT_OFFSET, NODE_FILL_OFFSET, NODE_RECORD_SIZE,
};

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

fn section(blob: &[u8], id: u32) -> Option<(usize, usize)> {
    sections(blob)
        .into_iter()
        .find(|(section_id, _, _)| *section_id == id)
        .map(|(_, offset, size)| (offset, size))
}

fn f32_at(blob: &[u8], offset: usize) -> f32 {
    f32::from_le_bytes(blob[offset..offset + 4].try_into().unwrap())
}

fn u32_at(blob: &[u8], offset: usize) -> u32 {
    u32::from_le_bytes(blob[offset..offset + 4].try_into().unwrap())
}

fn temp_blob(name: &str) -> std::path::PathBuf {
    let dir = std::env::temp_dir().join(format!("wn-v10-{}-{}", name, std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    dir.join("app.wnui")
}

#[test]
fn gradients_and_aspect_ratio_reach_the_node_record() {
    let tree = build_tree(
        "<html><head><style>\
         #g { width: 200px; height: 100px; \
              background: linear-gradient(to right, #ff0000, #00ff00 50%, #0000ff); }\
         #a { width: 40px; aspect-ratio: 4 / 3; }\
         </style></head><body>\
         <div id='g'></div>\
         <div id='a'></div>\
         </body></html>",
        Path::new("."),
        (220, 120),
    )
    .expect("tree");
    let path = temp_blob("gradient");
    tree.write_blob(&path).unwrap();
    let blob = std::fs::read(&path).unwrap();
    let (nodes, _) = section(&blob, 1).expect("nodes section");
    let base = |node: usize| nodes + node * NODE_RECORD_SIZE;

    assert_eq!(blob[base(0) + NODE_FILL_OFFSET], 0, "body is solid");
    let gradient = base(1) + NODE_FILL_OFFSET;
    assert_eq!(blob[gradient], 1, "linear kind");
    assert_eq!(blob[gradient + 1], 3, "stop count");
    assert_eq!(blob[gradient + 2], 0, "no repeating/circle flags");
    assert_eq!(f32_at(&blob, gradient + 4), 90.0, "to right");
    assert_eq!(u32_at(&blob, gradient + 20), 0, "first stop index");

    let (stops, stop_bytes) = section(&blob, 11).expect("stops section");
    assert_eq!(stop_bytes, 3 * 8);
    assert_eq!(f32_at(&blob, stops), 0.0);
    assert_eq!(u32_at(&blob, stops + 4), 0xFFFF_0000);
    assert_eq!(f32_at(&blob, stops + 8), 0.5);
    assert_eq!(u32_at(&blob, stops + 12), 0xFF00_FF00);
    assert_eq!(f32_at(&blob, stops + 16), 1.0);
    assert_eq!(u32_at(&blob, stops + 20), 0xFF00_00FF);

    let aspect = base(2) + NODE_ASPECT_OFFSET;
    assert!((f32_at(&blob, aspect) - 4.0 / 3.0).abs() < 1e-6);
    assert_eq!(blob[aspect + 4], 1, "declared");
    assert_eq!(&blob[aspect + 5..aspect + 8], &[0, 0, 0]);

    let _ = std::fs::remove_dir_all(path.parent().unwrap());
}

#[test]
fn class_declarations_keep_the_token_reference() {
    let tree = build_tree(
        "<html><head><style>\
         :root { --ink: #112233; }\
         .t { color: var(--ink); }\
         </style></head><body><div class='t'></div></body></html>",
        Path::new("."),
        (200, 100),
    )
    .expect("tree");
    let path = temp_blob("token");
    tree.write_blob(&path).unwrap();
    let blob = std::fs::read(&path).unwrap();

    let (tokens, tokens_size) = section(&blob, 10).expect("tokens section");
    assert_eq!(tokens_size, 8, "one token");
    let (rules, _) = section(&blob, 9).expect("rules section");
    let rule_count = u32_at(&blob, rules) as usize;
    let decl_count = u32_at(&blob, rules + 4) as usize;
    assert_eq!(rule_count, 1);
    assert_eq!(decl_count, 1);
    let decl = rules + 16 + rule_count * 12;
    assert_eq!(u32_at(&blob, decl + 4), 0xFF11_2233, "resolved value kept");
    assert_eq!(u32_at(&blob, decl + 12), 1, "token id");
    // The value must equal the token row's substituted value: the reference is
    // additive, not a replacement.
    let token_value_offset = u32_at(&blob, tokens + 4) as usize;
    let (strings, _) = section(&blob, 3).expect("strings");
    let value = &blob[strings + token_value_offset..];
    assert_eq!(&value[..7], b"#112233", "token value in the pool");

    let _ = std::fs::remove_dir_all(path.parent().unwrap());
}

#[test]
fn compact_pages_keep_row_and_column_gap() {
    let tree = build_tree(
        "<html><head><style>\
         .r { display: flex; gap: 10px; row-gap: 20px; column-gap: 30px; }\
         </style></head><body><div class='r'><span></span></div></body></html>",
        Path::new("."),
        (200, 100),
    )
    .expect("tree");
    assert!(!tree.detailed, "the page stays on the compact schema");
    let path = temp_blob("gaps");
    tree.write_blob(&path).unwrap();
    let blob = std::fs::read(&path).unwrap();
    let (nodes, _) = section(&blob, 1).expect("nodes section");
    let base = nodes + NODE_RECORD_SIZE;
    assert_eq!(f32_at(&blob, base + 120), 20.0, "row-gap longhand");
    assert_eq!(f32_at(&blob, base + 124), 30.0, "column-gap longhand");

    let _ = std::fs::remove_dir_all(path.parent().unwrap());
}
