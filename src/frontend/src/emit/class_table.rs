//! Blob v8 class model: CLASSES, RULES and TOKENS.
//!
//! Step 1 of the v8 plan: the compiler emits the tables, the runtime validates
//! them and stores them, and nothing applies them to rendering yet. A rule only
//! contributes when its whole selector is a single class (.name): the runtime
//! toggles one class at a time and cannot re-evaluate id/tag, descendant or
//! multi-class conditions. Those selectors are already resolved per node by the
//! compile-time cascade.
//!
//! Values are interpreted by [class_values]; this module owns the tables,
//! the stable ids and the token map.

use std::collections::{BTreeSet, HashMap, HashSet};

use crate::parse::css::{Rule, Selector, Simple};
use crate::parse::dom::Dom;
use crate::style::vars::{
    first_var_name, has_var_function, is_custom_property, resolve_custom_properties,
    substitute_vars,
};

use super::class_values::{interpret, FLAG_TOKEN};

/// Fixed class capacity of blob v8. Must match WN_BLOB_MAX_CLASSES.
pub(crate) const MAX_CLASSES: usize = 448;
/// Per-node mask words (32-bit, little-endian). Must match
/// WN_BLOB_CLASS_MASK_WORDS.
pub(crate) const CLASS_MASK_WORDS: usize = 14;
/// Global token cap of blob v8. Must match WN_BLOB_MAX_TOKENS.
pub(crate) const MAX_TOKENS: usize = 1024;

/// One interpreted declaration. The text field is only used by font-family;
/// the writer interns it into the string pool and uses the resulting offset.
#[derive(Debug, Clone)]
pub(crate) struct ClassDecl {
    pub(crate) property: u16,
    pub(crate) flags: u16,
    pub(crate) value_a: u32,
    pub(crate) value_b: u32,
    /// Blob v10: 1-based TOKENS id the declaration used, 0 = none. The value
    /// above is still the compile-time resolution, so today's rendering does
    /// not depend on the table; a later `wn_app_set_token` re-resolves only
    /// the declarations that carry an id.
    pub(crate) token_id: u32,
    pub(crate) text: String,
}

/// One class -> declaration run record.
#[derive(Debug, Clone)]
pub(crate) struct ClassRule {
    pub(crate) class_id: u32,
    pub(crate) decl_offset: u32,
    pub(crate) decl_count: u16,
    pub(crate) specificity: u16,
}

#[derive(Debug, Clone)]
pub(crate) struct ClassEntry {
    pub(crate) name: String,
    pub(crate) id: u32,
}

#[derive(Debug, Clone)]
pub(crate) struct TokenEntry {
    pub(crate) name: String,
    pub(crate) value: String,
}

/// The three v8 tables in their pre-serialization form.
#[derive(Debug, Clone, Default)]
pub(crate) struct ClassTable {
    /// Sorted by name; the id is the index + 1.
    pub(crate) classes: Vec<ClassEntry>,
    /// Sorted by class id (source order inside one class).
    pub(crate) rules: Vec<ClassRule>,
    pub(crate) decls: Vec<ClassDecl>,
    /// Sorted by name.
    pub(crate) tokens: Vec<TokenEntry>,
}

impl ClassTable {
    pub(crate) fn class_id(&self, name: &str) -> Option<u32> {
        self.classes
            .binary_search_by(|entry| entry.name.as_str().cmp(name))
            .ok()
            .map(|index| index as u32 + 1)
    }
}

/// The class name when the whole selector is exactly one .name.
fn single_class_subject(selector: &Selector) -> Option<&str> {
    if selector.parts.len() != 1 || selector.parts[0].1.simples.len() != 1 {
        return None;
    }
    match &selector.parts[0].1.simples[0] {
        Simple::Class(name) => Some(name.as_str()),
        _ => None,
    }
}

/// True when the selector is exactly :root: the only place v8 reads global
/// custom properties from.
fn is_root_only(selector: &Selector) -> bool {
    selector.parts.len() == 1
        && selector.parts[0].1.simples.len() == 1
        && matches!(&selector.parts[0].1.simples[0], Simple::Pseudo(name) if name == "root")
}

/// Builds the class model from the DOM and the parsed rules. Fails when the
/// document declares more classes than the format can carry.
pub(crate) fn build(dom: &Dom, rules: &[Rule]) -> Result<ClassTable, String> {
    let mut names: BTreeSet<String> = BTreeSet::new();
    for id in dom.preorder() {
        for class in dom.nodes[id].classes() {
            names.insert(class.to_string());
        }
    }
    for rule in rules {
        if let Some(name) = single_class_subject(&rule.selector) {
            names.insert(name.to_string());
        }
    }
    if names.len() > MAX_CLASSES {
        return Err(format!(
            "the document declares {} classes; blob v8 carries at most {}",
            names.len(),
            MAX_CLASSES
        ));
    }
    let classes: Vec<ClassEntry> = names
        .into_iter()
        .enumerate()
        .map(|(index, name)| ClassEntry {
            name,
            id: index as u32 + 1,
        })
        .collect();

    let mut table = ClassTable {
        classes,
        ..ClassTable::default()
    };
    // Tokens are built first: every rule declaration may carry a token id that
    // only exists once the (sorted) token table is known.
    table.tokens = build_tokens(rules);
    if table.tokens.len() > MAX_TOKENS {
        return Err(format!(
            "the document declares {} :root custom properties; blob v8 carries at most {}",
            table.tokens.len(),
            MAX_TOKENS
        ));
    }
    let token_values: HashMap<String, String> = table
        .tokens
        .iter()
        .map(|token| (token.name.clone(), token.value.clone()))
        .collect();
    let token_ids: HashMap<&str, u32> = table
        .tokens
        .iter()
        .enumerate()
        .map(|(index, token)| (token.name.as_str(), index as u32 + 1))
        .collect();
    for rule in rules {
        let Some(name) = single_class_subject(&rule.selector) else {
            continue;
        };
        let class_id = table
            .class_id(name)
            .ok_or_else(|| format!("internal: class '{name}' missing from the class table"))?;
        let start = table.decls.len();
        for declaration in &rule.declarations {
            let (value, token_id) =
                resolve_declaration(&declaration.value, &token_values, &token_ids);
            for mut interpreted in interpret(&declaration.name, &value, declaration.important) {
                interpreted.token_id = token_id;
                if token_id != 0 {
                    interpreted.flags |= FLAG_TOKEN;
                }
                table.decls.push(interpreted);
            }
        }
        if table.decls.len() == start {
            continue;
        }
        let run = table.decls.len() - start;
        if run > usize::from(u16::MAX) {
            return Err(format!(
                "rule for class '{name}' expands to {run} declarations; blob v8 stores at most {}",
                u16::MAX
            ));
        }
        table.rules.push(ClassRule {
            class_id,
            decl_offset: start as u32,
            decl_count: run as u16,
            specificity: packed_specificity(rule),
        });
    }
    table.rules.sort_by_key(|rule| rule.class_id);
    Ok(table)
}

/// Blob v10: substitutes the global `:root` tokens into a rule declaration and
/// reports the first token it referenced. Without a `var()` the value is kept
/// verbatim and the id is 0, so every v8 rule stays byte-identical.
fn resolve_declaration(
    value: &str,
    token_values: &HashMap<String, String>,
    token_ids: &HashMap<&str, u32>,
) -> (String, u32) {
    if !has_var_function(value) {
        return (value.to_string(), 0);
    }
    let token_id = first_var_name(value)
        .and_then(|name| token_ids.get(name).copied())
        .unwrap_or(0);
    let resolved = substitute_vars(value, token_values).unwrap_or_else(|| value.to_string());
    (resolved, token_id)
}

/// (ids << 8) | (classes << 4) | (types), each nibble clamped to 15.
fn packed_specificity(rule: &Rule) -> u16 {
    let (ids, classes, types) = rule.selector.specificity();
    let ids = ids.min(15) as u16;
    let classes = classes.min(15) as u16;
    let types = types.min(15) as u16;
    (ids << 8) | (classes << 4) | types
}

/// Global custom properties declared on :root, already var()-substituted.
fn build_tokens(rules: &[Rule]) -> Vec<TokenEntry> {
    let mut raw: HashMap<String, String> = HashMap::new();
    let mut important: HashSet<String> = HashSet::new();
    for rule in rules {
        if !is_root_only(&rule.selector) {
            continue;
        }
        for declaration in &rule.declarations {
            if !is_custom_property(&declaration.name) {
                continue;
            }
            if declaration.important {
                raw.insert(declaration.name.clone(), declaration.value.clone());
                important.insert(declaration.name.clone());
            } else if !important.contains(&declaration.name) {
                raw.insert(declaration.name.clone(), declaration.value.clone());
            }
        }
    }
    let resolved = resolve_custom_properties(&raw);
    let mut tokens: Vec<TokenEntry> = resolved
        .into_iter()
        .filter(|(_, value)| !value.is_empty())
        .map(|(name, value)| TokenEntry { name, value })
        .collect();
    tokens.sort_by(|left, right| left.name.cmp(&right.name));
    tokens
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::parse::css::parse_stylesheets;
    use crate::parse::dom::parse_html;

    fn build_for(html: &str, css: &str) -> ClassTable {
        let document = parse_html(html);
        let rules = parse_stylesheets(&[css.to_string()]);
        build(&document, &rules).expect("class table")
    }

    #[test]
    fn classes_are_sorted_and_ids_start_at_one() {
        let table = build_for(
            "<html><body><div class='beta alpha'></div></body></html>",
            ".alpha { color: #ff0000 } .beta { color: #00ff00 } .gamma { color: #0000ff }",
        );
        let names: Vec<&str> = table
            .classes
            .iter()
            .map(|entry| entry.name.as_str())
            .collect();
        assert_eq!(names, ["alpha", "beta", "gamma"]);
        assert_eq!(table.class_id("alpha"), Some(1));
        assert_eq!(table.class_id("gamma"), Some(3));
        assert_eq!(table.class_id("missing"), None);
    }

    #[test]
    fn only_single_class_subjects_contribute_rules() {
        let table = build_for(
            "<html><body><div class='a'><span class='b'></span></div></body></html>",
            ".a { color: #112233 } .b.c { color: #445566 } .a .b { color: #778899 } #x { color: #000000 } div.a { color: #abcdef }",
        );
        let rules: Vec<u32> = table.rules.iter().map(|rule| rule.class_id).collect();
        assert_eq!(rules, [1]);
        assert_eq!(table.decls.len(), 1);
        assert_eq!(table.decls[0].value_a, 0xFF11_2233);
        assert_eq!(table.rules[0].decl_count, 1);
    }

    #[test]
    fn classes_from_the_dom_are_included_even_without_rules() {
        let table = build_for(
            "<html><body><div class='unused-a'></div></body></html>",
            ".other { color: #000000 }",
        );
        assert_eq!(table.class_id("unused-a"), Some(2));
        assert_eq!(table.class_id("other"), Some(1));
        assert_eq!(table.rules.len(), 1);
        assert_eq!(table.rules[0].class_id, 1);
    }

    #[test]
    fn root_custom_properties_become_tokens() {
        let table = build_for(
            "<html><body><div class='a'></div></body></html>",
            ":root { --ink: #112233; --paper: var(--ink); } .a { color: var(--ink) }",
        );
        let tokens: Vec<(&str, &str)> = table
            .tokens
            .iter()
            .map(|token| (token.name.as_str(), token.value.as_str()))
            .collect();
        assert_eq!(tokens, [("--ink", "#112233"), ("--paper", "#112233")]);
    }

    #[test]
    fn class_cap_is_enforced() {
        let mut css = String::new();
        for index in 0..(MAX_CLASSES + 1) {
            css.push_str(&format!(".c{index} {{ color: #000000 }} "));
        }
        let document = parse_html("<html><body><div class='x'></div></body></html>");
        let rules = parse_stylesheets(&[css]);
        let error = build(&document, &rules).expect_err("cap");
        assert!(error.contains("at most"));
    }
}
