use base64::Engine;
use serde::Deserialize;
use serde_json::json;
use std::fs;
use std::path::Path;

#[derive(Deserialize)]
struct File { name: String, #[serde(default)] b64: String, #[serde(default)] dir: bool }
#[derive(Deserialize)]
struct Op { op: String, #[serde(default)] transcripts: Option<Vec<String>>, #[serde(default)] logs: Option<Vec<String>> }
#[derive(Deserialize)]
struct Scenario { id: String, #[serde(default)] files: Vec<File>, ops: Vec<Op>, status: u16, body_hex: String,
    #[serde(default)] token_err: String, #[serde(default)] url: String, #[serde(default)] no_dir: bool }

fn generated(name: &str) -> bool {
    let Some((stem, ext)) = name.rsplit_once('.') else { return false };
    if ext != "json" && ext != "tmp" { return false }
    let Some((t, h)) = stem.split_once('-') else { return false };
    !t.is_empty() && t.bytes().all(|b| b.is_ascii_digit()) && h.len() == 16 && h.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
}

fn main() {
    let a: Vec<String> = std::env::args().collect();
    let scs: Vec<Scenario> = serde_json::from_slice(&fs::read(&a[1]).unwrap()).unwrap();
    let rec = fs::read_to_string(&a[2]).unwrap();
    let base = Path::new(&a[3]);
    for sc in scs {
        let dir = base.join(&sc.id);
        if !sc.no_dir { fs::create_dir_all(&dir).unwrap(); }
        for f in &sc.files {
            let p = dir.join(&f.name);
            if f.dir { fs::create_dir_all(&p).unwrap(); continue }
            fs::write(&p, base64::engine::general_purpose::STANDARD.decode(&f.b64).unwrap()).unwrap();
        }
        let terr = sc.token_err.clone();
        let id = sc.id.clone();
        let mut o = sessionnote::Outbox::new(&dir, Box::new(move || {
            if !terr.is_empty() { return Err(terr.clone().into()) }
            Ok(format!("tok-{id}"))
        }));
        o.http = netclient::Client::new(netclient::Options { no_retry: true, ..Default::default() });
        o.url = format!("http://{rec}/s/{}/{}/{}/changed", sc.status, sc.body_hex, sc.id);
        if !sc.url.is_empty() { o.url = sc.url.clone(); }
        let ds = dir.display().to_string();
        let mut errs = Vec::new();
        for p in &sc.ops {
            let n = sessionnote::Note { transcripts: p.transcripts.clone().unwrap_or_default(), logs: p.logs.clone().unwrap_or_default() };
            let r = match p.op.as_str() { "send" => o.send(&n), "later" => o.later(&n), _ => o.flush() };
            errs.push(match r { Ok(()) => "<nil>".to_string(), Err(e) => e.to_string().replace(&ds, "<DIR>") });
        }
        let mut left = Vec::new();
        if let Ok(rd) = fs::read_dir(&dir) {
            for e in rd.flatten() {
                let real = e.file_name().to_string_lossy().to_string();
                let mut name = real.clone();
                if generated(&name) { name = format!("<new>.{}", name.rsplit_once('.').unwrap().1); }
                if e.file_type().unwrap().is_dir() { left.push(format!("{name}/")); continue }
                let data = fs::read(dir.join(&real)).unwrap();
                left.push(format!("{name}={}", String::from_utf8_lossy(&data)));
            }
        }
        left.sort();
        println!("{}", json!({"id": sc.id, "errs": errs, "left": left}));
    }
}
