# sessionnote

Tells session-index which files a writer just wrote to its shares
([AHT-107](https://openproject.home.romaine.life/wp/AHT-107)). session-index reads the shares over the
network, where it can't see other machines' writes, so each writer sends a note naming the files,
and session-index reads them from the place it stored. A note waits in an outbox until session-index
accepts it; the writer's next write sends it again, and session-index's own start reads everything
it missed, so nothing runs on a timer. Its calls go through
[netclient](https://forgejo.romaine.life/romaine-life/netclient).

It was at-home-tools' `sessionnote` package until shared packages got repositories of their own
([AGT-85](https://openproject.home.romaine.life/wp/AGT-85),
[AHT-258](https://openproject.home.romaine.life/wp/AHT-258)).

## Using it

```text
require forgejo.romaine.life/romaine-life/sessionnote v0.1.0
```

```go
import "forgejo.romaine.life/romaine-life/sessionnote"
```

## Testing

`go test ./...`, against `httptest` servers.

## Shipping

A library: the `release-module` topic in
[pipeline-templates](https://forgejo.romaine.life/romaine-life/pipeline-templates)' `fleet.json`
tags each merge that changes the code, and every fleet repository whose `go.mod` requires it
gets a take-up. Forgejo pushes it to its public GitHub copy, which `proxy.golang.org` serves to
builds outside CI.
