# sessionnote

> A library of [ordos](https://forgejo.romaine.life/ix/ix): ordos is its first consumer,
> and what ordos needs decides a change here. Repositories outside ordos use it too, from
> `forgejo.romaine.life/ix/sessionnote`; what they need comes second.

Tells session-index which files a writer just wrote to its shares
([AHT-107](https://openproject.home.romaine.life/wp/AHT-107)). session-index reads the shares over the
network, where it can't see other machines' writes, so each writer sends a note naming the files,
and session-index reads them from the place it stored. A note waits in an outbox until session-index
accepts it; the writer's next write sends it again, and session-index's own start reads everything
it missed, so nothing runs on a timer. Its calls go through
[netclient](https://forgejo.romaine.life/ix/netclient).

It was at-home-tools' `sessionnote` package until shared packages got repositories of their own
([AGT-85](https://openproject.home.romaine.life/wp/AGT-85),
[AHT-258](https://openproject.home.romaine.life/wp/AHT-258)), then a Go module with this Rust crate
beside it until log-ship and claude-transcripts, its last Go users, became Rust
([LOGSHIP-2](https://openproject.home.romaine.life/wp/LOGSHIP-2),
[ORD-118](https://openproject.home.romaine.life/wp/ORD-118)). Its Go releases (up to v0.1.9) keep
their tags.

## Using it

By git tag:

```toml
sessionnote = { git = "https://forgejo.romaine.life/ix/sessionnote", tag = "<the latest release tag>" }
```

```rust
let notes = Arc::new(sessionnote::Outbox::new(dir, Box::new(|| token("session-index"))));
std::thread::spawn({ let n = notes.clone(); move || n.run() }); // sends what later keeps
notes.later(&sessionnote::Note { logs: vec![day.into()], ..Default::default() })?;
```

- `Outbox::new(dir, token)`, `token` a `Fn() -> Result<String, _>`; its `dir`, `token`, `url` and
  `http` (a `netclient::Client`).
- `later(&n)`, `send(&n)`, `flush()`; `run()` until `stop()`; `problem()`, an `Option<Error>`.
- `Note { transcripts, logs }`.

A note file is read as Go's `encoding/json` read it (keys in any case, a `null` emptying a
list, Go's error wording) and a note is sent as the Go module wrote it, byte for byte. Measured against
the Go on 229 scripted outboxes (378 calls; notes with escapes and non-ASCII names; well-formed,
malformed and odd note files; every answer from session-index): the 214 requests session-index
received, the errors returned and the files left are identical, but for an outbox URL that
doesn't parse, where Go fails making the request and Rust fails sending it, in other words.

## Testing

`cargo test`, against local test servers.

A note name that isn't UTF-8 can't be read: a Rust `String` can't hold one.

## Shipping

A library: the `release-module` topic in
[pipeline-templates](https://forgejo.romaine.life/romaine-life/pipeline-templates)' `fleet.json`
tags each merge that changes the code, and programs outside the world take it by that git tag.
