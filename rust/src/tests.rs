//! Go's tests carried over, against a stand-in session-index on a local port, and the
//! note files read and written as Go reads and writes them.

use std::io::{BufRead, BufReader, Read, Write};
use std::net::{TcpListener, TcpStream};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::Duration;

use super::*;

/// A stand-in session-index: it answers with `status` and keeps what it accepted.
#[derive(Default)]
struct Index {
    status: u16,
    got: Vec<Note>,
    bodies: Vec<String>,
    tokens: Vec<String>,
    requests: usize,
}

fn new_index() -> (Arc<Mutex<Index>>, Outbox, tempfile::TempDir) {
    let x = Arc::new(Mutex::new(Index {
        status: 204,
        ..Default::default()
    }));
    let listener = TcpListener::bind("127.0.0.1:0").unwrap();
    let url = format!("http://{}/changed", listener.local_addr().unwrap());
    let served = x.clone();
    thread::spawn(move || {
        for stream in listener.incoming().flatten() {
            let x = served.clone();
            thread::spawn(move || serve(stream, &x));
        }
    });
    let dir = tempfile::tempdir().unwrap();
    let mut o = Outbox::new(dir.path(), Box::new(|| Ok("tok".to_string())));
    // The test reads a failure's own handling.
    o.http = netclient::Client::new(netclient::Options {
        no_retry: true,
        ..Default::default()
    });
    o.url = url;
    (x, o, dir)
}

fn serve(stream: TcpStream, x: &Mutex<Index>) {
    let mut reader = BufReader::new(stream.try_clone().unwrap());
    let mut stream = stream;
    loop {
        let mut line = String::new();
        if reader.read_line(&mut line).unwrap_or(0) == 0 {
            return;
        }
        let mut length = 0;
        let mut auth = String::new();
        loop {
            let mut h = String::new();
            reader.read_line(&mut h).unwrap();
            let h = h.trim_end();
            if h.is_empty() {
                break;
            }
            let (k, v) = h.split_once(':').unwrap();
            if k.eq_ignore_ascii_case("Content-Length") {
                length = v.trim().parse().unwrap();
            }
            if k.eq_ignore_ascii_case("Authorization") {
                auth = v.trim().to_string();
            }
        }
        let mut body = vec![0; length];
        reader.read_exact(&mut body).unwrap();
        let status = {
            let mut x = x.lock().unwrap();
            x.requests += 1;
            x.tokens.push(auth);
            if x.status == 204 {
                x.got.push(Note::from_json(&body).unwrap());
                x.bodies.push(String::from_utf8(body).unwrap());
            }
            x.status
        };
        write!(stream, "HTTP/1.1 {status} X\r\nContent-Length: 0\r\n\r\n").unwrap();
    }
}

fn waiting_count(o: &Outbox) -> usize {
    waiting(&o.dir).len()
}

fn logs(l: &[&str]) -> Note {
    Note {
        logs: l.iter().map(|s| s.to_string()).collect(),
        ..Default::default()
    }
}

#[test]
fn a_note_is_sent_signed_in_and_forgotten() {
    let (x, o, _dir) = new_index();
    o.send(&logs(&["nelsonpc/tmux/2026-11-09.log"])).unwrap();
    let x = x.lock().unwrap();
    assert_eq!(x.got, vec![logs(&["nelsonpc/tmux/2026-11-09.log"])]);
    assert_eq!(x.tokens[0], "Bearer tok");
    assert_eq!(waiting_count(&o), 0, "notes still waiting");
}

/// A note session-index didn't take goes with the next one, once, and the same file named
/// twice is named once.
#[test]
fn a_note_waits_for_the_next_write() {
    let (x, o, _dir) = new_index();
    x.lock().unwrap().status = 502;
    let err = o.send(&logs(&["nelsonpc/tmux/2026-11-09.log"]));
    assert_eq!(
        err.unwrap_err().to_string(),
        "session-index refused a note: 502 " // Go's format leaves the space too
    );
    assert_eq!(waiting_count(&o), 1);
    x.lock().unwrap().status = 204;
    o.send(&Note {
        logs: vec![
            "nelsonpc/tmux/2026-11-09.log".into(),
            "nelsonpc/shows/2026-11-09.log".into(),
        ],
        transcripts: vec!["nelsonpc/projects/p/a.jsonl".into()],
    })
    .unwrap();
    let x = x.lock().unwrap();
    assert_eq!(x.got.len(), 1, "sent {} notes", x.got.len());
    assert_eq!(
        x.got[0].logs,
        vec![
            "nelsonpc/shows/2026-11-09.log",
            "nelsonpc/tmux/2026-11-09.log"
        ]
    );
    assert_eq!(x.got[0].transcripts, vec!["nelsonpc/projects/p/a.jsonl"]);
    assert_eq!(waiting_count(&o), 0);
}

#[test]
fn a_malformed_note_is_dropped_loudly() {
    let (x, o, _dir) = new_index();
    x.lock().unwrap().status = 400;
    assert!(
        o.send(&logs(&["wrong"])).is_err(),
        "a malformed note reported success"
    );
    assert_eq!(waiting_count(&o), 0, "a malformed note was kept");
}

#[test]
fn nothing_waiting_sends_nothing() {
    let (x, o, _dir) = new_index();
    o.send(&Note::default()).unwrap();
    assert_eq!(x.lock().unwrap().requests, 0);
}

#[test]
fn later_sends_from_run_and_reports_what_failed() {
    let (x, o, _dir) = new_index();
    let o = Arc::new(o);
    x.lock().unwrap().status = 502;
    let runner = {
        let o = o.clone();
        thread::spawn(move || o.run())
    };
    o.later(&logs(&["nas/ntfy/2026-11-09.log"])).unwrap();
    wait_for(|| o.problem().is_some());
    x.lock().unwrap().status = 204;
    o.later(&logs(&["cluster/home-hub/2026-11-09.log"]))
        .unwrap();
    wait_for(|| o.problem().is_none() && waiting_count(&o) == 0);
    {
        let x = x.lock().unwrap();
        assert_eq!(x.got.len(), 1, "got {:?}", x.got);
        assert_eq!(x.got[0].logs.len(), 2, "got {:?}", x.got);
    }
    o.stop();
    runner.join().unwrap();
}

/// wait_for has no deadline of its own: a busy CI runner outlasted one (AHT-130), and a
/// condition that never comes true is caught by the test run's own timeout.
fn wait_for(ok: impl Fn() -> bool) {
    while !ok() {
        thread::sleep(Duration::from_millis(10));
    }
}

/// A note that can't be read is dropped with an error naming it, and the rest still go.
#[test]
fn an_unreadable_note_is_dropped_and_the_rest_sent() {
    let (x, o, dir) = new_index();
    std::fs::write(dir.path().join("1-a.json"), r#"{"logs":[1]}"#).unwrap();
    std::fs::write(dir.path().join("2-b.json"), r#"{"logs":["a.log"]}"#).unwrap();
    std::fs::write(dir.path().join("3-c.tmp"), r#"{"logs":["half.log"]}"#).unwrap();
    let err = o.flush().unwrap_err().to_string();
    assert_eq!(
        err,
        "an unreadable session-index note 1-a.json: json: cannot unmarshal number into Go struct field Note.logs of type string"
    );
    assert_eq!(x.lock().unwrap().got, vec![logs(&["a.log"])]);
    assert_eq!(waiting_count(&o), 0);
    assert!(
        dir.path().join("3-c.tmp").exists(),
        "a half-written note was taken"
    );
}

/// Go's encoder escapes what serde_json leaves, and leaves out an empty list.
#[test]
fn a_note_is_written_as_go_writes_it() {
    let n = Note {
        transcripts: vec![],
        logs: vec!["a<b>&\u{2028}\"\\\n\u{1}é".into()],
    };
    // Go's escapes are built here, as an editor may turn them into their characters.
    let u = |hex: &str| format!("{}u{hex}", '\\');
    let want = format!(
        r#"{{"logs":["a{}b{}{}{}\"\\\n{}é"]}}"#,
        u("003c"),
        u("003e"),
        u("0026"),
        u("2028"),
        u("0001")
    );
    assert_eq!(n.to_json(), want);
    assert_eq!(Note::default().to_json(), "{}");
}

/// Each answer here is what Go's json.Unmarshal gave for the same text.
#[test]
fn a_note_is_read_as_go_reads_it() {
    let ok = |s: &str, t: &[&str], l: &[&str]| {
        let n = Note::from_json(s.as_bytes()).unwrap();
        assert_eq!(n.transcripts, t, "{s}");
        assert_eq!(n.logs, l, "{s}");
    };
    ok("null", &[], &[]);
    ok(r#"{"LOGS":[null,"a"],"logs":["b"]}"#, &[], &["b"]);
    ok(r#"{"Logs":["a"],"logs":null}"#, &[], &[]);
    ok("{\"tran\u{17f}cripts\":[\"k\"]}", &["k"], &[]);
    ok(
        r#"{"other":{"x":[1,2]},"logs":["\ud800x"]}"#,
        &[],
        &["\u{fffd}x"],
    );
    let err = |s: &str, want: &str| {
        assert_eq!(Note::from_json(s.as_bytes()).unwrap_err(), want, "{s}");
    };
    err(
        r#"{"Logs":"x"}"#,
        "json: cannot unmarshal string into Go struct field Note.logs of type []string",
    );
    err(
        "5",
        "json: cannot unmarshal number into Go value of type sessionnote.Note",
    );
    err(
        r#"{"logs":[1],"transcripts":{}}"#,
        "json: cannot unmarshal number into Go struct field Note.logs of type string",
    );
    err("", "unexpected end of JSON input");
}
