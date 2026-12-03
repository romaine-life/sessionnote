# sessionnote: the Go and Rust comparison (ATT-84)

The harness that compared the Rust crate with the Go package before
[sessionnote pull request 2](https://forgejo.romaine.life/romaine-life/sessionnote/pulls/2).
It lives on this branch only and isn't merged. Paths in it name the machine it ran on (nelsonpc).

- `gen.py` writes `scenarios.json`: 229 outboxes, each with seeded note files, a series of
  `send`, `later` and `flush` calls, and session-index's answer (status and body).
- `recorder/` is a Go HTTP server. It answers `/s/<status>/<hex body>/<id>/changed` with that
  status and body, and prints each request it gets as one JSON line.
- `goh/` is the Go side, built on the Go package through a `replace` to the checkout.
  `rsh/` is the Rust side, with a path dependency on the crate's worktree. Each runs every
  scenario in its own folder and prints the errors returned and the files left.
- `run.sh <name> <harness>` runs one side against its own recorder. `cmp.py` compares the two
  sides' results and the requests the recorder received.

Result: 378 calls and 214 requests were identical, except for an outbox URL that doesn't parse
(`::bad`), which the two word differently.
