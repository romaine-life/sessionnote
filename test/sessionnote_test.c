// The outbox on a house of its own (a member on a folder of the test's, as ix/language's
// records_test makes one), sending to a stand-in session-index on a local port (server.h): notes
// kept as records, merged into one post and removed once it is taken, kept when it isn't, and the
// old outbox folder's note files carried over once.
#include "sessionnote.h"

#include <test_harness.h>
#include <stdio.h>

#include "house.h"
#include "platform/core.h"
#include "platform/file.h"
#include "save.h"
#include "save/save.h"
#include "server.h"

// ---- A stand-in session-index: it answers with status and keeps the bodies it accepted

struct index {
    struct platform_mutex lock;
    uint16_t status;
    struct platform_buf_list bodies;
};

static void index_answer(void *ctx, size_t hit, const struct seen *req, struct conn *c) {
    (void)hit;
    struct index *x = ctx;
    platform_mutex_lock(&x->lock);
    if (x->status == 204) {
        platform_buf_list_push(&x->bodies, buf_str(&req->body));
    }
    char status[32];
    (void)snprintf(status, sizeof status, "%u X", (unsigned)x->status);
    platform_mutex_unlock(&x->lock);
    server_answer(c, status, STR("bad"));
}

STATUS static enum status token(void *ctx, struct buf *out, struct error *err) {
    (void)ctx;
    (void)err;
    buf_put(out, STR("tok"));
    return status_ok;
}

struct fixture {
    struct index x;
    struct server *srv;
    struct netclient_client *http;
    struct buf home, house, dir, url;
    struct house_host *host;
    struct sessionnote_outbox o;
};

static void fixture_start(struct fixture *f, const char *name) {
    f->x = (struct index){.status = 204};
    platform_mutex_init(&f->x.lock);
    platform_buf_list_init(&f->x.bodies, alloc_heap());
    f->srv = server_start(index_answer, &f->x);
    struct buf temp;
    buf_init(&temp, alloc_heap());
    platform_temp_dir(&temp);
    char leaf[96];
    (void)snprintf(leaf, sizeof leaf, "ix-sessionnote-%u-%s", platform_process_id(), name);
    buf_init(&f->home, alloc_heap());
    platform_path_join(&f->home, buf_str(&temp), str_from(leaf));
    buf_drop(&temp);
    struct error err;
    (void)platform_dir_remove_all(buf_str(&f->home), &err);
    buf_init(&f->house, alloc_heap());
    buf_init(&f->dir, alloc_heap());
    platform_path_join(&f->house, buf_str(&f->home), STR("house"));
    platform_path_join(&f->dir, buf_str(&f->home), STR("session-index-notes"));
    struct house_host_options opt = {.dir = buf_str(&f->house)};
    static const uint32_t ids[] = {0};
    house_raft_options_default(&opt.raft, 0, ids, 1);
    opt.raft.heartbeat = 10;
    opt.raft.election_min = 20;
    opt.raft.election_max = 40;
    if (house_host_start(alloc_heap(), &opt, &f->host, &err) != status_ok) {
        fault("sessionnote_test: the house didn't start: %s", error_text(&err).ptr);
    }
    buf_init(&f->url, alloc_heap());
    buf_format(&f->url, "http://%s/changed", f->srv->addr);
}

// The outbox, once the test has put what the old folder holds.
static void fixture_open(struct fixture *f) {
    sessionnote_outbox_init(&f->o, buf_str(&f->dir), token, nullptr);
    f->http = netclient_client_new(&(struct netclient_options){.no_retry = true});
    f->o.http = f->http;
    f->o.house = f->host;
    buf_clear(&f->o.url);
    buf_put(&f->o.url, buf_str(&f->url));
    platform_path_join(&f->o.save_at, buf_str(&f->home), STR("sessionnote.save"));
}

static void fixture_stop(struct fixture *f) {
    sessionnote_outbox_drop(&f->o);
    netclient_client_free(f->http);
    house_host_stop(f->host);
    server_stop(f->srv);
    struct error err;
    (void)platform_dir_remove_all(buf_str(&f->home), &err);
    platform_buf_list_drop(&f->x.bodies);
    platform_mutex_finish(&f->x.lock);
    buf_drop(&f->url);
    buf_drop(&f->dir);
    buf_drop(&f->house);
    buf_drop(&f->home);
}

static struct sessionnote_note note(const char *transcript, const char *log) {
    struct sessionnote_note n = {0};
    if (transcript != nullptr) {
        struct buf *b = DECL_PUSH(n.transcripts, alloc_heap());
        buf_init(b, alloc_heap());
        buf_put(b, str_from(transcript));
    }
    if (log != nullptr) {
        struct buf *b = DECL_PUSH(n.logs, alloc_heap());
        buf_init(b, alloc_heap());
        buf_put(b, str_from(log));
    }
    return n;
}

static void set_status(struct fixture *f, uint16_t status) {
    platform_mutex_lock(&f->x.lock);
    f->x.status = status;
    platform_mutex_unlock(&f->x.lock);
}

// A note session-index didn't take goes with the next one, once, the same file named once, and
// the records are gone once it is taken; a note refused as malformed goes too.
TEST(notes_wait_as_records_until_taken) {
    struct fixture f;
    fixture_start(&f, "wait");
    fixture_open(&f);
    struct error err;
    set_status(&f, 502);
    struct sessionnote_note n = note(nullptr, "nelsonpc/tmux/2026-11-09.log");
    EXPECT_EQ(sessionnote_send(&f.o, &n, &err), status_failed);
    EXPECT_STR_EQ(error_text(&err), STR("session-index refused a note: 502 bad"));
    set_status(&f, 204);
    struct sessionnote_note m = note("nelsonpc/projects/p/a.jsonl", "nelsonpc/tmux/2026-11-09.log");
    EXPECT_EQ(sessionnote_later(&f.o, &m, &err), status_ok);
    EXPECT_EQ(sessionnote_send(&f.o, &n, &err), status_ok);
    CHECK_EQ(f.x.bodies.len, 1U);
    EXPECT_STR_EQ(buf_str(&f.x.bodies.items[0]),
                  STR("{\"transcripts\":[\"nelsonpc/projects/p/a.jsonl\"],\"logs\":[\"nelsonpc/tmux/2026-11-09.log\"]}"));
    struct seen req;
    server_seen(f.srv, 1, &req);
    EXPECT_STR_EQ(buf_str(&req.authorization), STR("Bearer tok"));
    EXPECT_STR_EQ(buf_str(&req.method), STR("POST"));
    seen_drop(&req);
    // Nothing waits now: a flush sends nothing.
    EXPECT_EQ(sessionnote_flush(&f.o, &err), status_ok);
    EXPECT_EQ(f.x.bodies.len, 1U);
    set_status(&f, 400);
    EXPECT_EQ(sessionnote_send(&f.o, &n, &err), status_failed);
    set_status(&f, 204);
    EXPECT_EQ(sessionnote_flush(&f.o, &err), status_ok);
    EXPECT_EQ(f.x.bodies.len, 1U);
    decl_drop(&sessionnote_note_decl, &n);
    decl_drop(&sessionnote_note_decl, &m);
    fixture_stop(&f);
}

// The old outbox's files become records at first use and the folder goes: a half-written .tmp is
// dropped, an unreadable note is said once.
TEST(the_old_folder_is_carried_over_once) {
    struct fixture f;
    fixture_start(&f, "carry");
    struct error err;
    CHECK(platform_dir_create_all(buf_str(&f.dir), &err) == status_ok);
    const struct {
        const char *name, *text;
    } files[] = {
        {"1700000000000000000-00aa00aa00aa00aa.json", "{\"logs\":[\"upstairspc/nas/2026-12-18.log\"]}"},
        {"1700000000000000001-00bb00bb00bb00bb.json", "{\"transcripts\":[\"upstairspc/projects/q/b.jsonl\"]}"},
        {"1700000000000000002-00cc00cc00cc00cc.json", "{\"logs\":null}"},
        {"1700000000000000003-00dd00dd00dd00dd.tmp", "{\"lo"},
    };
    for (size_t i = 0; i < sizeof files / sizeof files[0]; i++) {
        struct buf path;
        buf_init(&path, alloc_heap());
        platform_path_join(&path, buf_str(&f.dir), str_from(files[i].name));
        CHECK(platform_file_write(buf_str(&path), str_from(files[i].text), &err) == status_ok);
        buf_drop(&path);
    }
    fixture_open(&f);
    EXPECT_EQ(sessionnote_flush(&f.o, &err), status_failed);
    EXPECT(str_starts_with(error_text(&err),
                           STR("an unreadable session-index note 1700000000000000002-00cc00cc00cc00cc.json: ")));
    CHECK_EQ(f.x.bodies.len, 1U);
    EXPECT_STR_EQ(buf_str(&f.x.bodies.items[0]),
                  STR("{\"transcripts\":[\"upstairspc/projects/q/b.jsonl\"],\"logs\":[\"upstairspc/nas/2026-12-18.log\"]}"));
    EXPECT(!platform_file_exists(buf_str(&f.dir)));
    EXPECT_EQ(sessionnote_flush(&f.o, &err), status_ok);
    EXPECT_EQ(f.x.bodies.len, 1U);
    fixture_stop(&f);
}

static void run(void *o) {
    sessionnote_run(o);
}

// The sender thread sends what later keeps, and stops when told.
TEST(run_sends_what_later_keeps) {
    struct fixture f;
    fixture_start(&f, "run");
    fixture_open(&f);
    struct platform_thread *t = nullptr;
    struct error err;
    CHECK(platform_thread_start(run, &f.o, 0, "sessionnote", &t, &err) == status_ok);
    struct sessionnote_note n = note(nullptr, "nelsonpc/feed/2026-12-19.log");
    EXPECT_EQ(sessionnote_later(&f.o, &n, &err), status_ok);
    uint64_t until = platform_timer_ms() + 10000;
    size_t got = 0;
    while (got == 0 && platform_timer_ms() < until) {
        platform_mutex_lock(&f.x.lock);
        got = f.x.bodies.len;
        platform_mutex_unlock(&f.x.lock);
        platform_retry_pause_ms(5);
    }
    sessionnote_stop(&f.o);
    platform_thread_join(t);
    EXPECT_EQ(got, 1U);
    EXPECT(!sessionnote_problem(&f.o, &err));
    decl_drop(&sessionnote_note_decl, &n);
    fixture_stop(&f);
}

// What the process's save holds: how many notes, and the first one's first log.
static size_t held_count(struct fixture *f, struct buf *first_log) {
    struct save_file s;
    bool elsewhere = false;
    struct error err;
    struct buf path;
    buf_init(&path, alloc_heap());
    platform_path_join(&path, buf_str(&f->home), STR("sessionnote.save"));
    if (save_open_at(buf_str(&path), sessionnote_saved_save_declaration, &s, &elsewhere, &err) != status_ok) {
        fault("sessionnote_test: the save didn't open: %s", error_text(&err).ptr);
    }
    buf_drop(&path);
    struct sessionnote_saved_save saved = {0};
    enum save_got got;
    if (save_read(&s, alloc_heap(), &sessionnote_saved_save_desc, &saved, &got, &err) != status_ok) {
        fault("sessionnote_test: the save didn't read: %s", error_text(&err).ptr);
    }
    size_t n = saved.held.len;
    if (n > 0 && saved.held.items[0].logs.len > 0) {
        buf_put(first_log, saved.held.items[0].logs.items[0]);
    }
    lang_clear(alloc_heap(), &sessionnote_saved_save_desc, &saved);
    save_close(&s);
    return n;
}

// A note the house can't take is never dropped: it is held in the save (here no PC's house is up,
// as when too few PCs are), kept there across the outbox's end, and put on the records and sent once
// a house takes it.
TEST(a_note_the_house_cant_take_is_held_then_lands) {
    struct fixture f;
    fixture_start(&f, "held");
    fixture_open(&f);
    f.o.house = nullptr;
    f.o.house_waited = true; // a test has no ix: house_pc_host says at once that it isn't up
    struct error err;
    struct sessionnote_note n = note(nullptr, "nelsonpc/feed/2026-12-19.log");
    EXPECT_EQ(sessionnote_later(&f.o, &n, &err), status_ok);
    EXPECT_EQ(f.x.bodies.len, 0U);
    sessionnote_outbox_drop(&f.o);
    netclient_client_free(f.http);
    struct buf log;
    buf_init(&log, alloc_heap());
    CHECK_EQ(held_count(&f, &log), 1U);
    EXPECT_STR_EQ(buf_str(&log), STR("nelsonpc/feed/2026-12-19.log"));
    // The next start, with a house: run lands it and sends it.
    fixture_open(&f);
    struct platform_thread *t = nullptr;
    CHECK(platform_thread_start(run, &f.o, 0, "sessionnote", &t, &err) == status_ok);
    struct sessionnote_note m = note(nullptr, "nelsonpc/feed/2026-12-20.log");
    EXPECT_EQ(sessionnote_later(&f.o, &m, &err), status_ok);
    uint64_t until = platform_timer_ms() + 10000;
    size_t got = 0;
    while (got == 0 && platform_timer_ms() < until) {
        platform_mutex_lock(&f.x.lock);
        got = f.x.bodies.len;
        platform_mutex_unlock(&f.x.lock);
        platform_retry_pause_ms(5);
    }
    sessionnote_stop(&f.o);
    platform_thread_join(t);
    CHECK_EQ(got, 1U);
    EXPECT_STR_EQ(buf_str(&f.x.bodies.items[0]),
                  STR("{\"logs\":[\"nelsonpc/feed/2026-12-19.log\",\"nelsonpc/feed/2026-12-20.log\"]}"));
    sessionnote_outbox_drop(&f.o);
    netclient_client_free(f.http);
    buf_clear(&log);
    EXPECT_EQ(held_count(&f, &log), 0U);
    sessionnote_outbox_init(&f.o, STR(""), token, nullptr); // for fixture_stop
    f.http = netclient_client_new(&(struct netclient_options){.no_retry = true});
    buf_drop(&log);
    decl_drop(&sessionnote_note_decl, &n);
    decl_drop(&sessionnote_note_decl, &m);
    fixture_stop(&f);
}
