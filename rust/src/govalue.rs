//! JSON as Go's `encoding/json` decodes it into a struct. Go walks an object's keys in the
//! order written, each occurrence of a repeated key in turn, and keeps a number as its
//! literal until it knows the field's type; serde_json's `Value` keeps only a repeated
//! key's last value and a number already converted. So a value is held here as written,
//! and decoded into a record field by field as Go does, with Go's error wording.

/// A JSON value as written: an object's keys in order, repeats kept; a number's literal.
#[derive(Debug, PartialEq)]
pub(crate) enum GoValue {
    Null,
    Bool(bool),
    Number(String),
    String(String),
    Array(Vec<GoValue>),
    Object(Vec<(String, GoValue)>),
}

/// Dropped without recursion: Go accepts nesting 10,000 deep, deeper than a Rust stack
/// unwinds one frame per level.
impl Drop for GoValue {
    fn drop(&mut self) {
        let mut stack = Vec::new();
        let take = |v: &mut GoValue, stack: &mut Vec<GoValue>| match v {
            GoValue::Array(items) => stack.append(items),
            GoValue::Object(pairs) => {
                stack.extend(std::mem::take(pairs).into_iter().map(|(_, v)| v))
            }
            _ => {}
        };
        take(self, &mut stack);
        while let Some(mut v) = stack.pop() {
            take(&mut v, &mut stack);
        }
    }
}

impl GoValue {
    /// The whole text as one value, as `json.Unmarshal` takes it: nothing may follow.
    pub(crate) fn parse(data: &[u8]) -> Result<GoValue, String> {
        crate::goscan::unmarshal(data)
    }

    /// The word Go's errors use for the value's kind.
    pub(crate) fn kind(&self) -> &'static str {
        match self {
            GoValue::Null => "null",
            GoValue::Bool(_) => "bool",
            GoValue::Number(_) => "number",
            GoValue::String(_) => "string",
            GoValue::Array(_) => "array",
            GoValue::Object(_) => "object",
        }
    }
}

/// Go's `*UnmarshalTypeError` for a struct field: `value` is the value's kind, or for a
/// number that isn't the field's integer, "number <literal>".
pub(crate) fn field_error(value: &str, field: &str, ty: &str) -> String {
    format!("json: cannot unmarshal {value} into Go struct field {field} of type {ty}")
}

/// Go's `*UnmarshalTypeError` for a whole value of the wrong kind.
pub(crate) fn value_error(v: &GoValue, ty: &str) -> String {
    format!(
        "json: cannot unmarshal {} into Go value of type {ty}",
        v.kind()
    )
}

/// The object's pairs: an object's own, none for null (Go leaves the struct as it was),
/// and an error naming `ty` for anything else.
pub(crate) fn object<'a>(v: &'a GoValue, ty: &str) -> Result<&'a [(String, GoValue)], String> {
    match v {
        GoValue::Object(pairs) => Ok(pairs),
        GoValue::Null => Ok(&[]),
        other => Err(value_error(other, ty)),
    }
}

/// Whether a key names a field, as Go matches them: exactly or in any case.
pub(crate) fn is(key: &str, field: &str) -> bool {
    fold(key) == field
}

/// A key as Go's decoder folds it to match a field whose name is lower-case ASCII: ASCII
/// in lower case, and the two other letters Unicode folds onto ASCII ones, the long s
/// (U+017F, an `s`) and the Kelvin sign (U+212A, a `k`). Any other character matches no
/// such field, and is kept as it is.
pub(crate) fn fold(key: &str) -> String {
    key.chars()
        .map(|c| match c {
            '\u{17f}' => 's',
            '\u{212a}' => 'k',
            c => c.to_ascii_lowercase(),
        })
        .collect()
}
