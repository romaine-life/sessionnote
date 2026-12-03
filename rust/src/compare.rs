//! Note files and notes side by side with the Go package (ATT-84). Go's `TestCompare`
//! (compare_test.go) writes generated note texts with what Go's `json.Unmarshal` made of
//! each, and generated notes with what `json.Marshal` wrote, into `$CMP_DIR/go-notes.json`;
//! this test runs the same through the crate and prints the counts and every difference.
//! With no `CMP_DIR` it returns at once, so `cargo test` passes over it.

use serde_json::Value;

use crate::Note;

#[test]
fn every_note_is_read_and_written_as_go_does() {
    let Some(dir) = std::env::var("CMP_DIR").ok().filter(|d| !d.is_empty()) else {
        return;
    };
    let cases: Vec<Value> =
        serde_json::from_slice(&std::fs::read(format!("{dir}/go-notes.json")).unwrap()).unwrap();
    let mut counts = std::collections::BTreeMap::<String, (usize, usize)>::new();
    for c in &cases {
        let (op, input) = (c["op"].as_str().unwrap(), c["in"].as_str().unwrap());
        let got = match op {
            "read" => match Note::from_json(input.as_bytes()) {
                Ok(n) => n.to_json(),
                Err(e) => format!("error: {e}"),
            },
            _ => {
                let v: Value = serde_json::from_str(input).unwrap();
                let list = |k: &str| -> Vec<String> {
                    v[k].as_array()
                        .map(|a| a.iter().map(|s| s.as_str().unwrap().to_string()).collect())
                        .unwrap_or_default()
                };
                Note {
                    transcripts: list("transcripts"),
                    logs: list("logs"),
                }
                .to_json()
            }
        };
        let want = c["out"].as_str().unwrap();
        let n = counts.entry(op.to_string()).or_default();
        n.0 += 1;
        if got != want {
            n.1 += 1;
            println!("DIFF {op} {input:?}\n  go:   {want:?}\n  rust: {got:?}");
        }
    }
    let mut total = (0, 0);
    for (op, (n, d)) in &counts {
        println!("{op}: {n} cases, {d} differences");
        total = (total.0 + n, total.1 + d);
    }
    println!("all: {} cases, {} differences", total.0, total.1);
    assert_eq!(total.1, 0);
}
