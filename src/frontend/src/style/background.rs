//! `background` / `background-color` color contract.
//!
//! The v1 background path normalized every color to an opaque `#rrggbb`, so
//! `background: rgba(0, 0, 0, .5)` compiled to opaque black and the renderer
//! painted it solid. A translucent surface now keeps its alpha in the same
//! `#rrggbbaa` representation the v3 border/shadow path already used, which
//! [`crate::style::color::argb`] turns into `0xAARRGGBB`: the blob field is
//! ARGB, so 50 % black travels as `0x80000000` and the renderer blends it.
//!
//! `transparent` and `rgba(…, 0)` still mean "no background": they normalize to
//! `None` and the blob field stays 0, exactly like before this change.
//!
//! Text `color` keeps its opaque contract (see `color::parse_color`): the text
//! color also feeds the `currentColor` fallback for borders/shadows, and the
//! blob text field has no way to express "transparent" apart from "no run".
//!
//! The module is separate from `color.rs` because that file is at its reviewed
//! file-size ceiling and must be split, not grown (docs/quality.md).

use crate::style::color::color_with_alpha;

/// `background` / `background-color` contract: `#rrggbb` or `#rrggbbaa`.
///
/// Same declared grammar as `color::parse_color` (CSS3 names,
/// `rebeccapurple`, hex 3/4/6/8, `rgb[a]()`/`hsl[a]()` with either
/// comma-separated or space/slash arguments and numeric or `%` alpha), but a
/// translucent value keeps its alpha byte. An opaque value stays the six-digit
/// form, so every existing golden blob compiles byte-identically.
pub(crate) fn parse_color_alpha(value: Option<&str>) -> Option<String> {
    let hex = color_with_alpha(value)?;
    // `color_with_alpha` writes #rrggbb when alpha == 255 and #rrggbbaa
    // otherwise; an alpha byte of 0 is invisible (`argb` maps #rrggbb00 to 0),
    // so it is reported as "no background", like `transparent`.
    if hex.len() == 9 && hex.ends_with("00") {
        return None;
    }
    Some(hex)
}

/// Signature shared by the color parsers the cascade picks per property:
/// text `color` uses `parse_color`, backgrounds use `parse_color_alpha`.
pub(crate) type ColorParser = fn(Option<&str>) -> Option<String>;

#[cfg(test)]
mod tests {
    use super::parse_color_alpha;

    #[test]
    fn translucent_values_keep_the_alpha_byte() {
        assert_eq!(
            parse_color_alpha(Some("rgba(0,0,0,.5)")).as_deref(),
            Some("#00000080")
        );
        assert_eq!(
            parse_color_alpha(Some("#00000080")).as_deref(),
            Some("#00000080")
        );
        assert_eq!(
            parse_color_alpha(Some("rgb(255 255 255 / 25%)")).as_deref(),
            Some("#ffffff40")
        );
        assert_eq!(
            parse_color_alpha(Some("hsla(0,100%,50%,0.5)")).as_deref(),
            Some("#ff000080")
        );
        assert_eq!(
            parse_color_alpha(Some("hsl(220 60% 50% / 11%)")).as_deref(),
            Some("#3366cc1c")
        );
    }

    #[test]
    fn opaque_values_keep_the_six_digit_form() {
        // Pinned goldens compile from opaque values; the fix must not rewrite
        // them, so the six-digit branch has to stay byte-identical.
        for value in [
            "#3366cc",
            "rgb(51, 102, 204)",
            "rgba(51, 102, 204, 1)",
            "hsl(220, 60%, 50%)",
            "rebeccapurple",
        ] {
            let parsed = parse_color_alpha(Some(value)).unwrap();
            assert_eq!(parsed.len(), 7, "{value} -> {parsed}");
        }
        assert_eq!(
            parse_color_alpha(Some("rgba(51,102,204,1)")).as_deref(),
            Some("#3366cc")
        );
    }

    #[test]
    fn fully_transparent_still_means_no_background() {
        for value in ["transparent", "rgba(0,0,0,0)", "#00000000", "#abc0"] {
            assert_eq!(parse_color_alpha(Some(value)), None, "{value}");
        }
        // An alpha that rounds to a zero byte is invisible in the blob, so it
        // normalizes to "no background" instead of a colour that paints nothing.
        assert_eq!(parse_color_alpha(Some("rgba(0,0,0,0.001)")), None);
        assert_eq!(parse_color_alpha(Some("")), None);
        assert_eq!(parse_color_alpha(None), None);
        assert_eq!(parse_color_alpha(Some("currentcolor")), None);
    }

    #[test]
    fn values_the_subset_rejects_are_not_parsed() {
        for value in [
            "lab(50% 40 59)",
            "color-mix(in srgb, red, blue)",
            "oklch(0.5 0.2 20)",
            "rgb(255 0)",
            "#ggg",
        ] {
            assert_eq!(parse_color_alpha(Some(value)), None, "{value}");
        }
    }
}
