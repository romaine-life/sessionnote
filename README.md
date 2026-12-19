# sessionnote

> A library of [ordos](https://forgejo.romaine.life/ix/ix): ordos is its first consumer,
> and what ordos needs decides a change here.

Tells session-index which files a writer just wrote to its shares
([AHT-107](https://openproject.home.romaine.life/wp/AHT-107)). session-index reads the shares over the
network, where it can't see other machines' writes, so each writer sends a note naming the files,
and session-index reads them from the place it stored. A note waits in the outbox until session-index
accepts it; the writer's next write sends it again, and session-index's own start reads everything
it missed, so nothing runs on a timer. Its calls go through
[netclient](https://forgejo.romaine.life/ix/netclient).

It was at-home-tools' `sessionnote` package until shared packages got repositories of their own
([AGT-85](https://openproject.home.romaine.life/wp/AGT-85),
[AHT-258](https://openproject.home.romaine.life/wp/AHT-258)).

## Using it

**C** (`include/sessionnote.h`, a component of the ix world, ORD-129, ORD-204; it replaced the
Rust crate, which is in this repository's history up to `bf539e5`, and the Go module, up to
`7e99068`). Its callers run inside ix (homesvc's role, nas's `ship`):

```c
#include "sessionnote.h"

struct sessionnote_outbox notes;
sessionnote_outbox_init(&notes, old_dir, token, token_ctx); // token appends a session-index token
struct platform_thread *sender;
platform_thread_start(send_notes, &notes, 0, "sessionnote", &sender, &err); // calls sessionnote_run
struct sessionnote_note n = {0};                          // decl's list(string) fields
...
if (sessionnote_later(&notes, &n, &err) != status_ok) { ... }
sessionnote_stop(&notes);
platform_thread_join(sender);
sessionnote_outbox_drop(&notes);
```

**The outbox is records** (ix/language's records over ix/house, the contract for growing data): each
note not sent yet is a `sessionnote.note` record (`gen/records/records.proto`), keyed by the time
and 8 random bytes. They are on this PC's member of the house (`house_pc_host`), found at first use
and waited for once, up to 30 s while ix starts; a test gives its own in `o->house`.
- Every PC holds them, so whichever PC flushes next sends every PC's notes, merged into one post.
  Two flushing at once may send the same names twice; session-index reads them again, which is
  harmless.
- **A note is never dropped.** When the house can't take a change now (`house_pc_reaches`: too few
  PCs up, or no house yet), the note is held in sessionnote's own save (ix/save, the app
  `sessionnote`, `gen/save/save.proto`; one a process, shared by its outboxes) under the key its
  record will have, and `later` returns at once. `run` puts what is held on the records once the
  house takes changes again, first at its start (an earlier run's too), then from each note kept:
  `retry_run` at retry's pace for up to 30 minutes, ended at once by `sessionnote_stop`. The house
  has no tell for "changes can be made again", so there is nothing for `retry_ready_wait` to wait on.
- **Carried over once:** the folder given to `sessionnote_outbox_init` is where notes were kept as
  `.json` files before. At first use each is put as a record under its old name and removed, a
  half-written `.tmp` is removed, an unreadable one is removed and said by the next flush, and the
  folder goes once it is empty.

A note is read and written as [decl](https://forgejo.romaine.life/ix/decl) reads and writes a
record: keys match by case, a `null` list is an error, and the error words are decl's. The
differences from the Rust are listed on [ORD-204](https://openproject.home.romaine.life/wp/ORD-204).

## Testing

`test/sessionnote_test.c` runs the outbox on a house of its own, against a stand-in session-index on
a local port (`test/server.h`): notes kept until taken, merged and removed, a malformed one dropped,
the old folder carried over, the sender thread, and a note the house can't take held in the save
across the outbox's end, then landed and sent.
