//! Blob v11 identity header.
//!
//! The public version is the contract number; the schema id describes the
//! layout and must be identical for every document compiled by the same build,
//! regardless of its content. The build id identifies the compiler build.

use std::path::{Path, PathBuf};

use frontend_rust::{build_id, build_tree, schema_id, BLOB_VERSION, HEADER_SIZE};

fn temp_blob(name: &str) -> PathBuf {
    let dir = std::env::temp_dir().join(format!("wn-v11-{}-{}", name, std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    dir.join("app.wnui")
}

fn u32_at(blob: &[u8], offset: usize) -> u32 {
    u32::from_le_bytes(blob[offset..offset + 4].try_into().unwrap())
}

fn emit(html: &str, name: &str) -> Vec<u8> {
    let tree = build_tree(html, Path::new("."), (200, 100)).expect("tree");
    let path = temp_blob(name);
    tree.write_blob(&path).unwrap();
    let blob = std::fs::read(&path).unwrap();
    let _ = std::fs::remove_dir_all(path.parent().unwrap());
    blob
}

#[test]
fn header_carries_the_version_schema_and_build_identity() {
    let blob = emit("<html><body><div></div></body></html>", "header");
    assert_eq!(HEADER_SIZE, 52, "v11 header");
    assert_eq!(u32_at(&blob, 0), 0x4955_4E57, "magic");
    assert_eq!(u32_at(&blob, 4), BLOB_VERSION, "version");
    assert_eq!(&blob[28..44], &schema_id(), "schema id");
    assert_eq!(u32_at(&blob, 44), build_id(), "build id");
    assert_eq!(u32_at(&blob, 48), 0, "reserved");
    let section_count = u32_at(&blob, 8) as usize;
    assert!(
        HEADER_SIZE + section_count * 16 <= blob.len(),
        "section table starts at the new header size"
    );
    assert_eq!(
        u32_at(&blob, HEADER_SIZE),
        1,
        "first section is NODES"
    );
}

#[test]
fn two_builds_of_the_same_tree_share_the_schema_id() {
    let html = "<html><head><style>.a { width: 10px; }</style></head>\
                <body><div class='a'></div></body></html>";
    let first = emit(html, "stable-a");
    let second = emit(html, "stable-b");
    assert_eq!(&first[28..44], &second[28..44], "same tree, same schema");
    assert_eq!(&first[28..44], &schema_id());
    assert_eq!(first, second, "the emission itself stays deterministic");
}

#[test]
fn the_schema_id_does_not_depend_on_the_document() {
    let plain = emit("<html><body><div></div></body></html>", "plain");
    let rich = emit(
        "<html><head><style>\
         #g { background: linear-gradient(to right, #ff0000, #0000ff); }\
         #a { aspect-ratio: 4 / 3; }\
         </style></head><body><div id='g'></div><div id='a'></div></body></html>",
        "rich",
    );
    assert_eq!(&plain[28..44], &rich[28..44], "schema describes the format");
}
