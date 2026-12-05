# sessionnote

> A library of [ordos](https://forgejo.romaine.life/ordos/ordos): ordos is its first consumer,
> and what ordos needs decides a change here. Repositories outside ordos use it too, from
> `forgejo.romaine.life/ordos/sessionnote`; what they need comes second.

Tells session-index which files a writer just wrote to its shares
([AHT-107](https://openproject.home.romaine.life/wp/AHT-107)). session-index reads the shares over the
network, where it can't see other machines' writes, so each writer sends a note naming the files,
and session-index reads them from the place it stored. A note waits in an outbox until session-index
accepts it; the writer's next write sends it again, and session-index's own start reads everything
it missed, so nothing runs on a timer. Its calls go through
[netclient](https://forgejo.romaine.life/ordos/netclient).

It was at-home-tools' `sessionnote` package until shared packages got repositories of their own
([AGT-85](https://openproject.home.romaine.life/wp/AGT-85),
[AHT-258](https://openproject.home.romaine.life/wp/AHT-258)).

## Using it

```text
require forgejo.romaine.life/ordos/sessionnote v0.1.0
```

```go
import "forgejo.romaine.life/ordos/sessionnote"
```

**Rust** (`sessionnote`, by git tag): a Go module and a Rust crate (`rust/`) with the same
behavior, taken as [logline](https://forgejo.romaine.life/ordos/logline) is. The Go goes
when its last Go importer has converted
([ATT-52](https://openproject.home.romaine.life/wp/ATT-52)).

```toml
sessionnote = { git = "https://forgejo.romaine.life/ordos/sessionnote", tag = "v0.1.2" }
```

```rust
let notes = Arc::new(sessionnote::Outbox::new(dir, Box::new(|| token("session-index"))));
std::thread::spawn({ let n = notes.clone(); move || n.run() }); // sends what later keeps
notes.later(&sessionnote::Note { logs: vec![day.into()], ..Default::default() })?;
```

| Go | Rust |
| --- | --- |
| `New(dir, token)` | `Outbox::new(dir, token)`; `token` is `Fn() -> Result<String, _>` |
| `Outbox{Dir, Token, URL, HTTP}` | `dir`, `token`, `url`, `http` (a `netclient::Client`) |
| `Later(n)`, `Send(ctx, n)`, `Flush(ctx)` | `later(&n)`, `send(&n)`, `flush()` |
| `Run(ctx)` until the context ends | `run()` until `stop()` |
| `Problem()` | `problem()`, an `Option<Error>` |
| `Note{Transcripts, Logs}` | `Note { transcripts, logs }` |

The two read and write the same note files, so a Go writer and a Rust one can share an outbox.
A note file is read as Go's `encoding/json` reads it (keys in any case, a `null` emptying a
list, Go's error wording) and a note is sent as Go writes it, byte for byte. Measured against
the Go on 229 scripted outboxes (378 calls; notes with escapes and non-ASCII names; well-formed,
malformed and odd note files; every answer from session-index): the 214 requests session-index
received, the errors returned and the files left are identical, but for an outbox URL that
doesn't parse, where Go fails making the request and Rust fails sending it, in other words.

## Testing

`go test ./...` and `cargo test`, against local test servers.

The comparison with Go runs only when `CMP_DIR` names a scratch folder: `go test -run
TestCompare .` writes generated note files and notes with Go's answers there, and `cargo test
compare -- --nocapture` checks the crate against them. On 2026-12-03 (Go 1.26.4), with the
crate on [gojson](https://forgejo.romaine.life/ordos/gojson) v0.1.0 in place of its own
copy of Go's JSON code: 8,000 cases (5,000 texts through `json.Unmarshal`, keys in any case,
repeats, nulls, wrong types and broken JSON among them; 3,000 notes through `json.Marshal`);
every answer Go's. A name that isn't UTF-8 isn't among them: a Rust `String` can't hold one.

## Shipping

A library: the `release-module` topic in
[pipeline-templates](https://forgejo.romaine.life/romaine-life/pipeline-templates)' `fleet.json`
tags each merge that changes the code, and every fleet repository whose `go.mod` requires it
gets a take-up. Forgejo pushes it to its public GitHub copy, which `proxy.golang.org` serves to
builds outside CI.
