// Tells session-index which files a writer just wrote to its shares (AHT-107, SESSIDX-6).
// session-index reads the shares over the network, where it can't see other machines' writes, so
// each writer sends a note naming the files, and session-index reads them from the place it
// stored. A note waits in an outbox until session-index accepts it; the writer's next write sends
// it again, and session-index's own start reads everything it missed, so nothing runs on a timer.
#ifndef SESSIONNOTE_H
#define SESSIONNOTE_H

#include "base.h"
#include "decl.h"
#include "house.h"
#include "netclient.h"
#include "platform/thread.h"
#include "retry.h"

// session-index's note endpoint.
#define SESSIONNOTE_URL "https://session-index.home.romaine.life/changed"

// Names files that grew, each relative to its share's root with forward slashes: transcripts and
// launches under claude-transcripts, days of logs under app-logs. An empty list isn't written.
#define SESSIONNOTE_NOTE(X)                                                                                            \
    X(list(string), transcripts, "transcripts", .flags = DECL_DEFAULT | DECL_OMIT_EMPTY)                               \
    X(list(string), logs, "logs", .flags = DECL_DEFAULT | DECL_OMIT_EMPTY)
DECL_RECORD(sessionnote_note, SESSIONNOTE_NOTE);

// A session-index token for this machine, appended to token.
typedef enum status sessionnote_token_fn(void *ctx, struct buf *token, struct error *err);

// Holds notes session-index hasn't accepted, one record each on the house's log (ix/house's
// records, the type sessionnote.note), so writers running at once never write the same one, and
// every PC holds them. Set it up with sessionnote_outbox_init; url, http and house may be changed
// before it is used (http is netclient_shared() at first, and isn't freed by the outbox; house is
// nullptr at first: this PC's member, house_pc_host, found at first use and waited for once, up
// to 30 s while ix starts). dir is the folder the notes were kept in as files before: the notes
// left there are made records at first use, and the folder removed (once, for Nelson's own).
//
// A note is never dropped: when the house can't take it now (too few PCs up, or no house yet), it
// is held in sessionnote's own save (ix/save, the app sessionnote, one a process), and run puts it
// on the records once the house takes changes again, trying with ix/retry's pace, again at each
// note kept after that. save_at is a test's own save file (empty: the app's).
struct sessionnote_outbox {
    struct buf dir;
    struct house_host *house;
    struct buf save_at;
    sessionnote_token_fn *token;
    void *token_ctx;
    struct buf url;
    struct netclient_client *http;

    struct platform_mutex house_lock;
    bool house_ready, house_waited, house_pc;
    struct buf carried; // the old folder's unreadable notes, said by the next flush
    bool held_joined;   // it shares the process's save of held notes
    struct retry_stop *stop;

    struct platform_mutex flushing;
    struct platform_mutex wake;
    struct platform_cond woken;
    bool pending, stopped;
    struct platform_mutex last_lock;
    bool failed;
    struct error last;
};

// An outbox sending to session-index, carrying over what dir still holds.
void sessionnote_outbox_init(struct sessionnote_outbox *o, str dir, sessionnote_token_fn *token, void *token_ctx);
void sessionnote_outbox_drop(struct sessionnote_outbox *o);

// Keeps n for sessionnote_run to send, so a writer streaming lines never waits on session-index.
STATUS enum status sessionnote_later(struct sessionnote_outbox *o, const struct sessionnote_note *n,
                                     struct error *err);
// Sends what later kept, each time it keeps something, until sessionnote_stop is called; a send
// already under way finishes first. Run it on a thread of its own.
void sessionnote_run(struct sessionnote_outbox *o);
void sessionnote_stop(struct sessionnote_outbox *o);
// Whether run's last send failed, and what kept it from session-index, into out.
bool sessionnote_problem(struct sessionnote_outbox *o, struct error *out);

// Keeps n and sends it with any notes still waiting.
STATUS enum status sessionnote_send(struct sessionnote_outbox *o, const struct sessionnote_note *n,
                                    struct error *err);
// Sends every waiting note as one, and removes them once session-index accepts it. A note
// session-index refuses as malformed is removed too, with an error: sending it again can't help,
// and keeping it would hold back every note after it. Several failures are one error, a line each
// (Go's errors.Join).
STATUS enum status sessionnote_flush(struct sessionnote_outbox *o, struct error *err);

#endif
