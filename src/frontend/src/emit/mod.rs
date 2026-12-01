//! Emission of the pre-layout tree and the `.wnui` blob.

pub(crate) mod blob;
pub(crate) mod blob_box;
pub(crate) mod blob_fill;
pub(crate) mod class_table;
pub(crate) mod class_values;
pub(crate) mod emit;
pub(crate) mod format;
pub(crate) mod tree_values;
pub(crate) mod ui_tree;

pub(crate) use self::emit::round_py;
