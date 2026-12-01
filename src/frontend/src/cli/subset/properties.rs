//! Property grammar for the `subset v1` contract.
//!
//! Split out of `cli/subset.rs`: the property dispatch, the value grammars and
//! the diagnostics for one declaration. The scanner and the selector grammar
//! stay in the parent module.

use std::collections::HashSet;
use std::path::Path;

use crate::style::calc::is_calc;
use crate::style::cascade::parse_font_weight;
use crate::style::color::{is_declared_color, parse_color};
use crate::style::grid::{parse_grid_auto_rows, parse_grid_template_columns};
use crate::style::style_ext::{box_shadow_is_valid, is_relative_length};
use crate::style::vars::{collect_var_issues, has_var_function, is_custom_property, VarIssue};

use super::Diagnostic;

use super::values::{
    aspect_ratio_value_is_valid, border_component_is_valid, calc_property, check_keyword,
    check_lengths, is_supported_color, parse_css_number, split_components, z_index_value_is_valid,
};

// --------------------------------------------------------------- properties

/// The only properties a blob v6 state style carries: background, text color,
/// the uniform border color (including the per-side color longhands) and the
/// additive `font-weight`.
fn state_color_property(name: &str) -> bool {
    matches!(
        name,
        "background"
            | "background-color"
            | "color"
            | "border-color"
            | "border-top-color"
            | "border-right-color"
            | "border-bottom-color"
            | "border-left-color"
            | "font-weight"
    )
}

/// `border` and `border-<side>` also set width/style, which a state rule cannot
/// represent; they are diagnosed as a partial (color-only) declaration.
fn is_border_shorthand(name: &str) -> bool {
    matches!(
        name,
        "border" | "border-top" | "border-right" | "border-bottom" | "border-left"
    )
}

/// A zero-alpha state color means "no override", so it would do nothing.
/// Uses the cascade parsers (alpha kept for backgrounds), which accept exactly
/// what `is_declared_color` accepts: nothing supported is ever reported.
fn state_color_has_zero_alpha(value: &str) -> bool {
    let components = split_components(value);
    if components.len() != 1 {
        return false;
    }
    let component = components[0];
    is_declared_color(component)
        && !component.eq_ignore_ascii_case("currentcolor")
        && parse_color(Some(component)).is_none()
}

#[allow(clippy::too_many_arguments)]
pub(super) fn check_property(
    name: &str,
    value: &str,
    path: &Path,
    line: u32,
    where_context: &str,
    state_rule: bool,
    pilot: bool,
    defined: &HashSet<String>,
    diagnostics: &mut Vec<Diagnostic>,
) {
    let context = Some(format!("{where_context}, propiedad '{name}'"));
    let mut report = |message: String| {
        diagnostics.push(Diagnostic::new(path, line, context.clone(), message));
    };

    let trimmed = value.trim();
    if trimmed.is_empty() {
        report(format!("valor vacio en '{name}'"));
        return;
    }
    // Custom properties accept any value by design; the cascade substitutes
    // `var()` later. A state rule cannot carry them (blob v6 stores colors
    // only), and the reference validation still runs on their value.
    if name.starts_with("--") {
        if state_rule {
            report(format!(
                "custom property '{name}' no soportada en una regla de estado: blob v6 solo \
                 guarda colores y font-weight"
            ));
            return;
        }
        if !is_custom_property(name) {
            report(format!(
                "custom property '{name}' invalida: el nombre debe ser '--' seguido de un identificador"
            ));
            return;
        }
        if has_var_function(trimmed) {
            report_var_issues(trimmed, defined, name, &mut report);
        }
        return;
    }
    // A state rule is not a full declaration block: blob v6 only carries the
    // three color groups for hover/press/focus/disabled. Diagnose anything the
    // runtime would drop instead of leaving a rule that visually does nothing.
    if state_rule {
        if !state_color_property(name) {
            if is_border_shorthand(name) {
                report(format!(
                    "'{name}' en una regla de estado solo aplica el color: ancho y estilo de \
                     borde no se soportan (usa border-color o border-*-color)"
                ));
            } else {
                report(format!(
                    "propiedad '{name}' no soportada en una regla de estado: solo aplican \
                     background/background-color, color, border-color (color de borde uniforme) \
                     y font-weight"
                ));
            }
            return;
        }
        if state_color_has_zero_alpha(trimmed) {
            report(format!(
                "color de estado con alfa 0 no soportado en '{name}': '{trimmed}' no tendria \
                 efecto (usa un color opaco)"
            ));
        }
    }
    // `var()` values are validated statically only for their references: the
    // concrete value is produced by the cascade, so the property grammar is
    // checked after substitution there.
    if has_var_function(trimmed) {
        if !property_supported(name) {
            report(format!("propiedad CSS '{name}' no soportada por subset v1"));
            return;
        }
        if is_border_shorthand(name) {
            report(format!(
                "var() en '{name}' no soportado: la expansion del shorthand ocurre antes de \
                 resolver var(); usa border-color/border-width longhands"
            ));
            return;
        }
        report_var_issues(trimmed, defined, name, &mut report);
        return;
    }
    let lowered = trimmed.to_ascii_lowercase();
    // Blob v10: calc() is part of the length grammar. Properties whose value
    // lane cannot carry a sum still report it below with the generic message.
    let calc_supported = calc_property(name);
    for (needle, message) in [
        (
            "calc(",
            "calc() no soportado (diferido; subset v1: px/%/valores simples)",
        ),
        (
            "clamp(",
            "clamp() no soportado (diferido; subset v1: px/%/valores simples)",
        ),
        ("env(", "env() no soportado"),
        ("gradient(", "gradientes no soportados (fuera de v1)"),
        (
            "url(",
            "url()/recursos externos no soportados (fuera de v1)",
        ),
    ] {
        if needle == "calc(" && calc_supported {
            continue;
        }
        if lowered.contains(needle) {
            report(format!("{message} en '{name}'"));
            return;
        }
    }

    // v2 pilot extensions: warning by default, silent with `--pilot`.
    let pilot_extension = |feature: &str, report: &mut dyn FnMut(String)| {
        if !pilot {
            report(format!(
                "{feature} es una extension del piloto v2 (R2, fuera de subset v1); usa --pilot para permitirla"
            ));
        }
    };
    // v3 pilot extensions (the CSS layer for borders/radii/shadows/units).
    let pilot_v3_extension = |feature: &str, report: &mut dyn FnMut(String)| {
        if !pilot {
            report(format!(
                "{feature} es una extension del piloto v3 (estilos CSS, fuera de subset v1); usa --pilot para permitirla"
            ));
        }
    };

    match name {
        "display" => {
            if lowered == "grid" {
                pilot_extension("'display: grid'", &mut report);
            } else {
                check_keyword(
                    name,
                    &lowered,
                    &["block", "flex", "none"],
                    "block | flex | none",
                    &mut report,
                );
            }
        }
        "position" => {
            check_keyword(
                name,
                &lowered,
                &["static", "relative", "absolute", "fixed", "sticky"],
                "static | relative | absolute | fixed | sticky",
                &mut report,
            );
        }
        "top" | "right" | "bottom" | "left" => {
            check_lengths(
                name,
                trimmed,
                1,
                true,
                true,
                true,
                false,
                pilot,
                "px | % | auto",
                &mut report,
            );
        }
        "inset" => {
            // 1-4 values, px/%/auto, mapped by the parser onto the existing
            // `top/right/bottom/left` fields (no blob change).
            check_lengths(
                name,
                trimmed,
                4,
                true,
                true,
                true,
                false,
                pilot,
                "1-4 valores px | % | auto",
                &mut report,
            );
        }
        "z-index" => {
            // Blob v5: `auto | <integer>`. The runtime applies it to
            // positioned nodes (relative/absolute/fixed/sticky) and to static
            // flex/grid items; on any other static node it is ignored, as CSS.
            if !z_index_value_is_valid(trimmed) {
                report(format!(
                    "valor '{trimmed}' no soportado en 'z-index' (v5: auto | entero de 32 bits; -2147483648 reservado para auto)"
                ));
            }
        }
        "flex-direction" => check_keyword(
            name,
            &lowered,
            &["row", "column"],
            "row | column",
            &mut report,
        ),
        "justify-content" => check_keyword(
            name,
            &lowered,
            &["flex-start", "center", "flex-end", "space-between"],
            "flex-start | center | flex-end | space-between",
            &mut report,
        ),
        "align-items" => check_keyword(
            name,
            &lowered,
            &["stretch", "flex-start", "center", "flex-end"],
            "stretch | flex-start | center | flex-end",
            &mut report,
        ),
        "flex-wrap" => check_keyword(
            name,
            &lowered,
            &["nowrap", "wrap"],
            "nowrap | wrap",
            &mut report,
        ),
        "box-sizing" => check_keyword(
            name,
            &lowered,
            &["border-box", "content-box"],
            "border-box",
            &mut report,
        ),
        /* Flex growth: numbers, or a px/auto/0 basis. Values are validated by
         * the cascade; the subset only rejects empty/unknown keywords. */
        "flex-grow" | "flex-shrink" | "flex-basis" | "flex" => {
            if trimmed.is_empty() {
                report(format!("propiedad CSS '{name}' sin valor"));
            }
        }
        "aspect-ratio" => {
            /* Blob v10: the field stores one positive width / height number;
             * `auto` leaves it undeclared. Mirrors parse_aspect_ratio. */
            if !aspect_ratio_value_is_valid(trimmed) {
                report(format!(
                    "valor '{trimmed}' no soportado en 'aspect-ratio' (v10: <numero> | <numero> / <numero> | auto)"
                ));
            }
        }
        "border-style" => check_keyword(
            name,
            &lowered,
            &["solid", "none"],
            "solid | none",
            &mut report,
        ),
        "overflow" => {
            if matches!(lowered.as_str(), "hidden" | "auto" | "scroll") {
                if lowered != "hidden" {
                    pilot_extension(&format!("'overflow: {lowered}' (scroll R2)"), &mut report);
                }
            } else {
                report(format!(
                    "valor '{trimmed}' no soportado en 'overflow' (v1: hidden; piloto v2: auto | scroll)"
                ));
            }
        }
        "text-overflow" => {
            if lowered != "ellipsis" && lowered != "clip" {
                report(format!(
                    "valor '{trimmed}' no soportado en 'text-overflow' (solo ellipsis | clip)"
                ));
            }
        }
        "grid-template-columns" => {
            if parse_grid_template_columns(trimmed).is_some() {
                pilot_extension(
                    "'grid-template-columns: repeat(auto-fill, <px>)'",
                    &mut report,
                );
            } else {
                report(format!(
                    "valor '{trimmed}' no soportado en 'grid-template-columns' (v2: solo repeat(auto-fill, <px>))"
                ));
            }
        }
        "grid-auto-rows" => {
            if parse_grid_auto_rows(trimmed).is_some() {
                pilot_extension("'grid-auto-rows: <px> | auto'", &mut report);
            } else {
                report(format!(
                    "valor '{trimmed}' no soportado en 'grid-auto-rows' (v2: <px> | auto)"
                ));
            }
        }
        "object-fit" => {
            if matches!(lowered.as_str(), "fill" | "cover" | "contain") {
                pilot_extension("'object-fit' (imagenes R2)", &mut report);
            } else {
                report(format!(
                    "valor '{trimmed}' no soportado en 'object-fit' (v2: fill | cover | contain)"
                ));
            }
        }
        "font-weight" => {
            // CSS keys and integers share the cascade parser, so the subset
            // and the emitted style cannot disagree about what is valid.
            if parse_font_weight(trimmed).is_none() {
                report(format!(
                    "valor '{trimmed}' no soportado en 'font-weight' (subset v1: normal | bold | 100-900)"
                ));
            }
        }
        "text-align" => check_keyword(
            name,
            &lowered,
            &["left", "center", "right"],
            "left | center | right",
            &mut report,
        ),
        "width" | "height" => {
            check_lengths(
                name,
                trimmed,
                1,
                true,
                false,
                true,
                true,
                pilot,
                "px | % | auto | em | rem | vh | vw",
                &mut report,
            );
        }
        "font-size" => {
            // calc() may combine px, % and the relative units the cascade
            // resolves against the parent/root font-size (resolve_font_size);
            // a plain font-size stays on its historical px-only grammar.
            let calc = is_calc(trimmed);
            check_lengths(
                name,
                trimmed,
                1,
                calc,
                false,
                false,
                calc,
                pilot,
                if calc {
                    "px | % | em | rem | vh | vw"
                } else {
                    "px"
                },
                &mut report,
            );
        }
        "line-height" => {
            if lowered != "normal" {
                check_lengths(
                    name,
                    trimmed,
                    1,
                    false,
                    false,
                    false,
                    false,
                    pilot,
                    "px | normal",
                    &mut report,
                );
            }
        }
        "gap" | "row-gap" | "column-gap" => {
            check_lengths(
                name,
                trimmed,
                1,
                false,
                false,
                false,
                true,
                pilot,
                "px | em | rem | vh | vw",
                &mut report,
            );
        }
        "margin" => {
            check_lengths(
                name,
                trimmed,
                4,
                false,
                true,
                true,
                true,
                pilot,
                "1-4 valores px | em | rem | vh | vw | auto",
                &mut report,
            );
        }
        "padding" => {
            check_lengths(
                name,
                trimmed,
                4,
                false,
                false,
                false,
                true,
                pilot,
                "1-4 valores px | em | rem | vh | vw",
                &mut report,
            );
        }
        "margin-top" | "margin-right" | "margin-bottom" | "margin-left" => {
            check_lengths(
                name,
                trimmed,
                1,
                false,
                true,
                true,
                true,
                pilot,
                "px | em | rem | vh | vw | auto",
                &mut report,
            );
        }
        "padding-top" | "padding-right" | "padding-bottom" | "padding-left" => {
            check_lengths(
                name,
                trimmed,
                1,
                false,
                false,
                false,
                true,
                pilot,
                "px | em | rem | vh | vw",
                &mut report,
            );
        }
        "border-width" => {
            check_lengths(
                name,
                trimmed,
                4,
                false,
                false,
                false,
                true,
                pilot,
                "1-4 valores px | em | rem | vh | vw",
                &mut report,
            );
        }
        "border-radius" => {
            check_lengths(
                name,
                trimmed,
                4,
                false,
                false,
                false,
                true,
                pilot,
                "1-4 valores px | em | rem | vh | vw",
                &mut report,
            );
        }
        "border" => {
            let components = split_components(trimmed);
            if components.is_empty()
                || components.len() > 3
                || !components
                    .iter()
                    .all(|component| border_component_is_valid(component))
            {
                report(format!(
                    "valor '{trimmed}' no soportado en 'border' (subset v1: ancho px + solid|none + color)"
                ));
            } else if components
                .iter()
                .any(|component| is_relative_length(component))
                && !pilot
            {
                report(
                    "unidad relativa (em/rem/vh/vw) en 'border' es una extension del piloto v3 (estilos CSS, fuera de subset v1); usa --pilot para permitirla"
                        .to_string(),
                );
            }
        }
        "border-color" => {
            let components = split_components(trimmed);
            if components.is_empty()
                || components.len() > 4
                || !components
                    .iter()
                    .all(|component| is_supported_color(component))
            {
                report(format!(
                    "valor '{trimmed}' no soportado en 'border-color' (subset v1: 1-4 colores)"
                ));
            }
        }
        "min-width" | "max-width" | "min-height" | "max-height" => {
            // New v3 pilot property: px/%/auto/relative unit.
            let valid = check_lengths(
                name,
                trimmed,
                1,
                true,
                false,
                true,
                true,
                true,
                "px | % | auto | em | rem | vh | vw",
                &mut report,
            );
            if valid {
                pilot_v3_extension(&format!("'{name}'"), &mut report);
            }
        }
        "border-top-width" | "border-right-width" | "border-bottom-width" | "border-left-width" => {
            let valid = check_lengths(
                name,
                trimmed,
                1,
                false,
                false,
                false,
                true,
                true,
                "px | em | rem | vh | vw",
                &mut report,
            );
            if valid {
                pilot_v3_extension("propiedades de borde por lado", &mut report);
            }
        }
        "border-top-style" | "border-right-style" | "border-bottom-style" | "border-left-style" => {
            if matches!(lowered.as_str(), "solid" | "none") {
                pilot_v3_extension("propiedades de borde por lado", &mut report);
            } else {
                report(format!(
                    "valor '{trimmed}' no soportado en '{name}' (v3: solid | none)"
                ));
            }
        }
        "border-top-color" | "border-right-color" | "border-bottom-color" | "border-left-color" => {
            let components = split_components(trimmed);
            if components.len() == 1 && is_supported_color(components[0]) {
                pilot_v3_extension("propiedades de borde por lado", &mut report);
            } else {
                report(format!(
                    "valor '{trimmed}' no soportado en '{name}' (v3: un color)"
                ));
            }
        }
        "border-top" | "border-right" | "border-bottom" | "border-left" => {
            let components = split_components(trimmed);
            if components.is_empty()
                || components.len() > 3
                || !components
                    .iter()
                    .all(|component| border_component_is_valid(component))
            {
                report(format!(
                    "valor '{trimmed}' no soportado en '{name}' (v3: ancho + solid|none + color)"
                ));
            } else {
                pilot_v3_extension("propiedades de borde por lado", &mut report);
            }
        }
        "box-shadow" => {
            if box_shadow_is_valid(trimmed) {
                pilot_v3_extension("'box-shadow' (sombras R2)", &mut report);
            } else {
                report(format!(
                    "valor '{trimmed}' no soportado en 'box-shadow' (v3: <x> <y> [blur] [spread] [color], lista con comas)"
                ));
            }
        }
        "color" | "background" | "background-color" => {
            let components = split_components(trimmed);
            if components.len() != 1 || !is_supported_color(components[0]) {
                report(format!(
                    "valor '{trimmed}' no soportado en '{name}' (v1: hex 3/4/6/8, rgb[a](), hsl[a]() o nombre CSS3)"
                ));
            }
        }
        "opacity" => match parse_css_number(trimmed) {
            Some(value) if (0.0..=1.0).contains(&value) => {}
            _ => report(format!(
                "valor '{trimmed}' no soportado en 'opacity' (v1: 0-1)"
            )),
        },
        "font-family" => {}
        _ => report(format!("propiedad CSS '{name}' no soportada por subset v1")),
    }
}

fn report_var_issues(
    value: &str,
    defined: &HashSet<String>,
    name: &str,
    report: &mut impl FnMut(String),
) {
    for issue in collect_var_issues(value, defined) {
        match issue {
            VarIssue::Malformed => report(format!(
                "var() mal formada en '{name}': usa var(--token) o var(--token, fallback)"
            )),
            VarIssue::Undefined(token) => report(format!(
                "token '{token}' no definido en el documento y sin fallback en '{name}': declara \
                 '{token}: <valor>' o usa var({token}, fallback)"
            )),
        }
    }
}

/// Properties with a branch in [`check_property`]. Used when the value carries
/// a `var()`, so an unsupported property is still reported even though its
/// concrete value is only known after substitution.
fn property_supported(name: &str) -> bool {
    matches!(
        name,
        "display"
            | "position"
            | "top"
            | "right"
            | "bottom"
            | "left"
            | "inset"
            | "z-index"
            | "flex-direction"
            | "justify-content"
            | "align-items"
            | "flex-wrap"
            | "box-sizing"
            | "flex-grow"
            | "flex-shrink"
            | "flex-basis"
            | "flex"
            | "aspect-ratio"
            | "border-style"
            | "overflow"
            | "text-overflow"
            | "grid-template-columns"
            | "grid-auto-rows"
            | "object-fit"
            | "font-weight"
            | "text-align"
            | "width"
            | "height"
            | "font-size"
            | "line-height"
            | "gap"
            | "row-gap"
            | "column-gap"
            | "margin"
            | "margin-top"
            | "margin-right"
            | "margin-bottom"
            | "margin-left"
            | "padding"
            | "padding-top"
            | "padding-right"
            | "padding-bottom"
            | "padding-left"
            | "border-width"
            | "border-radius"
            | "border"
            | "border-color"
            | "border-top"
            | "border-right"
            | "border-bottom"
            | "border-left"
            | "border-top-width"
            | "border-right-width"
            | "border-bottom-width"
            | "border-left-width"
            | "border-top-style"
            | "border-right-style"
            | "border-bottom-style"
            | "border-left-style"
            | "border-top-color"
            | "border-right-color"
            | "border-bottom-color"
            | "border-left-color"
            | "box-shadow"
            | "min-width"
            | "max-width"
            | "min-height"
            | "max-height"
            | "color"
            | "background"
            | "background-color"
            | "opacity"
            | "font-family"
    )
}
