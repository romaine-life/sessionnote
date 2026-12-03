//! A JSON string written byte for byte as Go's `encoding/json` writes it: Go escapes `<`,
//! `>` and `&` as six-byte `\u00XX` escapes, and U+2028 and U+2029, where serde_json does
//! neither. Taken from auth-client's crate (ATT-80), which proved it against Go.

const HEX: &[u8; 16] = b"0123456789abcdef";

/// A string as Go's encoder writes it, with HTML escaping on (the default).
pub(crate) fn string(out: &mut String, s: &str) {
    out.push('"');
    for c in s.chars() {
        match c {
            '\\' => out.push_str("\\\\"),
            '"' => out.push_str("\\\""),
            '\u{8}' => out.push_str("\\b"),
            '\u{c}' => out.push_str("\\f"),
            '\n' => out.push_str("\\n"),
            '\r' => out.push_str("\\r"),
            '\t' => out.push_str("\\t"),
            '<' | '>' | '&' | '\u{0}'..='\u{1f}' => {
                let b = c as u8;
                out.push_str("\\u00");
                out.push(HEX[(b >> 4) as usize] as char);
                out.push(HEX[(b & 0xF) as usize] as char);
            }
            '\u{2028}' => out.push_str("\\u2028"),
            '\u{2029}' => out.push_str("\\u2029"),
            c => out.push(c),
        }
    }
    out.push('"');
}
