//! JSON text read as Go's `encoding/json` reads it, byte for byte: its scanner's state
//! machine (scanner.go), so a malformed text fails with Go's own message and nesting is
//! allowed to Go's depth of 10,000; `json.Unmarshal`'s whole-text check; and strings
//! unquoted as Go unquotes them, a surrogate escape that isn't half of a pair and each byte
//! of broken UTF-8 becoming U+FFFD. The values are built without recursion, as a nesting Go
//! accepts is deeper than a Rust stack allows. Taken from auth-client's crate (ATT-78).

use crate::govalue::GoValue;

/// Go's `maxNestingDepth`.
const MAX_DEPTH: usize = 10000;

#[derive(Clone, Copy, PartialEq, Eq)]
enum Parse {
    ObjectKey,
    ObjectValue,
    ArrayValue,
}

/// What a byte did, as Go's scanner reports it; only these four matter here.
#[derive(Clone, Copy, PartialEq, Eq)]
enum Op {
    Continue,
    EndContainer,
    End,
    Error,
}

#[derive(Clone, Copy)]
enum Step {
    BeginValueOrEmpty,
    BeginValue,
    BeginStringOrEmpty,
    BeginString,
    EndValue,
    EndTop,
    InString,
    InStringEsc,
    /// A `\u` escape with this many hex digits read.
    InStringEscU(u8),
    Neg,
    One,
    Zero,
    Dot,
    Dot0,
    E,
    ESign,
    E0,
    /// `true`, `false` or `null`: the letters still expected, the word, how many matched.
    Literal(&'static [u8], &'static str, usize),
    Error,
}

struct Scanner {
    step: Step,
    parse: Vec<Parse>,
    end_top: bool,
    err: Option<String>,
}

fn is_space(c: u8) -> bool {
    matches!(c, b' ' | b'\t' | b'\r' | b'\n')
}

/// Go's `quoteChar`: the byte as a character in single quotes, the byte read as the code
/// point of the same number, escaped as `strconv.Quote` escapes it.
fn quote_char(c: u8) -> String {
    let inner = match c {
        b'\'' => "\\'".to_string(),
        b'"' => "\"".to_string(),
        b'\\' => "\\\\".to_string(),
        0x07 => "\\a".to_string(),
        0x08 => "\\b".to_string(),
        0x0c => "\\f".to_string(),
        b'\n' => "\\n".to_string(),
        b'\r' => "\\r".to_string(),
        b'\t' => "\\t".to_string(),
        0x0b => "\\v".to_string(),
        c if c < 0x20 || c == 0x7f => format!("\\x{c:02x}"),
        // C1 controls, the no-break space and the soft hyphen don't print in Go.
        c if (0x80..=0xa0).contains(&c) || c == 0xad => format!("\\u{c:04x}"),
        c => char::from(c).to_string(),
    };
    format!("'{inner}'")
}

impl Scanner {
    fn new() -> Scanner {
        Scanner {
            step: Step::BeginValue,
            parse: Vec::new(),
            end_top: false,
            err: None,
        }
    }

    fn error(&mut self, c: u8, context: &str) -> Op {
        self.step = Step::Error;
        self.err = Some(format!("invalid character {} {context}", quote_char(c)));
        Op::Error
    }

    fn push(&mut self, c: u8, p: Parse) -> Op {
        self.parse.push(p);
        if self.parse.len() <= MAX_DEPTH {
            Op::Continue
        } else {
            self.error(c, "exceeded max depth")
        }
    }

    fn pop(&mut self) {
        self.parse.pop();
        if self.parse.is_empty() {
            self.step = Step::EndTop;
            self.end_top = true;
        } else {
            self.step = Step::EndValue;
        }
    }

    fn step(&mut self, c: u8) -> Op {
        let digit = c.is_ascii_digit();
        match self.step {
            Step::BeginValueOrEmpty => {
                if is_space(c) {
                    Op::Continue
                } else if c == b']' {
                    self.end_value(c)
                } else {
                    self.begin_value(c)
                }
            }
            Step::BeginValue => self.begin_value(c),
            Step::BeginStringOrEmpty => {
                if is_space(c) {
                    Op::Continue
                } else if c == b'}' {
                    let n = self.parse.len();
                    self.parse[n - 1] = Parse::ObjectValue;
                    self.end_value(c)
                } else {
                    self.begin_string(c)
                }
            }
            Step::BeginString => self.begin_string(c),
            Step::EndValue => self.end_value(c),
            Step::EndTop => self.end_top(c),
            Step::InString => match c {
                b'"' => self.go(Step::EndValue),
                b'\\' => self.go(Step::InStringEsc),
                c if c < 0x20 => self.error(c, "in string literal"),
                _ => Op::Continue,
            },
            Step::InStringEsc => match c {
                b'b' | b'f' | b'n' | b'r' | b't' | b'\\' | b'/' | b'"' => self.go(Step::InString),
                b'u' => self.go(Step::InStringEscU(0)),
                _ => self.error(c, "in string escape code"),
            },
            Step::InStringEscU(n) if c.is_ascii_hexdigit() => self.go(if n == 3 {
                Step::InString
            } else {
                Step::InStringEscU(n + 1)
            }),
            Step::InStringEscU(_) => self.error(c, "in \\u hexadecimal character escape"),
            Step::Neg if c == b'0' => self.go(Step::Zero),
            Step::Neg if (b'1'..=b'9').contains(&c) => self.go(Step::One),
            Step::Neg => self.error(c, "in numeric literal"),
            Step::One if digit => Op::Continue,
            Step::One | Step::Zero => self.zero(c),
            Step::Dot if digit => self.go(Step::Dot0),
            Step::Dot => self.error(c, "after decimal point in numeric literal"),
            Step::Dot0 if digit => Op::Continue,
            Step::Dot0 if c == b'e' || c == b'E' => self.go(Step::E),
            Step::E0 if digit => Op::Continue,
            Step::Dot0 | Step::E0 => self.end_value(c),
            Step::E if c == b'+' || c == b'-' => self.go(Step::ESign),
            Step::E | Step::ESign if digit => self.go(Step::E0),
            Step::E | Step::ESign => self.error(c, "in exponent of numeric literal"),
            Step::Literal(rest, word, i) if c == rest[i] => self.go(if i + 1 == rest.len() {
                Step::EndValue
            } else {
                Step::Literal(rest, word, i + 1)
            }),
            Step::Literal(rest, word, i) => {
                let context = format!("in literal {word} (expecting {})", quote_char(rest[i]));
                self.error(c, &context)
            }
            Step::Error => Op::Error,
        }
    }

    fn go(&mut self, step: Step) -> Op {
        self.step = step;
        Op::Continue
    }

    fn begin_value(&mut self, c: u8) -> Op {
        match c {
            c if is_space(c) => Op::Continue,
            b'{' => {
                self.step = Step::BeginStringOrEmpty;
                self.push(c, Parse::ObjectKey)
            }
            b'[' => {
                self.step = Step::BeginValueOrEmpty;
                self.push(c, Parse::ArrayValue)
            }
            b'"' => self.go(Step::InString),
            b'-' => self.go(Step::Neg),
            b'0' => self.go(Step::Zero),
            b't' => self.go(Step::Literal(b"rue", "true", 0)),
            b'f' => self.go(Step::Literal(b"alse", "false", 0)),
            b'n' => self.go(Step::Literal(b"ull", "null", 0)),
            b'1'..=b'9' => self.go(Step::One),
            _ => self.error(c, "looking for beginning of value"),
        }
    }

    fn begin_string(&mut self, c: u8) -> Op {
        match c {
            c if is_space(c) => Op::Continue,
            b'"' => self.go(Step::InString),
            _ => self.error(c, "looking for beginning of object key string"),
        }
    }

    /// After `0` or the digits of a number: a fraction, an exponent, or the value's end.
    fn zero(&mut self, c: u8) -> Op {
        match c {
            b'.' => self.go(Step::Dot),
            b'e' | b'E' => self.go(Step::E),
            _ => self.end_value(c),
        }
    }

    fn end_value(&mut self, c: u8) -> Op {
        let Some(&top) = self.parse.last() else {
            self.step = Step::EndTop;
            self.end_top = true;
            return self.end_top(c);
        };
        if is_space(c) {
            return self.go(Step::EndValue);
        }
        let n = self.parse.len() - 1;
        match (top, c) {
            (Parse::ObjectKey, b':') => {
                self.parse[n] = Parse::ObjectValue;
                self.go(Step::BeginValue)
            }
            (Parse::ObjectKey, _) => self.error(c, "after object key"),
            (Parse::ObjectValue, b',') => {
                self.parse[n] = Parse::ObjectKey;
                self.go(Step::BeginString)
            }
            (Parse::ObjectValue, b'}') | (Parse::ArrayValue, b']') => {
                self.pop();
                Op::EndContainer
            }
            (Parse::ObjectValue, _) => self.error(c, "after object key:value pair"),
            (Parse::ArrayValue, b',') => self.go(Step::BeginValue),
            (Parse::ArrayValue, _) => self.error(c, "after array element"),
        }
    }

    /// After the top-level value: anything but space is an error on the next byte, as Go
    /// reports it.
    fn end_top(&mut self, c: u8) -> Op {
        if !is_space(c) {
            self.error(c, "after top-level value");
        }
        Op::End
    }

    /// Go's `scanner.eof`.
    fn eof(&mut self) -> Result<(), String> {
        if let Some(e) = &self.err {
            return Err(e.clone());
        }
        if self.end_top {
            return Ok(());
        }
        self.step(b' ');
        if self.end_top {
            return Ok(());
        }
        Err(self
            .err
            .clone()
            .unwrap_or_else(|| "unexpected end of JSON input".to_string()))
    }
}

/// The whole text as one value, as `json.Unmarshal` takes it: anything but space after the
/// value is an error.
pub(crate) fn unmarshal(data: &[u8]) -> Result<GoValue, String> {
    let mut s = Scanner::new();
    for &c in data {
        if s.step(c) == Op::Error {
            return Err(s.err.unwrap_or_default());
        }
    }
    s.eof()?;
    Ok(build(data))
}

/// A string's bytes between its quotes, unquoted as Go's `unquoteBytes` does. The text has
/// passed the scanner, so every escape is well formed.
fn unquote(s: &[u8]) -> String {
    let hex4 = |at: usize| -> Option<u32> {
        if s.get(at) != Some(&b'\\') || s.get(at + 1) != Some(&b'u') {
            return None;
        }
        u32::from_str_radix(std::str::from_utf8(s.get(at + 2..at + 6)?).ok()?, 16).ok()
    };
    let mut out: Vec<u8> = Vec::with_capacity(s.len());
    let push = |out: &mut Vec<u8>, c: char| {
        let mut buf = [0u8; 4];
        out.extend_from_slice(c.encode_utf8(&mut buf).as_bytes());
    };
    let mut i = 0;
    while i < s.len() {
        if s[i] != b'\\' {
            // Raw bytes are copied; broken UTF-8 among them becomes U+FFFD below.
            out.push(s[i]);
            i += 1;
            continue;
        }
        let named = match s[i + 1] {
            b'b' => Some('\u{8}'),
            b'f' => Some('\u{c}'),
            b'n' => Some('\n'),
            b'r' => Some('\r'),
            b't' => Some('\t'),
            b'u' => None,
            other => Some(char::from(other)),
        };
        if let Some(c) = named {
            push(&mut out, c);
            i += 2;
            continue;
        }
        let u = hex4(i).unwrap_or(0xFFFD);
        if (0xD800..0xE000).contains(&u) {
            match hex4(i + 6) {
                Some(l) if u < 0xDC00 && (0xDC00..0xE000).contains(&l) => {
                    let c = 0x10000 + ((u - 0xD800) << 10) + (l - 0xDC00);
                    push(&mut out, char::from_u32(c).unwrap_or('\u{fffd}'));
                    i += 12;
                }
                _ => {
                    push(&mut out, '\u{fffd}');
                    i += 6;
                }
            }
            continue;
        }
        push(&mut out, char::from_u32(u).unwrap_or('\u{fffd}'));
        i += 6;
    }
    go_json_text(&out)
}

/// A container being filled while building.
enum Open {
    Object(Vec<(String, GoValue)>, Option<String>),
    Array(Vec<GoValue>),
}

/// The value of a text the scanner accepted, built with a stack of its own.
fn build(data: &[u8]) -> GoValue {
    let mut open: Vec<Open> = Vec::new();
    let mut i = 0;
    loop {
        while i < data.len() && (is_space(data[i]) || data[i] == b',' || data[i] == b':') {
            i += 1;
        }
        let value = match data.get(i) {
            Some(b'{') => {
                open.push(Open::Object(Vec::new(), None));
                i += 1;
                continue;
            }
            Some(b'[') => {
                open.push(Open::Array(Vec::new()));
                i += 1;
                continue;
            }
            Some(b'}' | b']') => {
                i += 1;
                match open.pop() {
                    Some(Open::Object(pairs, _)) => GoValue::Object(pairs),
                    Some(Open::Array(items)) => GoValue::Array(items),
                    None => GoValue::Null,
                }
            }
            Some(b'"') => {
                let start = i + 1;
                let mut j = start;
                while data[j] != b'"' {
                    j += if data[j] == b'\\' { 2 } else { 1 };
                }
                i = j + 1;
                let s = unquote(&data[start..j]);
                if let Some(Open::Object(_, key @ None)) = open.last_mut() {
                    *key = Some(s);
                    continue;
                }
                GoValue::String(s)
            }
            Some(b't') => {
                i += 4;
                GoValue::Bool(true)
            }
            Some(b'f') => {
                i += 5;
                GoValue::Bool(false)
            }
            Some(b'n') => {
                i += 4;
                GoValue::Null
            }
            Some(_) => {
                let start = i;
                while i < data.len()
                    && matches!(data[i], b'-' | b'+' | b'.' | b'e' | b'E' | b'0'..=b'9')
                {
                    i += 1;
                }
                GoValue::Number(String::from_utf8_lossy(&data[start..i]).into_owned())
            }
            None => return GoValue::Null,
        };
        match open.last_mut() {
            Some(Open::Object(pairs, key)) => pairs.push((key.take().unwrap_or_default(), value)),
            Some(Open::Array(items)) => items.push(value),
            None => return value,
        }
    }
}

/// Bytes as a Go string read from JSON: each byte of broken UTF-8 becomes U+FFFD.
fn go_json_text(mut bytes: &[u8]) -> String {
    let mut out = String::with_capacity(bytes.len());
    loop {
        match std::str::from_utf8(bytes) {
            Ok(s) => {
                out.push_str(s);
                return out;
            }
            Err(e) => {
                let (valid, rest) = bytes.split_at(e.valid_up_to());
                out.push_str(std::str::from_utf8(valid).unwrap_or_default());
                out.push(char::REPLACEMENT_CHARACTER);
                bytes = &rest[1..];
            }
        }
    }
}
