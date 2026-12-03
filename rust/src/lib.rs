//! Tells session-index which files a writer just wrote to its shares (AHT-107, SESSIDX-6),
//! as the Go package does. session-index reads the shares over the network, where it can't
//! see other machines' writes, so each writer sends a note naming the files, and
//! session-index reads them from the place it stored. A note waits in an outbox until
//! session-index accepts it; the writer's next write sends it again, and session-index's own
//! start reads everything it missed, so nothing runs on a timer.
//!
//! Go's notes and Rust's are the same files, so a Go writer and a Rust one can share an
//! outbox while both exist.

mod gojson;
mod goscan;
mod govalue;
#[cfg(test)]
mod tests;

use std::fmt;
use std::fs;
use std::io::{self, Read};
use std::path::{Path, PathBuf};
use std::sync::{Condvar, Mutex};
use std::time::{SystemTime, UNIX_EPOCH};

use govalue::GoValue;

/// session-index's note endpoint.
pub const URL: &str = "https://session-index.home.romaine.life/changed";

/// Names files that grew, each relative to its share's root with forward slashes:
/// transcripts and launches under claude-transcripts, days of logs under app-logs.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Note {
    pub transcripts: Vec<String>,
    pub logs: Vec<String>,
}

impl Note {
    fn empty(&self) -> bool {
        self.transcripts.is_empty() && self.logs.is_empty()
    }

    /// The note as Go's `json.Marshal` writes it, an empty list left out.
    fn to_json(&self) -> String {
        let mut out = String::from("{");
        for (name, list) in [("transcripts", &self.transcripts), ("logs", &self.logs)] {
            if list.is_empty() {
                continue;
            }
            if out.len() > 1 {
                out.push(',');
            }
            gojson::string(&mut out, name);
            out.push_str(":[");
            for (i, s) in list.iter().enumerate() {
                if i > 0 {
                    out.push(',');
                }
                gojson::string(&mut out, s);
            }
            out.push(']');
        }
        out.push('}');
        out
    }

    /// A note file read as Go's `json.Unmarshal` reads it into a `Note`: keys in any case,
    /// a null emptying a list, a null in a list an empty name, and the first value of the
    /// wrong type the error, in Go's words.
    fn from_json(data: &[u8]) -> Result<Note, String> {
        let v = GoValue::parse(data)?;
        let mut note = Note::default();
        let mut first_err = None;
        for (key, value) in govalue::object(&v, "sessionnote.Note")? {
            let (list, field) = if govalue::is(key, "transcripts") {
                (&mut note.transcripts, "Note.transcripts")
            } else if govalue::is(key, "logs") {
                (&mut note.logs, "Note.logs")
            } else {
                continue;
            };
            match value {
                GoValue::Null => list.clear(),
                GoValue::Array(items) => {
                    list.clear();
                    for item in items {
                        list.push(match item {
                            GoValue::String(s) => s.clone(),
                            GoValue::Null => String::new(),
                            other => {
                                first_err.get_or_insert_with(|| {
                                    govalue::field_error(other.kind(), field, "string")
                                });
                                String::new()
                            }
                        });
                    }
                }
                other => {
                    first_err.get_or_insert_with(|| {
                        govalue::field_error(other.kind(), field, "[]string")
                    });
                }
            }
        }
        match first_err {
            Some(err) => Err(err),
            None => Ok(note),
        }
    }
}

/// What kept a note from session-index, in the Go package's words. Several are one error
/// whose lines are each one, as Go's `errors.Join` writes them.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Error(String);

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(&self.0)
    }
}

impl std::error::Error for Error {}

/// Go's `errors.Join`: the errors present, one to a line, or none.
fn join(errs: impl IntoIterator<Item = Option<String>>) -> Result<(), Error> {
    let lines: Vec<String> = errs.into_iter().flatten().collect();
    if lines.is_empty() {
        Ok(())
    } else {
        Err(Error(lines.join("\n")))
    }
}

/// A session-index token for this machine.
pub type Token =
    Box<dyn Fn() -> Result<String, Box<dyn std::error::Error + Send + Sync>> + Send + Sync>;

#[derive(Default)]
struct Wake {
    pending: bool,
    stopped: bool,
}

/// Holds notes session-index hasn't accepted, one file each in `dir`, so writers running
/// at once never write the same file.
pub struct Outbox {
    pub dir: PathBuf,
    /// A session-index token for this machine.
    pub token: Token,
    pub url: String,
    pub http: netclient::Client,

    flushing: Mutex<()>,
    wake: Mutex<Wake>,
    woken: Condvar,
    last: Mutex<Option<Error>>,
}

impl Outbox {
    /// An outbox in `dir` sending to session-index.
    pub fn new(dir: impl Into<PathBuf>, token: Token) -> Outbox {
        Outbox {
            dir: dir.into(),
            token,
            url: URL.to_string(),
            http: netclient::client().clone(),
            flushing: Mutex::new(()),
            wake: Mutex::new(Wake::default()),
            woken: Condvar::new(),
            last: Mutex::new(None),
        }
    }

    /// Keeps `n` for `run` to send, so a writer streaming lines never waits on
    /// session-index.
    pub fn later(&self, n: &Note) -> Result<(), Error> {
        if n.empty() {
            return Ok(());
        }
        self.keep(n)
            .map_err(|e| Error(format!("keeping a session-index note: {e}")))?;
        lock(&self.wake).pending = true;
        self.woken.notify_all();
        Ok(())
    }

    /// Sends what `later` kept, each time it keeps something, until `stop` is called. Go's
    /// `Run` took a context for this; a send already under way finishes first.
    pub fn run(&self) {
        loop {
            {
                let mut w = lock(&self.wake);
                while !w.pending && !w.stopped {
                    w = self.woken.wait(w).unwrap_or_else(|e| e.into_inner());
                }
                if w.stopped {
                    return;
                }
                w.pending = false;
            }
            let err = self.flush().err();
            *lock(&self.last) = err;
        }
    }

    /// Ends `run`, as cancelling the context given to Go's `Run` did.
    pub fn stop(&self) {
        lock(&self.wake).stopped = true;
        self.woken.notify_all();
    }

    /// What kept `run`'s last send from session-index, or `None`.
    pub fn problem(&self) -> Option<Error> {
        lock(&self.last).clone()
    }

    /// Keeps `n` and sends it with any notes still waiting.
    pub fn send(&self, n: &Note) -> Result<(), Error> {
        if !n.empty() {
            self.keep(n)
                .map_err(|e| Error(format!("keeping a session-index note: {e}")))?;
        }
        self.flush()
    }

    fn keep(&self, n: &Note) -> Result<(), String> {
        mkdir_all(&self.dir).map_err(|e| path_error("mkdir", &self.dir, &e))?;
        let mut id = [0u8; 8];
        let _ = getrandom::fill(&mut id);
        let nanos = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .map(|d| d.as_nanos())
            .unwrap_or(0);
        let hex: String = id.iter().map(|b| format!("{b:02x}")).collect();
        let name = self.dir.join(format!("{nanos}-{hex}"));
        let tmp = with_ext(&name, ".tmp");
        let json = with_ext(&name, ".json");
        write_file(&tmp, n.to_json().as_bytes()).map_err(|e| path_error("open", &tmp, &e))?;
        fs::rename(&tmp, &json).map_err(|e| {
            format!(
                "rename {} {}: {}",
                tmp.display(),
                json.display(),
                os_text(&e)
            )
        })
    }

    /// Sends every waiting note as one, and removes them once session-index accepts it. A
    /// note session-index refuses as malformed is removed too, with an error: sending it
    /// again can't help, and keeping it would hold back every note after it.
    pub fn flush(&self) -> Result<(), Error> {
        let _one = lock(&self.flushing);
        let files = waiting(&self.dir);
        if files.is_empty() {
            return Ok(());
        }
        let mut all = Note::default();
        let mut bad = Vec::new();
        for f in &files {
            let read = match read_file(f) {
                Err(e) if e.kind() == io::ErrorKind::NotFound => continue, // Another writer's flush sent it.
                Err(e) => Err(path_error("read", f, &e)),
                Ok(b) => Note::from_json(&b),
            };
            match read {
                Ok(n) => {
                    all.transcripts.extend(n.transcripts);
                    all.logs.extend(n.logs);
                }
                Err(e) => {
                    let base = f.file_name().unwrap_or_default().to_string_lossy();
                    bad.push(Some(format!(
                        "an unreadable session-index note {base}: {e}"
                    )));
                    remove(f);
                }
            }
        }
        distinct(&mut all.transcripts);
        distinct(&mut all.logs);
        if all.empty() {
            return join(bad);
        }
        let sent = self.post(&all);
        if matches!(sent, Ok(()) | Err(Post::Refused(400, _))) {
            for f in &files {
                remove(f);
            }
        }
        bad.push(sent.err().map(|e| e.to_string()));
        join(bad)
    }

    fn post(&self, n: &Note) -> Result<(), Post> {
        let token =
            (self.token)().map_err(|e| Post::Other(format!("a session-index token: {e}")))?;
        let req = netclient::Request::post(&self.url, "application/json", n.to_json())
            .header("Authorization", &format!("Bearer {token}"))
            // session-index reads the files a note names again, so a repeat is harmless.
            .idempotent();
        let mut resp = self
            .http
            .send(req)
            .map_err(|e| Post::Other(format!("sending session-index a note: {e}")))?;
        if resp.status() == 204 {
            return Ok(());
        }
        let mut body = Vec::new();
        let _ = resp.body().take(512).read_to_end(&mut body);
        Err(Post::Refused(
            resp.status(),
            String::from_utf8_lossy(&body).trim().to_string(),
        ))
    }
}

/// Why a post failed: session-index's answer, or no answer.
enum Post {
    Refused(u16, String),
    Other(String),
}

impl fmt::Display for Post {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Post::Refused(status, body) => {
                write!(f, "session-index refused a note: {status} {body}")
            }
            Post::Other(e) => f.write_str(e),
        }
    }
}

fn lock<T>(m: &Mutex<T>) -> std::sync::MutexGuard<'_, T> {
    m.lock().unwrap_or_else(|e| e.into_inner())
}

/// The notes waiting in `dir`, as Go's `filepath.Glob(dir/*.json)` lists them: every entry
/// whose name ends in `.json`, sorted by name; none when the folder can't be read.
fn waiting(dir: &Path) -> Vec<PathBuf> {
    let Ok(entries) = fs::read_dir(dir) else {
        return Vec::new();
    };
    let mut names: Vec<String> = entries
        .flatten()
        .filter_map(|e| e.file_name().into_string().ok())
        .filter(|n| n.ends_with(".json"))
        .collect();
    names.sort();
    names.into_iter().map(|n| dir.join(n)).collect()
}

/// Go's `slices.Sort` then `slices.Compact`.
fn distinct(s: &mut Vec<String>) {
    s.sort();
    s.dedup();
}

/// Go's `os.Remove`: a file, or an empty folder; a failure is ignored, as the Go ignores it.
fn remove(p: &Path) {
    if fs::remove_file(p).is_err() {
        let _ = fs::remove_dir(p);
    }
}

fn with_ext(p: &Path, ext: &str) -> PathBuf {
    let mut s = p.as_os_str().to_owned();
    s.push(ext);
    PathBuf::from(s)
}

/// Go's `os.ReadFile`. Go opens a folder on Windows and fails reading it, where Rust fails
/// opening it, so a folder named like a note fails with Go's error.
fn read_file(p: &Path) -> io::Result<Vec<u8>> {
    #[cfg(windows)]
    if p.is_dir() {
        const ERROR_INVALID_FUNCTION: i32 = 1;
        return Err(io::Error::from_raw_os_error(ERROR_INVALID_FUNCTION));
    }
    fs::read(p)
}

/// Go's `os.MkdirAll(dir, 0o755)`.
fn mkdir_all(dir: &Path) -> io::Result<()> {
    let mut b = fs::DirBuilder::new();
    b.recursive(true);
    #[cfg(unix)]
    std::os::unix::fs::DirBuilderExt::mode(&mut b, 0o755);
    b.create(dir)
}

/// Go's `os.WriteFile(name, b, 0o644)`.
fn write_file(name: &Path, b: &[u8]) -> io::Result<()> {
    use std::io::Write;
    let mut o = fs::OpenOptions::new();
    o.write(true).create(true).truncate(true);
    #[cfg(unix)]
    std::os::unix::fs::OpenOptionsExt::mode(&mut o, 0o644);
    o.open(name)?.write_all(b)
}

/// Go's `*os.PathError` text: the operation, the path and the system's message.
fn path_error(op: &str, path: &Path, e: &io::Error) -> String {
    format!("{op} {}: {}", path.display(), os_text(e))
}

/// The system's message for an error as Go words it: without Rust's " (os error N)", and
/// on Unix in lower case, as Go's own table of messages has them.
fn os_text(e: &io::Error) -> String {
    let s = e.to_string();
    let s = match s.rfind(" (os error ") {
        Some(i) if s.ends_with(')') => s[..i].to_string(),
        _ => s,
    };
    if cfg!(unix) {
        let mut c = s.chars();
        if let Some(first) = c.next() {
            return first.to_lowercase().chain(c).collect();
        }
    }
    s
}
