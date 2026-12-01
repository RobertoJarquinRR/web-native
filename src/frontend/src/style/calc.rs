//! calc() as a linear form of px + % + one relative unit.
//!
//! The blob represents a box length as three lanes (px value, percentage,
//! relative-unit value + kind). This module parses the CSS math expression
//! into those coefficients, so calc() becomes their sum instead of a new
//! value model. The grammar is deliberately small:
//!
//! - numbers with the length units the frontend already accepts
//!   (px, %, em, rem, vh, vw) plus unitless numbers;
//! - + - * / and parentheses, with unary signs;
//! - multiplication/division only by a unitless number (2 * 8px, 100% / 3);
//!   a product or quotient of two lengths is rejected;
//! - at most one relative-unit kind (em + rem is rejected: the record has a
//!   single relative lane);
//! - no negative percentage or relative coefficient (the used value of the
//!   properties that accept them clamps to zero, so the record keeps them
//!   non-negative).
//!
//! var() is not special-cased here: the cascade substitutes custom
//! properties before calling this parser, so calc(var(--n) * 2px) is already a
//! concrete expression (and its validity is checked then).
//!
//! Deliberately out of scope: min(), max(), clamp() and products of two
//! lengths. The subset reports them with a specific diagnostic.

use crate::style::style_ext::{parse_number, RelLength, Unit};

/// Bits of [`crate::style::style_ext::StyleV3::calc_flags`]: which box length
/// is a lane sum. The min/max records carry their own flag; width/height use
/// the node record byte (see docs/blob-v10.md).
pub const CALC_WIDTH: u8 = 1 << 0;
pub const CALC_HEIGHT: u8 = 1 << 1;
pub const CALC_MIN_WIDTH: u8 = 1 << 2;
pub const CALC_MAX_WIDTH: u8 = 1 << 3;
pub const CALC_MIN_HEIGHT: u8 = 1 << 4;
pub const CALC_MAX_HEIGHT: u8 = 1 << 5;

/// Parsed length expression: px + pct% + rel * unit.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Calc {
    /// Px coefficient (may be negative: calc(100% - 32px)).
    pub px: f64,
    /// Percentage coefficient (always >= 0).
    pub pct: f64,
    /// Single relative-unit term (always >= 0).
    pub rel: Option<RelLength>,
}

impl Calc {
    /// Number of active lanes; >= 2 means the record must carry the sum flag.
    pub fn lanes(self) -> usize {
        usize::from(self.px != 0.0)
            + usize::from(self.pct != 0.0)
            + usize::from(self.rel.is_some())
    }
}

/// Why a calc() expression was rejected.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum CalcError {
    Empty,
    Unbalanced,
    Unexpected(char),
    LengthProduct,
    LengthDivisor,
    DivisionByZero,
    MixedUnits,
    NegativePercent,
    NegativeRelative,
    NotFinite,
}

impl CalcError {
    /// Diagnostic fragment (Spanish, same voice as the subset messages).
    pub fn message(&self) -> String {
        match self {
            CalcError::Empty => "calc() no contiene ninguna expresion".to_string(),
            CalcError::Unbalanced => {
                "calc() tiene parentesis desbalanceados o texto sobrante".to_string()
            }
            CalcError::Unexpected(character) => {
                format!("caracter inesperado '{character}' en calc()")
            }
            CalcError::LengthProduct => {
                "calc() no puede multiplicar dos longitudes (solo por un numero sin unidad)"
                    .to_string()
            }
            CalcError::LengthDivisor => {
                "calc() solo se puede dividir por un numero sin unidad".to_string()
            }
            CalcError::DivisionByZero => "calc() divide por cero".to_string(),
            CalcError::MixedUnits => {
                "calc() mezcla unidades relativas distintas (em/rem/vh/vw); el blob guarda una sola"
                    .to_string()
            }
            CalcError::NegativePercent => {
                "calc() produce un porcentaje negativo, que el blob no representa".to_string()
            }
            CalcError::NegativeRelative => {
                "calc() produce una unidad relativa negativa, que el blob no representa".to_string()
            }
            CalcError::NotFinite => "calc() produce un valor no finito".to_string(),
        }
    }
}

/// True when the token starts with the calc( function (case-insensitive).
pub fn is_calc(text: &str) -> bool {
    let bytes = text.trim_start().as_bytes();
    bytes.len() >= 5 && bytes[..5].eq_ignore_ascii_case(b"calc(")
}

/// None when the token is not a calc() expression; Some(Err) when it is one
/// but invalid. A non-calc token is never reported as a calc error, so the
/// existing grammars keep their own diagnostics.
pub fn parse_calc(text: &str) -> Option<Result<Calc, CalcError>> {
    if !is_calc(text) {
        return None;
    }
    Some(Parser::new(text.trim()).parse())
}

/// Six coefficient lanes: px, %, em, rem, vh, vw.
#[derive(Debug, Clone, Copy, Default)]
struct Lanes {
    values: [f64; 6],
}

const PX: usize = 0;
const PCT: usize = 1;
const EM: usize = 2;
const REM: usize = 3;
const VH: usize = 4;
const VW: usize = 5;

impl Lanes {
    fn length(value: f64, lane: usize) -> Self {
        let mut lanes = Lanes::default();
        lanes.values[lane] = value;
        lanes
    }

    fn add(mut self, other: Lanes) -> Self {
        for index in 0..self.values.len() {
            self.values[index] += other.values[index];
        }
        self
    }

    fn sub(mut self, other: Lanes) -> Self {
        for index in 0..self.values.len() {
            self.values[index] -= other.values[index];
        }
        self
    }

    fn scale(mut self, factor: f64) -> Self {
        for value in &mut self.values {
            *value *= factor;
        }
        self
    }

    fn finish(self) -> Result<Calc, CalcError> {
        let mut rel_unit: Option<Unit> = None;
        for (value, unit) in [
            (self.values[EM], Unit::Em),
            (self.values[REM], Unit::Rem),
            (self.values[VH], Unit::Vh),
            (self.values[VW], Unit::Vw),
        ] {
            if value != 0.0 {
                if rel_unit.is_some() {
                    return Err(CalcError::MixedUnits);
                }
                rel_unit = Some(unit);
            }
        }
        let rel = rel_unit.map(|unit| RelLength {
            value: match unit {
                Unit::Em => self.values[EM],
                Unit::Rem => self.values[REM],
                Unit::Vh => self.values[VH],
                Unit::Vw => self.values[VW],
                Unit::Px => self.values[PX],
            },
            unit,
        });
        if let Some(rel) = rel {
            if rel.value < 0.0 {
                return Err(CalcError::NegativeRelative);
            }
        }
        if self.values[PCT] < 0.0 {
            return Err(CalcError::NegativePercent);
        }
        let calc = Calc {
            px: self.values[PX],
            pct: self.values[PCT],
            rel,
        };
        if !calc.px.is_finite() || !calc.pct.is_finite() {
            return Err(CalcError::NotFinite);
        }
        Ok(calc)
    }
}

#[derive(Debug, Clone, Copy)]
enum Value {
    Number(f64),
    Length(Lanes),
}

struct Parser<'a> {
    text: &'a str,
    bytes: &'a [u8],
    pos: usize,
}

impl<'a> Parser<'a> {
    fn new(text: &'a str) -> Self {
        Parser {
            text,
            bytes: text.as_bytes(),
            pos: 0,
        }
    }

    fn parse(mut self) -> Result<Calc, CalcError> {
        // Consume "calc(".
        self.pos += 5;
        let value = self.sum()?;
        self.skip_ws();
        if self.peek() != Some(b')') {
            return Err(CalcError::Unbalanced);
        }
        self.pos += 1;
        self.skip_ws();
        if self.pos != self.bytes.len() {
            return Err(CalcError::Unbalanced);
        }
        match value {
            Value::Length(lanes) => lanes.finish(),
            Value::Number(_) => Err(CalcError::Empty),
        }
    }

    fn peek(&self) -> Option<u8> {
        self.bytes.get(self.pos).copied()
    }

    fn skip_ws(&mut self) {
        while matches!(self.peek(), Some(b' ' | b'\t' | b'\n' | b'\r')) {
            self.pos += 1;
        }
    }

    fn sum(&mut self) -> Result<Value, CalcError> {
        let mut value = self.product()?;
        loop {
            self.skip_ws();
            match self.peek() {
                Some(b'+') => {
                    self.pos += 1;
                    value = add(value, self.product()?)?;
                }
                Some(b'-') => {
                    self.pos += 1;
                    value = sub(value, self.product()?)?;
                }
                _ => return Ok(value),
            }
        }
    }

    fn product(&mut self) -> Result<Value, CalcError> {
        let mut value = self.unary()?;
        loop {
            self.skip_ws();
            match self.peek() {
                Some(b'*') => {
                    self.pos += 1;
                    value = mul(value, self.unary()?)?;
                }
                Some(b'/') => {
                    self.pos += 1;
                    value = div(value, self.unary()?)?;
                }
                _ => return Ok(value),
            }
        }
    }

    fn unary(&mut self) -> Result<Value, CalcError> {
        self.skip_ws();
        match self.peek() {
            Some(b'+') => {
                self.pos += 1;
                self.unary()
            }
            Some(b'-') => {
                self.pos += 1;
                let value = self.unary()?;
                negate(value)
            }
            _ => self.atom(),
        }
    }

    fn atom(&mut self) -> Result<Value, CalcError> {
        self.skip_ws();
        if self.peek() == Some(b'(') {
            self.pos += 1;
            let value = self.sum()?;
            self.skip_ws();
            if self.peek() != Some(b')') {
                return Err(CalcError::Unbalanced);
            }
            self.pos += 1;
            return Ok(value);
        }
        // Nested calc(...): same grammar, one function frame.
        if self.bytes.len() >= self.pos + 5
            && self.bytes[self.pos..self.pos + 5].eq_ignore_ascii_case(b"calc(")
        {
            self.pos += 5;
            let value = self.sum()?;
            self.skip_ws();
            if self.peek() != Some(b')') {
                return Err(CalcError::Unbalanced);
            }
            self.pos += 1;
            return Ok(value);
        }
        let number = self.number()?;
        match self.unit() {
            None => Ok(Value::Number(number)),
            Some(lane) => Ok(Value::Length(Lanes::length(number, lane))),
        }
    }

    fn number(&mut self) -> Result<f64, CalcError> {
        let start = self.pos;
        if matches!(self.peek(), Some(b'+' | b'-')) {
            self.pos += 1;
        }
        let mut digits = 0usize;
        let mut seen_dot = false;
        while let Some(byte) = self.peek() {
            if byte.is_ascii_digit() {
                digits += 1;
                self.pos += 1;
            } else if byte == b'.' && !seen_dot {
                seen_dot = true;
                self.pos += 1;
            } else {
                break;
            }
        }
        if digits == 0 {
            return match self.peek() {
                Some(byte) => Err(CalcError::Unexpected(char::from(byte))),
                None => Err(CalcError::Unbalanced),
            };
        }
        parse_number(&self.text[start..self.pos]).ok_or(CalcError::NotFinite)
    }

    fn unit(&mut self) -> Option<usize> {
        let start = self.pos;
        while matches!(self.peek(), Some(byte) if byte.is_ascii_alphabetic() || byte == b'%') {
            self.pos += 1;
        }
        let suffix = &self.text[start..self.pos];
        if suffix.is_empty() {
            return None;
        }
        let lane = if suffix.eq_ignore_ascii_case("px") {
            PX
        } else if suffix == "%" {
            PCT
        } else if suffix.eq_ignore_ascii_case("rem") {
            REM
        } else if suffix.eq_ignore_ascii_case("em") {
            EM
        } else if suffix.eq_ignore_ascii_case("vh") {
            VH
        } else if suffix.eq_ignore_ascii_case("vw") {
            VW
        } else {
            // Not a unit this grammar knows: rewind so the caller reports it.
            self.pos = start;
            return None;
        };
        Some(lane)
    }
}

fn negate(value: Value) -> Result<Value, CalcError> {
    Ok(match value {
        Value::Number(number) => Value::Number(-number),
        Value::Length(lanes) => Value::Length(lanes.scale(-1.0)),
    })
}

fn add(left: Value, right: Value) -> Result<Value, CalcError> {
    Ok(match (left, right) {
        (Value::Number(a), Value::Number(b)) => Value::Number(a + b),
        (Value::Length(a), Value::Length(b)) => Value::Length(a.add(b)),
        _ => return Err(CalcError::Unexpected('+')),
    })
}

fn sub(left: Value, right: Value) -> Result<Value, CalcError> {
    Ok(match (left, right) {
        (Value::Number(a), Value::Number(b)) => Value::Number(a - b),
        (Value::Length(a), Value::Length(b)) => Value::Length(a.sub(b)),
        _ => return Err(CalcError::Unexpected('-')),
    })
}

fn mul(left: Value, right: Value) -> Result<Value, CalcError> {
    Ok(match (left, right) {
        (Value::Number(a), Value::Number(b)) => Value::Number(a * b),
        (Value::Length(lanes), Value::Number(number))
        | (Value::Number(number), Value::Length(lanes)) => Value::Length(lanes.scale(number)),
        (Value::Length(_), Value::Length(_)) => return Err(CalcError::LengthProduct),
    })
}

fn div(left: Value, right: Value) -> Result<Value, CalcError> {
    Ok(match (left, right) {
        (Value::Number(_), Value::Number(b)) if b == 0.0 => {
            return Err(CalcError::DivisionByZero);
        }
        (Value::Length(_), Value::Number(b)) if b == 0.0 => {
            return Err(CalcError::DivisionByZero);
        }
        (Value::Number(a), Value::Number(b)) => Value::Number(a / b),
        (Value::Length(lanes), Value::Number(number)) => Value::Length(lanes.scale(1.0 / number)),
        (Value::Length(_), Value::Length(_)) | (Value::Number(_), Value::Length(_)) => {
            return Err(CalcError::LengthDivisor);
        }
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    fn parse(text: &str) -> Calc {
        parse_calc(text)
            .unwrap_or_else(|| panic!("{text} is not a calc"))
            .unwrap_or_else(|error| panic!("{text}: {error:?}"))
    }

    #[test]
    fn sums_keep_the_linear_lanes() {
        let calc = parse("calc(100% - 32px)");
        assert_eq!(calc.px, -32.0);
        assert_eq!(calc.pct, 100.0);
        assert_eq!(calc.rel, None);
        assert_eq!(calc.lanes(), 2);

        let calc = parse("calc(1em + 2px)");
        assert_eq!(calc.px, 2.0);
        assert_eq!(calc.pct, 0.0);
        assert_eq!(
            calc.rel,
            Some(RelLength {
                value: 1.0,
                unit: Unit::Em
            })
        );
        assert_eq!(calc.lanes(), 2);
    }

    #[test]
    fn multiplication_and_division_only_scale_by_numbers() {
        let calc = parse("calc(2 * 8px)");
        assert_eq!(calc.px, 16.0);
        assert_eq!(calc.lanes(), 1);

        let calc = parse("calc(100% / 3)");
        assert!((calc.pct - 100.0 / 3.0).abs() < 1e-9);

        let calc = parse("calc((1rem + 8px) * 2)");
        assert_eq!(calc.px, 16.0);
        assert_eq!(
            calc.rel,
            Some(RelLength {
                value: 2.0,
                unit: Unit::Rem
            })
        );

        assert_eq!(
            parse_calc("calc(10px * 10px)").unwrap().unwrap_err(),
            CalcError::LengthProduct
        );
        assert_eq!(
            parse_calc("calc(10px / 2px)").unwrap().unwrap_err(),
            CalcError::LengthDivisor
        );
        assert_eq!(
            parse_calc("calc(1px / 0)").unwrap().unwrap_err(),
            CalcError::DivisionByZero
        );
    }

    #[test]
    fn only_one_relative_unit_fits_the_record() {
        assert_eq!(
            parse_calc("calc(1em + 1rem)").unwrap().unwrap_err(),
            CalcError::MixedUnits
        );
        assert_eq!(
            parse_calc("calc(50% - 100%)").unwrap().unwrap_err(),
            CalcError::NegativePercent
        );
        assert_eq!(
            parse_calc("calc(-1 * 2em)").unwrap().unwrap_err(),
            CalcError::NegativeRelative
        );
    }

    #[test]
    fn malformed_expressions_are_clear_errors() {
        assert_eq!(
            parse_calc("calc(100% - )").unwrap().unwrap_err(),
            CalcError::Unexpected(')')
        );
        assert_eq!(
            parse_calc("calc(100% - 4px").unwrap().unwrap_err(),
            CalcError::Unbalanced
        );
        assert_eq!(
            parse_calc("calc(100% - 4px) 2px").unwrap().unwrap_err(),
            CalcError::Unbalanced
        );
        assert!(parse_calc("10px").is_none());
        assert!(is_calc("CALC(1px)"));
        // A multi-byte prefix must not slice a character boundary.
        assert!(!is_calc("cálculo(1px)"));
        assert!(parse_calc("cálculo(1px)").is_none());
    }
}
