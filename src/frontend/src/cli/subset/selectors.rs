//! Selector grammar for the `subset v1` contract.
//!
//! Split out of `cli/subset.rs` so the property and selector grammars stay
//! separate modules under the file-size policy. Nothing here is exported
//! outside the crate.

use std::path::Path;

use crate::parse::css::{has_argument_supported, parse_an_plus_b};

use super::Diagnostic;

/// Accepted pseudo-classes. `:root` and the structural ones are already
/// resolved by the engine; the first four are the states named by the
/// contract. `:nth-child()`/`:nth-of-type()` are validated separately because
/// their argument grammar decides support.
const ALLOWED_PSEUDO_CLASSES: [&str; 13] = [
    "hover",
    "active",
    "focus",
    "disabled",
    "root",
    "first-child",
    "last-child",
    "only-child",
    "focus-visible",
    "focus-within",
    "nth-child",
    "nth-of-type",
    "has",
];

/// `:nth-of-type()` shares the `:nth-child()` argument grammar.
const NTH_OF_TYPE: &str = "nth-of-type";

/// State pseudo-classes supported by blob v6, local to the diagnostic.
const HOOK_STATE_HOVER: u8 = 1 << 0;
const HOOK_STATE_ACTIVE: u8 = 1 << 1;
const HOOK_STATE_FOCUS: u8 = 1 << 2;
const HOOK_STATE_DISABLED: u8 = 1 << 3;
const HOOK_STATE_FOCUS_VISIBLE: u8 = 1 << 4;
const HOOK_STATE_FOCUS_WITHIN: u8 = 1 << 5;

fn hook_state_bit(name: &str) -> Option<u8> {
    match name {
        "hover" => Some(HOOK_STATE_HOVER),
        "active" => Some(HOOK_STATE_ACTIVE),
        "focus" => Some(HOOK_STATE_FOCUS),
        "disabled" => Some(HOOK_STATE_DISABLED),
        "focus-visible" => Some(HOOK_STATE_FOCUS_VISIBLE),
        "focus-within" => Some(HOOK_STATE_FOCUS_WITHIN),
        _ => None,
    }
}

/// Splits a selector prelude at top-level commas, keeping brackets, strings and
/// pseudo-class arguments intact.
fn split_selector_groups(selector: &str) -> Vec<&str> {
    let bytes = selector.as_bytes();
    let mut groups = Vec::new();
    let mut start = 0usize;
    let mut index = 0usize;
    while index < bytes.len() {
        match bytes[index] {
            b'\\' => index += 2,
            b'"' | b'\'' => {
                let quote = bytes[index];
                index += 1;
                while index < bytes.len() {
                    if bytes[index] == b'\\' {
                        index += 2;
                        continue;
                    }
                    if bytes[index] == quote {
                        index += 1;
                        break;
                    }
                    index += 1;
                }
            }
            b'[' => index = skip_bracket(bytes, index),
            b'(' => index = skip_balanced(bytes, index),
            b',' => {
                let group = selector[start..index].trim();
                if !group.is_empty() {
                    groups.push(group);
                }
                start = index + 1;
                index += 1;
            }
            _ => index += 1,
        }
    }
    let group = selector[start..].trim();
    if !group.is_empty() {
        groups.push(group);
    }
    groups
}

/// State pseudos of one selector group split by position: the returned
/// `(subject, ancestor)` lists keep source order. The subject is the last
/// compound; anything before the last top-level combinator is an ancestor.
fn split_state_pseudos(group: &str) -> (Vec<String>, Vec<String>) {
    let bytes = group.as_bytes();
    let mut subject = Vec::new();
    let mut ancestor = Vec::new();
    let mut found: Vec<(usize, String)> = Vec::new();
    let mut subject_start = 0usize;
    let mut index = 0usize;
    while index < bytes.len() {
        match bytes[index] {
            b'\\' => index += 2,
            b'"' | b'\'' => {
                let quote = bytes[index];
                index += 1;
                while index < bytes.len() {
                    if bytes[index] == b'\\' {
                        index += 2;
                        continue;
                    }
                    if bytes[index] == quote {
                        index += 1;
                        break;
                    }
                    index += 1;
                }
            }
            b'[' => index = skip_bracket(bytes, index),
            b'>' => {
                subject_start = index + 1;
                index += 1;
            }
            byte if byte.is_ascii_whitespace() => {
                // Only whitespace followed by another compound is a descendant
                // combinator; trailing whitespace must not move the subject.
                let mut look = index + 1;
                while look < bytes.len() && bytes[look].is_ascii_whitespace() {
                    look += 1;
                }
                if look < bytes.len() {
                    subject_start = look;
                }
                index += 1;
            }
            b':' => {
                let doubled = index + 1 < bytes.len() && bytes[index + 1] == b':';
                let pseudo_start = index;
                index += if doubled { 2 } else { 1 };
                let name_start = index;
                while index < bytes.len() && is_ident_byte(bytes[index]) {
                    index += 1;
                }
                let name = group[name_start..index].to_ascii_lowercase();
                if !doubled && hook_state_bit(&name).is_some() {
                    found.push((pseudo_start, name));
                }
                if index < bytes.len() && bytes[index] == b'(' {
                    index = skip_balanced(bytes, index);
                }
            }
            _ => index += 1,
        }
    }
    for (position, name) in found {
        if position >= subject_start {
            subject.push(name);
        } else {
            ancestor.push(name);
        }
    }
    (subject, ancestor)
}

/// True when every selector in the list applies its declarations only while a
/// state pseudo is active (so declarations are scoped to a state style).
pub(super) fn selector_is_state_scoped(selector: &str) -> bool {
    let groups = split_selector_groups(selector);
    !groups.is_empty()
        && groups
            .iter()
            .all(|group| !split_state_pseudos(group).0.is_empty())
}

fn skip_bracket(bytes: &[u8], mut index: usize) -> usize {
    index += 1;
    while index < bytes.len() {
        match bytes[index] {
            b'\\' => index += 2,
            b'"' | b'\'' => {
                let quote = bytes[index];
                index += 1;
                while index < bytes.len() {
                    if bytes[index] == b'\\' {
                        index += 2;
                        continue;
                    }
                    if bytes[index] == quote {
                        index += 1;
                        break;
                    }
                    index += 1;
                }
            }
            b']' => return index + 1,
            _ => index += 1,
        }
    }
    index
}

pub(super) fn check_selector(
    selector: &str,
    path: &Path,
    line: u32,
    diagnostics: &mut Vec<Diagnostic>,
) -> bool {
    let bytes = selector.as_bytes();
    let mut unsupported = false;
    // Blob v6 only carries state overrides on the subject compound. A state
    // pseudo on an ancestor compound is very common CSS (`.card:hover .label`)
    // but this runtime cannot model it: it would compile nothing or the wrong
    // node's state. Reject it explicitly instead of accepting silently.
    for group in split_selector_groups(selector) {
        let (_, ancestor_states) = split_state_pseudos(group);
        for name in ancestor_states {
            diagnostics.push(Diagnostic::new(
                path,
                line,
                Some(format!("selector '{selector}'")),
                format!(
                    "pseudo-clase de estado ':{name}' en un compuesto ancestro no soportada en \
                     esta lane: el estado solo se aplica al compuesto sujeto (p. ej. \
                     '.card:hover .label' no se compila)"
                ),
            ));
            unsupported = true;
        }
    }
    let mut index = 0usize;
    let mut state_bits = 0u8;
    while index < bytes.len() {
        match bytes[index] {
            b',' => {
                // One state per rule is the supported contract; `:hover:active`
                // is the press combination and is therefore allowed.
                if report_state_combination(selector, path, line, state_bits, diagnostics) {
                    unsupported = true;
                }
                state_bits = 0;
                index += 1;
            }
            b'\\' => index += 2,
            b'"' | b'\'' => {
                let quote = bytes[index];
                index += 1;
                while index < bytes.len() {
                    if bytes[index] == b'\\' {
                        index += 2;
                        continue;
                    }
                    if bytes[index] == quote {
                        index += 1;
                        break;
                    }
                    index += 1;
                }
            }
            b'[' => {
                index += 1;
                while index < bytes.len() && bytes[index] != b']' {
                    if bytes[index] == b'"' || bytes[index] == b'\'' {
                        let quote = bytes[index];
                        index += 1;
                        while index < bytes.len() && bytes[index] != quote {
                            if bytes[index] == b'\\' {
                                index += 1;
                            }
                            index += 1;
                        }
                    }
                    index += 1;
                }
                index += 1;
            }
            b':' => {
                let doubled = index + 1 < bytes.len() && bytes[index + 1] == b':';
                index += if doubled { 2 } else { 1 };
                let name_start = index;
                while index < bytes.len() && is_ident_byte(bytes[index]) {
                    index += 1;
                }
                let name = selector[name_start..index].to_ascii_lowercase();
                let mut argument: Option<&str> = None;
                if index < bytes.len() && bytes[index] == b'(' {
                    let open = index;
                    let after = skip_balanced(bytes, index);
                    if after > open + 1 && after <= bytes.len() && bytes[after - 1] == b')' {
                        argument = Some(&selector[open + 1..after - 1]);
                    }
                    index = after;
                }
                if doubled {
                    diagnostics.push(Diagnostic::new(
                        path,
                        line,
                        Some(format!("selector '{selector}'")),
                        format!(
                            "pseudo-elemento '::{name}' no soportado por subset v1 (fuera de v1)"
                        ),
                    ));
                    unsupported = true;
                } else if name == "checked" {
                    diagnostics.push(Diagnostic::new(
                        path,
                        line,
                        Some(format!("selector '{selector}'")),
                        "pseudo-clase ':checked' diferida: no hay widget checkbox/radio en esta \
                         lane (no se simula)"
                            .to_string(),
                    ));
                    unsupported = true;
                } else if !ALLOWED_PSEUDO_CLASSES.contains(&name.as_str()) {
                    diagnostics.push(Diagnostic::new(
                        path,
                        line,
                        Some(format!("selector '{selector}'")),
                        format!("pseudo-clase ':{name}' no soportada por subset v1"),
                    ));
                    unsupported = true;
                } else if name == "nth-child" || name == NTH_OF_TYPE {
                    let supported = argument.is_some_and(nth_argument_supported);
                    if !supported {
                        diagnostics.push(Diagnostic::new(
                            path,
                            line,
                            Some(format!("selector '{selector}'")),
                            format!(
                                "forma no soportada en ':{name}()': usa an+b, odd, even o un \
                                 entero (las variantes con 'of', 'nth-last-*' y otros argumentos \
                                 no se compilan)"
                            ),
                        ));
                        unsupported = true;
                    }
                } else if name == "has" {
                    if !argument.is_some_and(has_argument_supported) {
                        diagnostics.push(Diagnostic::new(
                            path,
                            line,
                            Some(format!("selector '{selector}'")),
                            "forma no soportada en ':has()': solo un compuesto simple, \
                             opcionalmente con el combinador hijo '>' (p. ej. ':has(.x)' o \
                             ':has(> .x)'); listas, combinadores internos, estados y ':has' \
                             anidado se descartan"
                                .to_string(),
                        ));
                        unsupported = true;
                    }
                } else if let Some(bit) = hook_state_bit(&name) {
                    state_bits |= bit;
                }
            }
            b'+' | b'~' => {
                diagnostics.push(Diagnostic::new(
                    path,
                    line,
                    Some(format!("selector '{selector}'")),
                    format!(
                        "combinador '{}' no soportado por subset v1",
                        bytes[index] as char
                    ),
                ));
                unsupported = true;
                index += 1;
            }
            _ => index += 1,
        }
    }
    if report_state_combination(selector, path, line, state_bits, diagnostics) {
        unsupported = true;
    }
    unsupported
}

fn report_state_combination(
    selector: &str,
    path: &Path,
    line: u32,
    state_bits: u8,
    diagnostics: &mut Vec<Diagnostic>,
) -> bool {
    if state_bits.count_ones() <= 1 || state_bits == (HOOK_STATE_HOVER | HOOK_STATE_ACTIVE) {
        return false;
    }
    diagnostics.push(Diagnostic::new(
        path,
        line,
        Some(format!("selector '{selector}'")),
        "combinacion de pseudo-clases de estado no soportada en esta lane \
         (solo una por regla; :hover:active forma el estilo press)"
            .to_string(),
    ));
    true
}

fn is_ident_byte(byte: u8) -> bool {
    byte.is_ascii_alphanumeric() || byte == b'-' || byte == b'_' || byte >= 0x80
}

/// The subset accepts exactly the An+B forms the selector parser compiles.
fn nth_argument_supported(argument: &str) -> bool {
    parse_an_plus_b(argument).is_some()
}

fn skip_balanced(bytes: &[u8], mut index: usize) -> usize {
    let mut depth = 0i32;
    while index < bytes.len() {
        match bytes[index] {
            b'(' => depth += 1,
            b')' => {
                depth -= 1;
                if depth == 0 {
                    return index + 1;
                }
            }
            b'"' | b'\'' => {
                let quote = bytes[index];
                index += 1;
                while index < bytes.len() && bytes[index] != quote {
                    if bytes[index] == b'\\' {
                        index += 1;
                    }
                    index += 1;
                }
            }
            _ => {}
        }
        index += 1;
    }
    index
}
