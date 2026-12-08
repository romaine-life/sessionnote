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
[AHT-258](https://openproject.home.romaine.life/wp/AHT-258)).

## Using it

**C** (`include/sessionnote.h`, a component of the ix world, ORD-129, ORD-204; it replaced the
Rust crate, which is in this repository's history up to `bf539e5`). A world component builds it in
through Ammon (`--with ix/sessionnote=<checkout>`, beside ix/base, ix/decl, ix/netclient and
ix/platform):

```c
#include "sessionnote.h"

struct sessionnote_outbox notes;
sessionnote_outbox_init(&notes, dir, token, token_ctx); // token appends a session-index token
struct platform_thread *sender;
platform_thread_start(send_notes, &notes, 0, "sessionnote", &sender, &err); // calls sessionnote_run
struct sessionnote_note n = {0};                          // decl's list(string) fields
...
if (sessionnote_later(&notes, &n, &err) != status_ok) { ... }
sessionnote_stop(&notes);
platform_thread_join(sender);
sessionnote_outbox_drop(&notes);
```

| Rust | C |
| --- | --- |
| `Outbox::new(dir, token)` | `sessionnote_outbox_init(o, dir, token, ctx)`; `token` appends to a `struct buf` |
| `dir`, `token`, `url`, `http` | `o->dir`, `o->token`, `o->url`, `o->http` (a `struct netclient_client *`) |
| `later(&n)`, `send(&n)`, `flush()` | `sessionnote_later`, `sessionnote_send`, `sessionnote_flush` |
| `run()` until `stop()` | `sessionnote_run` until `sessionnote_stop` |
| `problem()` | `sessionnote_problem(o, &err)`, true when the last send failed |
| `Note { transcripts, logs }` | `struct sessionnote_note` (a decl record) |

A note file is read and a note written as [decl](https://forgejo.romaine.life/ix/decl) reads and
writes a record, the house way, no longer as Go's `encoding/json` does: keys match by case, a
`null` list is an error, and the error words are decl's. The differences from the Rust are listed
on [ORD-204](https://openproject.home.romaine.life/wp/ORD-204).

**Go** (`forgejo.romaine.life/ix/sessionnote`): the Go module stays until its last Go importer
has converted ([ATT-52](https://openproject.home.romaine.life/wp/ATT-52)).

```text
require forgejo.romaine.life/ix/sessionnote v0.1.0
```

```go
import "forgejo.romaine.life/ix/sessionnote"
```

## Testing

The C's tests run in the Ammon build, against a local test server; `go test ./...` runs the Go's.

## Shipping

A library: the `release-module` topic in
[pipeline-templates](https://forgejo.romaine.life/romaine-life/pipeline-templates)' `fleet.json`
tags each merge that changes the code, and every fleet repository whose `go.mod` requires it
gets a take-up. Forgejo pushes it to its public GitHub copy, which `proxy.golang.org` serves to
builds outside CI.
