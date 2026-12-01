//! `subset v1` contract diagnostics (`docs/subset-v1.md`).
//!
//! It only inspects the input HTML/CSS: it takes no part in the cascade or the
//! emission, so the output never changes. Diagnostics carry file and line
//! (CSS via `cssparser`; HTML via a dedicated tag scanner) and a readable
//! context (selector, property or tag).
//!
//! Default mode: warnings and the pipeline continues (compatibility).
//! `--strict-subset`: errors and exit != 0 on any feature outside the
//! contract. `--pilot`: allows the v2 pilot extensions (`display: grid`,
//! `grid-*`, `overflow: auto|scroll`, `object-fit`) and the v3 ones
//! (`box-shadow`, per-side properties, `min/max-*` and `em/rem/vh/vw` units);
//! without the flag they are reported as extensions and `--strict-subset`
//! rejects them.

use std::collections::HashSet;
use std::fs;
use std::path::Path;

use cssparser::{Delimiter, ParseError, Parser, ParserInput, Token};

use crate::style::vars::collect_custom_property_definitions;

mod properties;
mod selectors;
mod values;

/// Tags of the v1 subset. `input` is the v2 pilot extension (text input
/// widget, `ui-tree/3`) and is diagnosed without `--pilot`. `video` is the
/// blob v7 replaced element (docs/media-v1.md); it has no decoder dependency.
const SUPPORTED_TAGS: [&str; 21] = [
    "html", "head", "body", "div", "span", "p", "h1", "h2", "h3", "h4", "h5", "h6", "button",
    "img", "input", "video", "ul", "ol", "li", "link", "style",
];

/// Tags the contract explicitly names as outside v1.
const OUT_OF_V1_TAGS: [&str; 12] = [
    "script", "iframe", "form", "select", "table", "canvas", "audio", "svg", "template", "slot",
    "object", "embed",
];

/// Attributes accepted on any supported tag.
const GLOBAL_ATTRIBUTES: [&str; 8] = [
    "id",
    "class",
    "style",
    "data-hover",
    "data-press",
    "data-selected",
    "data-action",
    "title",
];

#[derive(Debug, Clone)]
pub struct Diagnostic {
    pub file: String,
    pub line: Option<u32>,
    pub context: Option<String>,
    pub message: String,
}

impl Diagnostic {
    pub(super) fn new(file: &Path, line: u32, context: Option<String>, message: String) -> Self {
        Diagnostic {
            file: file.display().to_string(),
            line: Some(line),
            context,
            message,
        }
    }

    pub fn render(&self, strict: bool) -> String {
        let level = if strict { "error" } else { "warning" };
        let location = match self.line {
            Some(line) => format!("{}:{}", self.file, line),
            None => self.file.clone(),
        };
        let context = self
            .context
            .as_ref()
            .map(|value| format!(" [{value}]"))
            .unwrap_or_default();
        format!("{level}[subset] {location}: {}{context}", self.message)
    }
}

pub fn print_diagnostics(diagnostics: &[Diagnostic], strict: bool) {
    for diagnostic in diagnostics {
        eprintln!("{}", diagnostic.render(strict));
    }
    if !diagnostics.is_empty() {
        let what = if diagnostics.len() == 1 {
            "diagnostico"
        } else {
            "diagnosticos"
        };
        let mode = if strict {
            "modo estricto: exit != 0"
        } else {
            "solo warnings: se continua"
        };
        eprintln!("subset v1: {} {} ({})", diagnostics.len(), what, mode);
    }
}

/// Checks a full HTML document and every stylesheet it references.
/// Variant without the pilot flag (tests and callers that omit `--pilot`).
#[allow(dead_code)]
pub(crate) fn check_document(html: &str, html_path: &Path, base_dir: &Path) -> Vec<Diagnostic> {
    check_document_pilot(html, html_path, base_dir, false)
}

/// Same as [`check_document`] but with the v2 pilot extensions:
/// `display: grid`, scroll (`overflow: auto|scroll`), `grid-*` and `object-fit`
/// stop being diagnosed when `pilot` is `true`.
pub fn check_document_pilot(
    html: &str,
    html_path: &Path,
    base_dir: &Path,
    pilot: bool,
) -> Vec<Diagnostic> {
    // `var(--token)` diagnostics need the document-wide set of declared custom
    // properties: a token may live in a `<style>`, an inline `style=""` or a
    // linked stylesheet that is checked before or after the reference.
    let defined = document_custom_properties(html, base_dir);
    let mut scanner = HtmlScanner {
        html,
        bytes: html.as_bytes(),
        path: html_path,
        base_dir,
        pilot,
        defined: &defined,
        pos: 0,
        line: 1,
        diagnostics: Vec::new(),
    };
    scanner.scan();
    scanner.diagnostics
}

/// Best-effort lexical scan of every custom property declaration in the
/// document and its local stylesheets. Over-approximating only avoids false
/// `undefined token` diagnostics.
fn document_custom_properties(html: &str, base_dir: &Path) -> HashSet<String> {
    let mut defined = HashSet::new();
    collect_custom_property_definitions(html, &mut defined);
    let document = crate::parse::dom::parse_html(html);
    if let Ok(texts) = crate::parse::dom::stylesheet_texts(&document, base_dir) {
        for text in &texts {
            collect_custom_property_definitions(text, &mut defined);
        }
    }
    defined
}

// ------------------------------------------------------------------- HTML

struct HtmlScanner<'a> {
    html: &'a str,
    bytes: &'a [u8],
    path: &'a Path,
    base_dir: &'a Path,
    /// v2 pilot extensions allowed (`--pilot`).
    pilot: bool,
    /// Document-wide custom property names (`var()` diagnostics).
    defined: &'a HashSet<String>,
    pos: usize,
    line: u32,
    diagnostics: Vec<Diagnostic>,
}

impl<'a> HtmlScanner<'a> {
    fn push(&mut self, line: u32, context: Option<String>, message: String) {
        self.diagnostics
            .push(Diagnostic::new(self.path, line, context, message));
    }

    fn starts_with(&self, needle: &[u8]) -> bool {
        self.pos + needle.len() <= self.bytes.len()
            && &self.bytes[self.pos..self.pos + needle.len()] == needle
    }

    fn advance_to(&mut self, end: usize) {
        let end = end.min(self.bytes.len());
        if end <= self.pos {
            return;
        }
        self.line += self.bytes[self.pos..end]
            .iter()
            .filter(|byte| **byte == b'\n')
            .count() as u32;
        self.pos = end;
    }

    fn skip_ws(&mut self) {
        while self.pos < self.bytes.len() && self.bytes[self.pos].is_ascii_whitespace() {
            if self.bytes[self.pos] == b'\n' {
                self.line += 1;
            }
            self.pos += 1;
        }
    }

    fn scan(&mut self) {
        while self.pos < self.bytes.len() {
            if self.bytes[self.pos] != b'<' {
                let mut next = self.pos;
                while next < self.bytes.len() && self.bytes[next] != b'<' {
                    next += 1;
                }
                self.advance_to(next);
                continue;
            }
            if self.starts_with(b"<!--") {
                match find_bytes(self.bytes, b"-->", self.pos + 4) {
                    Some(end) => self.advance_to(end + 3),
                    None => self.advance_to(self.bytes.len()),
                }
                continue;
            }
            if self.starts_with(b"</") {
                match find_byte(self.bytes, b'>', self.pos + 2) {
                    Some(end) => self.advance_to(end + 1),
                    None => self.advance_to(self.bytes.len()),
                }
                continue;
            }
            if self.starts_with(b"<!") || self.starts_with(b"<?") {
                match find_byte(self.bytes, b'>', self.pos + 2) {
                    Some(end) => self.advance_to(end + 1),
                    None => self.advance_to(self.bytes.len()),
                }
                continue;
            }
            self.start_tag();
        }
    }

    fn start_tag(&mut self) {
        let tag_line = self.line;
        self.pos += 1; // '<'
        let name_start = self.pos;
        while self.pos < self.bytes.len() && !is_tag_name_end(self.bytes[self.pos]) {
            self.pos += 1;
        }
        let tag = self.html[name_start..self.pos].to_ascii_lowercase();
        let mut attrs: Vec<(String, String, u32)> = Vec::new();

        loop {
            self.skip_ws();
            if self.pos >= self.bytes.len() {
                break;
            }
            match self.bytes[self.pos] {
                b'>' => {
                    self.pos += 1;
                    break;
                }
                b'/' => {
                    self.pos += 1;
                    continue;
                }
                _ => {}
            }

            let attr_line = self.line;
            let attr_start = self.pos;
            while self.pos < self.bytes.len() && !is_attr_name_end(self.bytes[self.pos]) {
                self.pos += 1;
            }
            if self.pos == attr_start {
                // Odd byte (e.g. a stray quote): advance so the loop cannot spin.
                self.pos += 1;
                continue;
            }
            let name = self.html[attr_start..self.pos].to_ascii_lowercase();
            self.skip_ws();

            let mut value = String::new();
            if self.pos < self.bytes.len() && self.bytes[self.pos] == b'=' {
                self.pos += 1;
                self.skip_ws();
                if self.pos < self.bytes.len()
                    && (self.bytes[self.pos] == b'"' || self.bytes[self.pos] == b'\'')
                {
                    let quote = self.bytes[self.pos];
                    self.pos += 1;
                    let value_start = self.pos;
                    while self.pos < self.bytes.len() && self.bytes[self.pos] != quote {
                        if self.bytes[self.pos] == b'\n' {
                            self.line += 1;
                        }
                        self.pos += 1;
                    }
                    value = self.html[value_start..self.pos].to_string();
                    if self.pos < self.bytes.len() {
                        self.pos += 1;
                    }
                } else {
                    let value_start = self.pos;
                    while self.pos < self.bytes.len() {
                        let byte = self.bytes[self.pos];
                        if byte.is_ascii_whitespace() || byte == b'>' {
                            break;
                        }
                        self.pos += 1;
                    }
                    value = self.html[value_start..self.pos].to_string();
                }
            }
            attrs.push((name, value, attr_line));
        }

        self.check_tag(&tag, &attrs, tag_line);

        // In HTML the `/` flag is ignored on non-void elements: `<style />`,
        // `<script />`, `<iframe />`... still open raw-text content.
        if tag == "style" {
            self.consume_raw_text("style", true);
        } else if matches!(
            tag.as_str(),
            "script"
                | "textarea"
                | "title"
                | "iframe"
                | "noembed"
                | "noframes"
                | "xmp"
                | "plaintext"
        ) {
            self.consume_raw_text(&tag, false);
        }
    }

    fn consume_raw_text(&mut self, tag: &str, is_css: bool) {
        let content_start = self.pos;
        let content_line = self.line;
        let content_end =
            find_raw_text_end(self.bytes, tag, content_start).unwrap_or(self.bytes.len());
        if is_css {
            let content = self.html[content_start..content_end].to_string();
            check_stylesheet_with_defs(
                &content,
                self.path,
                content_line,
                self.pilot,
                self.defined,
                &mut self.diagnostics,
            );
        }
        self.advance_to(content_end);
    }

    fn check_tag(&mut self, tag: &str, attrs: &[(String, String, u32)], line: u32) {
        if !SUPPORTED_TAGS.contains(&tag) {
            let suffix = if OUT_OF_V1_TAGS.contains(&tag) {
                " (fuera de v1)"
            } else {
                ""
            };
            self.push(
                line,
                None,
                format!("etiqueta <{tag}> no soportada por subset v1{suffix}"),
            );
            // Attributes of an already-rejected tag add nothing.
            return;
        }

        if tag == "input" && !self.pilot {
            self.push(
                line,
                Some("<input>".to_string()),
                "<input> es una extension del piloto v2 (widget text input, ui-tree/3); usa --pilot para permitirla"
                    .to_string(),
            );
        }
        /* `<video>` without `src` is the host-bound player node (`src = 0`). */

        for (name, value, attr_line) in attrs {
            if !attribute_supported(tag, name) {
                self.push(
                    *attr_line,
                    Some(format!("<{tag}>")),
                    format!("atributo '{name}' no soportado por subset v1"),
                );
                continue;
            }
            match (tag, name.as_str()) {
                ("img", "src") => self.check_local_asset("src de <img>", value, *attr_line),
                ("video", "src") | ("video", "poster") => {
                    let label = if name == "src" {
                        "src de <video>"
                    } else {
                        "poster de <video>"
                    };
                    self.check_local_asset(label, value, *attr_line);
                    // docs/media-v1.md §1.1: any scheme is rejected, not only
                    // the remote/embedded forms the old subset knew about.
                    if value.contains("://") {
                        self.push(
                            *attr_line,
                            Some(format!("<video {name}>")),
                            format!(
                                "solo se aceptan rutas locales en <video> (sin esquema): '{value}'"
                            ),
                        );
                    }
                }
                ("video", "preload") => {
                    let lowered = value.trim().to_ascii_lowercase();
                    if !matches!(lowered.as_str(), "none" | "metadata" | "auto") {
                        self.push(
                            *attr_line,
                            Some("<video preload>".to_string()),
                            format!("preload '{value}' no soportado: usa none, metadata o auto"),
                        );
                    }
                }
                ("input", "type") => {
                    if !value.trim().eq_ignore_ascii_case("text") {
                        self.push(
                            *attr_line,
                            Some("<input>".to_string()),
                            format!(
                                "input type '{}' no soportado: el widget v1 solo edita type=\"text\"",
                                value.trim()
                            ),
                        );
                    }
                }
                ("input", "value") | ("input", "placeholder") => {
                    if !value.is_ascii() {
                        self.push(
                            *attr_line,
                            Some(format!("<input {name}>")),
                            "el text input v1 solo compone ASCII imprimible (32..126); el resto se descarta"
                                .to_string(),
                        );
                    }
                }
                ("input", "maxlength") => {
                    if value.trim().parse::<u32>().is_err() {
                        self.push(
                            *attr_line,
                            Some("<input maxlength>".to_string()),
                            format!("maxlength '{value}' no es un entero positivo"),
                        );
                    }
                }
                ("link", "href") => {
                    self.check_local_asset("href de <link>", value, *attr_line);
                    let is_sheet = attrs.iter().find(|(attr, _, _)| attr == "rel").map_or(
                        false,
                        |(_, rel, _)| {
                            rel.split_whitespace()
                                .any(|item| item.eq_ignore_ascii_case("stylesheet"))
                        },
                    );
                    if is_sheet {
                        if let Some((text, path)) = read_linked_stylesheet(value, self.base_dir) {
                            check_stylesheet_with_defs(
                                &text,
                                &path,
                                1,
                                self.pilot,
                                self.defined,
                                &mut self.diagnostics,
                            );
                        }
                    }
                }
                (_, "style") => {
                    let context = format!("style inline en <{tag}>");
                    check_inline_style_with_defs(
                        value,
                        self.path,
                        *attr_line,
                        &context,
                        self.pilot,
                        self.defined,
                        &mut self.diagnostics,
                    );
                }
                _ => {}
            }
        }
    }

    fn check_local_asset(&mut self, label: &str, value: &str, line: u32) {
        let lowered = value.trim().to_ascii_lowercase();
        let remote = lowered.starts_with("http:")
            || lowered.starts_with("https:")
            || lowered.starts_with("//")
            || lowered.starts_with("data:");
        if remote {
            self.push(
                line,
                Some(label.to_string()),
                format!(
                    "recurso remoto/embebido no permitido en v1 (solo archivos locales): '{value}'"
                ),
            );
        }
    }
}

fn attribute_supported(tag: &str, name: &str) -> bool {
    GLOBAL_ATTRIBUTES.contains(&name)
        // `alt`, `width` and `height` are part of the v2 `kind:image` node: the
        // runtime needs the alternative text and the intrinsic size. They are
        // additive to subset v1 (which only names `src`).
        || (tag == "img" && matches!(name, "src" | "alt" | "width" | "height"))
        // Blob v7 media intent: source, poster, presentational size hints and
        // the document flags. Codec/provider selection is not a document
        // concern, so no codec/type/crossorigin attribute exists.
        || (tag == "video"
            && matches!(
                name,
                "src" | "poster" | "width" | "height" | "controls" | "autoplay" | "muted"
                    | "loop" | "preload"
            ))
        || (tag == "input"
            && matches!(
                name,
                "type" | "value" | "placeholder" | "maxlength" | "disabled" | "readonly"
            ))
        || (tag == "link" && (name == "href" || name == "rel"))
        || (tag == "button" && name == "disabled")
}

fn is_tag_name_end(byte: u8) -> bool {
    byte.is_ascii_whitespace() || byte == b'/' || byte == b'>' || byte == b'<'
}

fn is_attr_name_end(byte: u8) -> bool {
    byte.is_ascii_whitespace() || byte == b'=' || byte == b'>' || byte == b'/' || byte == b'<'
}

fn find_byte(bytes: &[u8], needle: u8, from: usize) -> Option<usize> {
    if from >= bytes.len() {
        return None;
    }
    bytes[from..]
        .iter()
        .position(|byte| *byte == needle)
        .map(|offset| from + offset)
}

fn find_bytes(bytes: &[u8], needle: &[u8], from: usize) -> Option<usize> {
    if needle.is_empty() || from >= bytes.len() || needle.len() > bytes.len() - from {
        return None;
    }
    let last = bytes.len() - needle.len();
    let mut index = from;
    while index <= last {
        if &bytes[index..index + needle.len()] == needle {
            return Some(index);
        }
        index += 1;
    }
    None
}

fn find_ci(bytes: &[u8], needle: &[u8], from: usize) -> Option<usize> {
    if needle.is_empty() || from >= bytes.len() || needle.len() > bytes.len() - from {
        return None;
    }
    let last = bytes.len() - needle.len();
    let mut index = from;
    while index <= last {
        if bytes[index..index + needle.len()].eq_ignore_ascii_case(needle) {
            return Some(index);
        }
        index += 1;
    }
    None
}

/// Finds `</tag` followed by whitespace, `/` or `>` (the HTML end-tag rule).
fn find_raw_text_end(bytes: &[u8], tag: &str, from: usize) -> Option<usize> {
    let needle = format!("</{tag}");
    let mut index = from;
    while let Some(found) = find_ci(bytes, needle.as_bytes(), index) {
        let after = found + needle.len();
        if after >= bytes.len() {
            return Some(found);
        }
        match bytes[after] {
            b'>' | b'/' => return Some(found),
            byte if byte.is_ascii_whitespace() => return Some(found),
            _ => index = found + 1,
        }
    }
    None
}

// -------------------------------------------------------------------- CSS

/// Validates a stylesheet. `base_line` is the 1-based line of the first
/// character of `text` inside `path`; for CSS files it is 1 and for `<style>`
/// blocks it is the HTML line where the content starts.
/// Variant without the pilot flag (tests).
#[allow(dead_code)]
pub(crate) fn check_stylesheet(
    text: &str,
    path: &Path,
    base_line: u32,
    diagnostics: &mut Vec<Diagnostic>,
) {
    check_stylesheet_pilot(text, path, base_line, false, diagnostics)
}

/// Same as [`check_stylesheet`] but allowing the v2 pilot extensions.
pub(crate) fn check_stylesheet_pilot(
    text: &str,
    path: &Path,
    base_line: u32,
    pilot: bool,
    diagnostics: &mut Vec<Diagnostic>,
) {
    let mut defined = HashSet::new();
    collect_custom_property_definitions(text, &mut defined);
    check_stylesheet_with_defs(text, path, base_line, pilot, &defined, diagnostics)
}

fn check_stylesheet_with_defs(
    text: &str,
    path: &Path,
    base_line: u32,
    pilot: bool,
    defined: &HashSet<String>,
    diagnostics: &mut Vec<Diagnostic>,
) {
    let masked = mask_comments(text);
    let text = masked.as_str();
    let mut input = ParserInput::new(text);
    let mut parser = Parser::new(&mut input);
    loop {
        if parser.is_exhausted() {
            break;
        }
        let start = parser.position();
        let _ = parser.parse_until_before(
            Delimiter::Semicolon | Delimiter::CurlyBracketBlock,
            consume_all,
        );
        let end = parser.position();
        let prelude_start = first_content_index(text, start.byte_index(), end.byte_index());
        let prelude = strip_comments(&text[prelude_start..end.byte_index()])
            .trim()
            .to_string();
        let prelude_line = line_at(text, base_line, prelude_start);

        match parser.next_including_whitespace_and_comments() {
            Ok(Token::CurlyBracketBlock) => {
                if prelude.starts_with('@') {
                    push_at_rule(&prelude, path, prelude_line, diagnostics);
                    skip_nested_block(&mut parser);
                } else if prelude.is_empty() {
                    skip_nested_block(&mut parser);
                } else if selectors::check_selector(&prelude, path, prelude_line, diagnostics) {
                    skip_nested_block(&mut parser);
                } else {
                    check_block(
                        &mut parser,
                        text,
                        path,
                        base_line,
                        &prelude,
                        selectors::selector_is_state_scoped(&prelude),
                        pilot,
                        defined,
                        diagnostics,
                    );
                }
            }
            Ok(Token::Semicolon) => {
                if prelude.starts_with('@') {
                    push_at_rule(&prelude, path, prelude_line, diagnostics);
                }
            }
            Ok(_) => {}
            Err(_) => break,
        }
    }
}

fn consume_all<'i, 't>(parser: &mut Parser<'i, 't>) -> Result<(), ParseError<'i, ()>> {
    while parser.next_including_whitespace_and_comments().is_ok() {}
    Ok(())
}

fn skip_nested_block<'i, 't>(parser: &mut Parser<'i, 't>) {
    let _ = parser.parse_nested_block(|nested| -> Result<(), ParseError<'i, ()>> {
        let _ = consume_all(nested);
        Ok(())
    });
}

#[allow(clippy::too_many_arguments)]
fn check_block<'i, 't>(
    parser: &mut Parser<'i, 't>,
    text: &str,
    path: &Path,
    base_line: u32,
    selector: &str,
    state_rule: bool,
    pilot: bool,
    defined: &HashSet<String>,
    diagnostics: &mut Vec<Diagnostic>,
) {
    let where_context = format!("selector '{selector}'");
    let _ = parser.parse_nested_block(|nested| -> Result<(), ParseError<'i, ()>> {
        loop {
            if nested.is_exhausted() {
                break;
            }
            let start = nested.position();
            let _ = nested.parse_until_before(Delimiter::Semicolon, consume_all);
            let end = nested.position();
            let decl_start = first_non_ws(text, start.byte_index(), end.byte_index());
            let raw = text[decl_start..end.byte_index()].trim();
            if !raw.is_empty() {
                if let Some((name, value, _important)) = split_declaration(raw) {
                    let line = line_at(text, base_line, decl_start);
                    properties::check_property(
                        &name,
                        &value,
                        path,
                        line,
                        &where_context,
                        state_rule,
                        pilot,
                        defined,
                        diagnostics,
                    );
                }
            }
            if nested.next_including_whitespace_and_comments().is_err() {
                break;
            }
        }
        Ok(())
    });
}

/// Validates the content of an inline `style="..."`.
/// Variant without the pilot flag (tests).
#[allow(dead_code)]
pub(crate) fn check_inline_style(
    text: &str,
    path: &Path,
    base_line: u32,
    context: &str,
    diagnostics: &mut Vec<Diagnostic>,
) {
    check_inline_style_pilot(text, path, base_line, context, false, diagnostics)
}

/// Same as [`check_inline_style`] but allowing the v2 pilot extensions.
pub(crate) fn check_inline_style_pilot(
    text: &str,
    path: &Path,
    base_line: u32,
    context: &str,
    pilot: bool,
    diagnostics: &mut Vec<Diagnostic>,
) {
    let mut defined = HashSet::new();
    collect_custom_property_definitions(text, &mut defined);
    check_inline_style_with_defs(text, path, base_line, context, pilot, &defined, diagnostics)
}

fn check_inline_style_with_defs(
    text: &str,
    path: &Path,
    base_line: u32,
    context: &str,
    pilot: bool,
    defined: &HashSet<String>,
    diagnostics: &mut Vec<Diagnostic>,
) {
    let masked = mask_comments(text);
    let text = masked.as_str();
    let mut input = ParserInput::new(text);
    let mut parser = Parser::new(&mut input);
    loop {
        if parser.is_exhausted() {
            break;
        }
        let start = parser.position();
        let _ = parser.parse_until_before(Delimiter::Semicolon, consume_all);
        let end = parser.position();
        let decl_start = first_non_ws(text, start.byte_index(), end.byte_index());
        let raw = text[decl_start..end.byte_index()].trim();
        if !raw.is_empty() {
            if let Some((name, value, _important)) = split_declaration(raw) {
                let line = line_at(text, base_line, decl_start);
                properties::check_property(
                    &name,
                    &value,
                    path,
                    line,
                    context,
                    false,
                    pilot,
                    defined,
                    diagnostics,
                );
            }
        }
        if parser.next_including_whitespace_and_comments().is_err() {
            break;
        }
    }
}

fn push_at_rule(prelude: &str, path: &Path, line: u32, diagnostics: &mut Vec<Diagnostic>) {
    let name = at_rule_name(prelude);
    let message = if name == "font-face" {
        format!("at-rule '@{name}' no soportada por subset v1 (sin web fonts en v1)")
    } else {
        format!("at-rule '@{name}' no soportada por subset v1")
    };
    diagnostics.push(Diagnostic::new(
        path,
        line,
        Some(format!("at-rule '@{name}'")),
        message,
    ));
}

fn at_rule_name(prelude: &str) -> String {
    let rest = prelude.trim().trim_start_matches('@');
    let name: String = rest
        .chars()
        .take_while(|character| {
            !character.is_whitespace() && *character != '(' && *character != ';'
        })
        .collect();
    if name.is_empty() {
        "unknown".to_string()
    } else {
        name.to_ascii_lowercase()
    }
}

// ------------------------------------------------------------------ utils

fn split_declaration(raw: &str) -> Option<(String, String, bool)> {
    let colon = raw.find(':')?;
    let raw_name = raw[..colon].trim();
    if raw_name.is_empty() {
        return None;
    }
    // CSS custom property names are case-sensitive; every other declaration
    // name is ASCII case-insensitive.
    let name = if raw_name.starts_with("--") {
        raw_name.to_string()
    } else {
        raw_name.to_ascii_lowercase()
    };
    let mut value = raw[colon + 1..].trim().to_string();
    let mut important = false;
    let lowered = value.to_ascii_lowercase();
    let trimmed = lowered.trim_end();
    if trimmed.ends_with("important") {
        let without = trimmed[..trimmed.len() - "important".len()].trim_end();
        if let Some(stripped) = without.strip_suffix('!') {
            important = true;
            value = stripped.trim_end().to_string();
        }
    }
    Some((name, value, important))
}

fn first_non_ws(text: &str, start: usize, end: usize) -> usize {
    let slice = &text[start..end];
    start + slice.len() - slice.trim_start().len()
}

/// First index that is neither whitespace nor a `/* ... */` comment.
fn first_content_index(text: &str, start: usize, end: usize) -> usize {
    let bytes = text.as_bytes();
    let mut index = start;
    loop {
        while index < end && bytes[index].is_ascii_whitespace() {
            index += 1;
        }
        if index + 1 < end && bytes[index] == b'/' && bytes[index + 1] == b'*' {
            index += 2;
            while index + 1 < end && !(bytes[index] == b'*' && bytes[index + 1] == b'/') {
                index += 1;
            }
            if index + 1 < end {
                index += 2;
            } else {
                index = end;
            }
            continue;
        }
        return index;
    }
}

/// Replaces comments with spaces while preserving bytes and line breaks, so
/// `cssparser` positions and `line_at` stay valid.
fn mask_comments(text: &str) -> String {
    let bytes = text.as_bytes();
    let mut out = bytes.to_vec();
    let mut index = 0usize;
    let mut quote: Option<u8> = None;
    while index < bytes.len() {
        if let Some(active) = quote {
            if bytes[index] == b'\\' {
                index += 2;
                continue;
            }
            if bytes[index] == active {
                quote = None;
            }
            index += 1;
            continue;
        }
        match bytes[index] {
            b'"' | b'\'' => {
                quote = Some(bytes[index]);
                index += 1;
            }
            b'/' if index + 1 < bytes.len() && bytes[index + 1] == b'*' => {
                out[index] = b' ';
                out[index + 1] = b' ';
                index += 2;
                while index < bytes.len() {
                    if index + 1 < bytes.len() && bytes[index] == b'*' && bytes[index + 1] == b'/' {
                        out[index] = b' ';
                        out[index + 1] = b' ';
                        index += 2;
                        break;
                    }
                    if bytes[index] != b'\n' {
                        out[index] = b' ';
                    }
                    index += 1;
                }
            }
            _ => index += 1,
        }
    }
    String::from_utf8(out).unwrap_or_else(|_| text.to_string())
}

/// Strips comments from a prelude while keeping the remaining text.
fn strip_comments(text: &str) -> String {
    let mut out = String::with_capacity(text.len());
    let mut chars = text.chars().peekable();
    let mut quote: Option<char> = None;
    while let Some(character) = chars.next() {
        match quote {
            Some(active) => {
                out.push(character);
                if character == '\\' {
                    if let Some(next) = chars.next() {
                        out.push(next);
                    }
                } else if character == active {
                    quote = None;
                }
            }
            None => {
                if character == '"' || character == '\'' {
                    quote = Some(character);
                    out.push(character);
                } else if character == '/' && chars.peek() == Some(&'*') {
                    chars.next();
                    let mut previous = '\0';
                    for next in chars.by_ref() {
                        if previous == '*' && next == '/' {
                            break;
                        }
                        previous = next;
                    }
                } else {
                    out.push(character);
                }
            }
        }
    }
    out
}

fn line_at(text: &str, base_line: u32, byte_index: usize) -> u32 {
    let end = byte_index.min(text.len());
    base_line
        + text.as_bytes()[..end]
            .iter()
            .filter(|byte| **byte == b'\n')
            .count() as u32
}

/// Resolves a linked stylesheet only if it is local, same as `dom::stylesheet_texts`.
fn read_linked_stylesheet(href: &str, base_dir: &Path) -> Option<(String, std::path::PathBuf)> {
    if href.is_empty()
        || href.starts_with("http:")
        || href.starts_with("https:")
        || href.starts_with("//")
    {
        return None;
    }
    let path = base_dir.join(href);
    let text = fs::read_to_string(&path).ok()?;
    Some((text, path))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn css(text: &str) -> Vec<Diagnostic> {
        let mut diagnostics = Vec::new();
        check_stylesheet(text, Path::new("test.css"), 1, &mut diagnostics);
        diagnostics
    }

    #[test]
    fn supported_html_is_clean() {
        let html = r##"<!doctype html>
<html>
  <head>
    <style>.a { color: #fff; display: flex; gap: 8px; }</style>
  </head>
  <body>
    <div class="a" data-hover="#fff" style="margin: 0">x</div>
  </body>
</html>"##;
        let diagnostics = check_document(html, Path::new("page.html"), Path::new("."));
        assert!(diagnostics.is_empty(), "{diagnostics:#?}");
    }

    #[test]
    fn flags_tags_attributes_and_lines() {
        let html =
            "<html>\n<body>\n<script>x</script>\n<div onclick=\"x\">y</div>\n</body>\n</html>";
        let diagnostics = check_document(html, Path::new("page.html"), Path::new("."));
        assert_eq!(diagnostics.len(), 2, "{diagnostics:#?}");
        assert!(diagnostics[0].message.contains("<script>"));
        assert_eq!(diagnostics[0].line, Some(3));
        assert!(diagnostics[1].message.contains("onclick"));
        assert_eq!(diagnostics[1].line, Some(4));
    }

    #[test]
    fn flags_values_properties_and_at_rules() {
        let diagnostics = css(
            ".x {\n  display: grid;\n  box-shadow: 0 0 1px #000;\n  color: lab(0% 0 0);\n}\n@media (min-width: 10px) { .y { color: red; } }\n",
        );
        assert_eq!(diagnostics.len(), 4, "{diagnostics:#?}");
        let lines: Vec<Option<u32>> = diagnostics.iter().map(|item| item.line).collect();
        assert_eq!(lines, vec![Some(2), Some(3), Some(4), Some(6)]);
    }

    #[test]
    fn comments_do_not_trigger_diagnostics() {
        let diagnostics = css("/* + ~ ::before */\n.a /* + */ {\n  color: red /* comment */;\n}\n");
        assert!(diagnostics.is_empty(), "{diagnostics:#?}");
    }

    #[test]
    fn style_block_uses_html_line_numbers() {
        let html =
            "<html>\n<head>\n<style>\n.a {\n  transition: none;\n}\n</style>\n</head>\n</html>";
        let diagnostics = check_document(html, Path::new("page.html"), Path::new("."));
        assert_eq!(diagnostics.len(), 1, "{diagnostics:#?}");
        assert_eq!(diagnostics[0].file, "page.html");
        assert_eq!(diagnostics[0].line, Some(5));
    }

    #[test]
    fn pilot_extensions_warn_by_default_and_are_allowed_with_pilot() {
        let text = ".g {\n  display: grid;\n  grid-template-columns: repeat(auto-fill, 180px);\n  grid-auto-rows: 240px;\n  overflow: auto;\n  object-fit: cover;\n}\n";
        let mut diagnostics = Vec::new();
        check_stylesheet_pilot(text, Path::new("test.css"), 1, false, &mut diagnostics);
        assert_eq!(diagnostics.len(), 5, "{diagnostics:#?}");
        assert!(
            diagnostics
                .iter()
                .all(|item| item.message.contains("piloto v2")),
            "{diagnostics:#?}"
        );
        let lines: Vec<Option<u32>> = diagnostics.iter().map(|item| item.line).collect();
        assert_eq!(lines, vec![Some(2), Some(3), Some(4), Some(5), Some(6)]);

        let mut allowed = Vec::new();
        check_stylesheet_pilot(text, Path::new("test.css"), 1, true, &mut allowed);
        assert!(allowed.is_empty(), "{allowed:#?}");
    }

    #[test]
    fn pilot_keeps_invalid_grid_values_rejected() {
        let text = ".g {\n  display: grid;\n  grid-template-columns: 1fr;\n  grid-auto-rows: minmax(10px, 1fr);\n  object-fit: zoom;\n}\n";
        let mut diagnostics = Vec::new();
        check_stylesheet_pilot(text, Path::new("test.css"), 1, true, &mut diagnostics);
        assert_eq!(diagnostics.len(), 3, "{diagnostics:#?}");
        assert!(diagnostics
            .iter()
            .all(|item| !item.message.contains("piloto v2")));
    }

    #[test]
    fn inline_pilot_extension_follows_the_same_gate() {
        let html = "<html><body><div style=\"display: grid; overflow: auto\">x</div></body></html>";
        let strict = check_document_pilot(html, Path::new("page.html"), Path::new("."), false);
        assert_eq!(strict.len(), 2, "{strict:#?}");
        let allowed = check_document_pilot(html, Path::new("page.html"), Path::new("."), true);
        assert!(allowed.is_empty(), "{allowed:#?}");
    }

    /// The declared-color superset is accepted without diagnostics (the seven
    /// reviewer rows plus the border shorthand that used to drop the whole
    /// declaration).
    #[test]
    fn declared_color_superset_is_clean() {
        let text = ".a {\n  color: rebeccapurple;\n  background: rgb(255 0 0);\n  border: 2px solid rebeccapurple;\n  border-color: rgba(0,0,0,50%);\n  box-shadow: 0 0 4px rebeccapurple;\n  background-color: rgb(0,128,0,0.5);\n}\n";
        let mut diagnostics = Vec::new();
        check_stylesheet_pilot(text, Path::new("test.css"), 1, true, &mut diagnostics);
        assert!(diagnostics.is_empty(), "{diagnostics:#?}");

        // Without `--pilot` only the v3 box-shadow extension is reported; the
        // colors themselves stay clean.
        let mut default = Vec::new();
        check_stylesheet_pilot(text, Path::new("test.css"), 1, false, &mut default);
        assert_eq!(default.len(), 1, "{default:#?}");
        assert!(default[0].message.contains("piloto v3"), "{default:#?}");
    }

    /// Modern color syntax must be diagnosed instead of silently dropped.
    #[test]
    fn modern_color_syntax_is_diagnosed() {
        let text = ".a {\n  color: lab(50% 40 59);\n  background: color-mix(in srgb, red, blue);\n  border: 2px solid lab(50% 40 59);\n}\n";
        let mut diagnostics = Vec::new();
        check_stylesheet_pilot(text, Path::new("test.css"), 1, true, &mut diagnostics);
        assert_eq!(diagnostics.len(), 3, "{diagnostics:#?}");
        let lines: Vec<Option<u32>> = diagnostics.iter().map(|item| item.line).collect();
        assert_eq!(lines, vec![Some(2), Some(3), Some(4)]);
        for item in &diagnostics {
            assert!(
                item.message.contains("no soportado"),
                "unexpected message: {}",
                item.message
            );
        }
    }

    /// Blob v10 `aspect-ratio` is the field's own grammar, not a pilot
    /// extension: both numbers and `<w> / <h>` are clean, `auto` is clean
    /// (it leaves the field undeclared) and anything else is diagnosed.
    #[test]
    fn aspect_ratio_uses_the_blob_v10_grammar() {
        let text = ".a { aspect-ratio: 2; }\n.b { aspect-ratio: 16 / 9; }\n.c { aspect-ratio: 1.5; }\n.d { aspect-ratio: auto; }\n";
        let mut diagnostics = Vec::new();
        check_stylesheet(text, Path::new("test.css"), 1, &mut diagnostics);
        assert!(diagnostics.is_empty(), "{diagnostics:#?}");

        let invalid =
            ".a { aspect-ratio: 2px; }\n.b { aspect-ratio: 0; }\n.c { aspect-ratio: -1; }\n.d { aspect-ratio: 2 / 0; }\n.e { aspect-ratio: 16/9/4; }\n.f { aspect-ratio: auto / 2; }\n";
        let mut rejected = Vec::new();
        check_stylesheet(invalid, Path::new("test.css"), 1, &mut rejected);
        assert_eq!(rejected.len(), 6, "{rejected:#?}");
        assert!(
            rejected
                .iter()
                .any(|item| item.message.contains("aspect-ratio")),
            "{rejected:#?}"
        );
    }

    /// Blob v10 calc() is part of the length grammar; clamp() (and min/max)
    /// stay deferred and are diagnosed instead of compiled as a bogus length.
    #[test]
    fn calc_is_compiled_and_clamp_stays_deferred() {
        let diagnostics = css(
            ".a {\n  width: calc(100% - 10px);\n}\n.b {\n  font-size: clamp(10px, 2vw, 20px);\n}\n",
        );
        assert_eq!(diagnostics.len(), 1, "{diagnostics:#?}");
        assert!(
            diagnostics[0].message.contains("clamp()")
                && diagnostics[0].message.contains("diferido"),
            "unexpected message: {}",
            diagnostics[0].message
        );
    }

    /// State pseudos are only semantic on the subject compound. The ancestor
    /// form is common CSS this lane cannot render, so it is diagnosed rather
    /// than compiled silently; the subject form stays clean.
    #[test]
    fn ancestor_state_pseudo_is_diagnosed() {
        let diagnostics =
            css(".card:hover .label { color: red; }\n.card .label:hover { color: blue; }\n");
        assert_eq!(diagnostics.len(), 1, "{diagnostics:#?}");
        assert!(
            diagnostics[0].message.contains("ancestro"),
            "{diagnostics:#?}"
        );
        assert!(
            diagnostics[0]
                .context
                .as_deref()
                .is_some_and(|context| context.contains(".card:hover .label")),
            "{diagnostics:#?}"
        );
    }

    /// A state rule only carries colors in blob v6; the rest would be dropped,
    /// so it is diagnosed (including a zero-alpha color that becomes "no
    /// override" in the cascade).
    #[test]
    fn state_rules_only_accept_color_declarations() {
        let diagnostics = css(
            ".b:hover {\n  opacity: 0.5;\n  border-color: #ffffff;\n  background: transparent;\n}\n",
        );
        assert_eq!(diagnostics.len(), 2, "{diagnostics:#?}");
        let lines: Vec<Option<u32>> = diagnostics.iter().map(|item| item.line).collect();
        assert_eq!(lines, vec![Some(2), Some(4)]);
        assert!(
            diagnostics
                .iter()
                .any(|item| item.message.contains("'opacity'")),
            "{diagnostics:#?}"
        );
        assert!(
            diagnostics
                .iter()
                .any(|item| item.message.contains("alfa 0")),
            "{diagnostics:#?}"
        );
    }
}
