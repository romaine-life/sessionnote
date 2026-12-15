// The Rust's tests (rust/src/tests.rs, Go's carried over) against a stand-in session-index on a
// local port (server.h), and the note files read and written as decl reads and writes them.
#include "sessionnote.h"

#include <test_harness.h>
#include <stdio.h>
#include <string.h>

#include "platform/core.h"
#include "platform/file.h"
#include "platform/text.h"
#include "server.h"

// ---- A stand-in session-index: it answers with status and keeps the bodies it accepted

struct index {
    struct platform_mutex lock;
    uint16_t status;
    struct platform_buf_list bodies;
    size_t requests;
};

static void index_answer(void *ctx, size_t hit, const struct seen *req, struct conn *c) {
    (void)hit;
    struct index *x = ctx;
    platform_mutex_lock(&x->lock);
    x->requests++;
    if (x->status == 204) {
        platform_buf_list_push(&x->bodies, buf_str(&req->body));
    }
    char status[32];
    (void)snprintf(status, sizeof status, "%u X", (unsigned)x->status);
    platform_mutex_unlock(&x->lock);
    server_answer(c, status, STR(""));
}

static void index_set(struct index *x, uint16_t status) {
    platform_mutex_lock(&x->lock);
    x->status = status;
    platform_mutex_unlock(&x->lock);
}

static size_t index_requests(struct index *x) {
    platform_mutex_lock(&x->lock);
    size_t n = x->requests;
    platform_mutex_unlock(&x->lock);
    return n;
}

static size_t index_accepted(struct index *x) {
    platform_mutex_lock(&x->lock);
    size_t n = x->bodies.len;
    platform_mutex_unlock(&x->lock);
    return n;
}

STATUS static enum status token(void *ctx, struct buf *out, struct error *err) {
    (void)ctx;
    (void)err;
    buf_put(out, STR("tok"));
    return status_ok;
}

// The Rust's new_index: an index answering 204, and an outbox in a folder of the test's own that
// sends to it with no retries, since the tests read a failure's own handling.
struct fixture {
    struct index x;
    struct server *srv;
    struct netclient_client *http;
    struct buf dir, url;
    struct sessionnote_outbox o;
};

static void fixture_start(struct fixture *f, const char *name) {
    f->x = (struct index){.status = 204};
    platform_mutex_init(&f->x.lock);
    platform_buf_list_init(&f->x.bodies, alloc_heap());
    f->srv = server_start(index_answer, &f->x);
    buf_init(&f->dir, alloc_heap());
    buf_init(&f->url, alloc_heap());
    struct buf temp;
    buf_init(&temp, alloc_heap());
    platform_temp_dir(&temp);
    char leaf[96];
    (void)snprintf(leaf, sizeof leaf, "ix-sessionnote-%u-%s", platform_process_id(), name);
    platform_path_join(&f->dir, buf_str(&temp), str_from(leaf));
    buf_drop(&temp);
    buf_format(&f->url, "http://%s/changed", f->srv->addr);
    sessionnote_outbox_init(&f->o, buf_str(&f->dir), token, nullptr);
    f->http = netclient_client_new(&(struct netclient_options){.no_retry = true});
    f->o.http = f->http;
    buf_clear(&f->o.url);
    buf_put(&f->o.url, buf_str(&f->url));
}

// The notes waiting in the outbox.
static size_t waiting_count(struct fixture *f) {
    struct platform_buf_list names;
    platform_buf_list_init(&names, alloc_heap());
    struct error err;
    size_t n = 0;
    if (platform_dir_list(buf_str(&f->dir), &names, &err) == status_ok) {
        for (size_t i = 0; i < names.len; i++) {
            str name = buf_str(&names.items[i]);
            n += name.len >= 5 && str_eq(str_slice(name, name.len - 5, 5), STR(".json"));
        }
    }
    platform_buf_list_drop(&names);
    return n;
}

static void fixture_stop(struct fixture *f) {
    struct platform_buf_list names;
    platform_buf_list_init(&names, alloc_heap());
    struct error err;
    if (platform_dir_list(buf_str(&f->dir), &names, &err) == status_ok) {
        for (size_t i = 0; i < names.len; i++) {
            struct buf path;
            buf_init(&path, alloc_heap());
            platform_path_join(&path, buf_str(&f->dir), buf_str(&names.items[i]));
            (void)platform_file_remove(buf_str(&path), &err);
            buf_drop(&path);
        }
    }
    platform_buf_list_drop(&names);
    (void)platform_dir_remove(buf_str(&f->dir), &err);
    sessionnote_outbox_drop(&f->o);
    netclient_client_free(f->http);
    server_stop(f->srv);
    platform_buf_list_drop(&f->x.bodies);
    platform_mutex_finish(&f->x.lock);
    buf_drop(&f->dir);
    buf_drop(&f->url);
}

// A note of the names given, n_t transcripts then the logs.
static struct sessionnote_note note(const char *const *transcripts, size_t n_t, const char *const *logs, size_t n_l) {
    struct sessionnote_note n = {0};
    for (size_t i = 0; i < n_t; i++) {
        struct buf *b = DECL_PUSH(n.transcripts, alloc_heap());
        buf_init(b, alloc_heap());
        buf_put(b, str_from(transcripts[i]));
    }
    for (size_t i = 0; i < n_l; i++) {
        struct buf *b = DECL_PUSH(n.logs, alloc_heap());
        buf_init(b, alloc_heap());
        buf_put(b, str_from(logs[i]));
    }
    return n;
}

static void note_drop(struct sessionnote_note *n) {
    decl_drop(&sessionnote_note_decl, n);
}

// ---- Sending

TEST(a_note_is_sent_signed_in_and_forgotten) {
    struct fixture f;
    fixture_start(&f, "sent");
    static const char *const logs[] = {"nelsonpc/tmux/2026-11-09.log"};
    struct sessionnote_note n = note(nullptr, 0, logs, 1);
    struct error err;
    EXPECT_EQ(sessionnote_send(&f.o, &n, &err), status_ok);
    CHECK_EQ(index_accepted(&f.x), 1U);
    EXPECT_STR_EQ(buf_str(&f.x.bodies.items[0]), STR("{\"logs\":[\"nelsonpc/tmux/2026-11-09.log\"]}"));
    struct seen req;
    server_seen(f.srv, 0, &req);
    EXPECT_STR_EQ(buf_str(&req.authorization), STR("Bearer tok"));
    seen_drop(&req);
    EXPECT_EQ(waiting_count(&f), 0U);
    note_drop(&n);
    fixture_stop(&f);
}

// A note session-index didn't take goes with the next one, once, and the same file named twice is
// named once.
TEST(a_note_waits_for_the_next_write) {
    struct fixture f;
    fixture_start(&f, "waits");
    index_set(&f.x, 502);
    static const char *const first[] = {"nelsonpc/tmux/2026-11-09.log"};
    struct sessionnote_note n = note(nullptr, 0, first, 1);
    struct error err;
    EXPECT_EQ(sessionnote_send(&f.o, &n, &err), status_failed);
    EXPECT_STR_EQ(error_text(&err), STR("session-index refused a note: 502 ")); // Go's format leaves the space too
    EXPECT_EQ(waiting_count(&f), 1U);
    index_set(&f.x, 204);
    static const char *const logs[] = {"nelsonpc/tmux/2026-11-09.log", "nelsonpc/shows/2026-11-09.log"};
    static const char *const transcripts[] = {"nelsonpc/projects/p/a.jsonl"};
    struct sessionnote_note m = note(transcripts, 1, logs, 2);
    EXPECT_EQ(sessionnote_send(&f.o, &m, &err), status_ok);
    CHECK_EQ(index_accepted(&f.x), 1U);
    EXPECT_STR_EQ(buf_str(&f.x.bodies.items[0]),
                  STR("{\"transcripts\":[\"nelsonpc/projects/p/a.jsonl\"],\"logs\":[\"nelsonpc/shows/2026-11-09.log\","
                      "\"nelsonpc/tmux/2026-11-09.log\"]}"));
    EXPECT_EQ(waiting_count(&f), 0U);
    note_drop(&n);
    note_drop(&m);
    fixture_stop(&f);
}

TEST(a_malformed_note_is_dropped_loudly) {
    struct fixture f;
    fixture_start(&f, "malformed");
    index_set(&f.x, 400);
    static const char *const logs[] = {"wrong"};
    struct sessionnote_note n = note(nullptr, 0, logs, 1);
    struct error err;
    EXPECT_EQ(sessionnote_send(&f.o, &n, &err), status_failed); // a malformed note reported success
    EXPECT_STR_EQ(error_text(&err), STR("session-index refused a note: 400 "));
    EXPECT_EQ(waiting_count(&f), 0U); // a malformed note was kept
    note_drop(&n);
    fixture_stop(&f);
}

TEST(nothing_waiting_sends_nothing) {
    struct fixture f;
    fixture_start(&f, "nothing");
    struct sessionnote_note n = {0};
    struct error err;
    EXPECT_EQ(sessionnote_send(&f.o, &n, &err), status_ok);
    EXPECT_EQ(index_requests(&f.x), 0U);
    fixture_stop(&f);
}

STATUS static enum status no_token(void *ctx, struct buf *out, struct error *err) {
    (void)ctx;
    (void)out;
    error_set(err, "OpenBao is down");
    return status_failed;
}

TEST(a_missing_token_keeps_the_note) {
    struct fixture f;
    fixture_start(&f, "token");
    f.o.token = no_token;
    static const char *const logs[] = {"a.log"};
    struct sessionnote_note n = note(nullptr, 0, logs, 1);
    struct error err;
    EXPECT_EQ(sessionnote_send(&f.o, &n, &err), status_failed);
    EXPECT_STR_EQ(error_text(&err), STR("a session-index token: OpenBao is down"));
    EXPECT_EQ(index_requests(&f.x), 0U);
    EXPECT_EQ(waiting_count(&f), 1U);
    note_drop(&n);
    fixture_stop(&f);
}

// ---- Sending later

static void run_outbox(void *arg) {
    sessionnote_run(arg);
}

// wait_for has no deadline of its own: a busy CI runner outlasted one (AHT-130), and a condition
// that never comes true is caught by the test run's own timeout. It looks every 10 ms.
static void pause_10ms(void) {
    struct platform_mutex m;
    struct platform_cond c;
    platform_mutex_init(&m);
    platform_cond_init(&c);
    platform_mutex_lock(&m);
    (void)platform_cond_wait_ms(&c, &m, 10);
    platform_mutex_unlock(&m);
    platform_cond_finish(&c);
    platform_mutex_finish(&m);
}

TEST(later_sends_from_run_and_reports_what_failed) {
    struct fixture f;
    fixture_start(&f, "later");
    index_set(&f.x, 502);
    struct platform_thread *runner;
    struct error err;
    CHECK_EQ(platform_thread_start(run_outbox, &f.o, 0, "outbox", &runner, &err), status_ok);
    static const char *const first[] = {"nas/ntfy/2026-11-09.log"};
    static const char *const second[] = {"cluster/home-hub/2026-11-09.log"};
    struct sessionnote_note n = note(nullptr, 0, first, 1), m = note(nullptr, 0, second, 1);
    EXPECT_EQ(sessionnote_later(&f.o, &n, &err), status_ok);
    struct error problem;
    while (!sessionnote_problem(&f.o, &problem)) {
        pause_10ms();
    }
    EXPECT_STR_EQ(error_text(&problem), STR("session-index refused a note: 502 "));
    index_set(&f.x, 204);
    EXPECT_EQ(sessionnote_later(&f.o, &m, &err), status_ok);
    while (sessionnote_problem(&f.o, &problem) || waiting_count(&f) != 0) {
        pause_10ms();
    }
    CHECK_EQ(index_accepted(&f.x), 1U);
    EXPECT_STR_EQ(buf_str(&f.x.bodies.items[0]),
                  STR("{\"logs\":[\"cluster/home-hub/2026-11-09.log\",\"nas/ntfy/2026-11-09.log\"]}"));
    sessionnote_stop(&f.o);
    platform_thread_join(runner);
    note_drop(&n);
    note_drop(&m);
    fixture_stop(&f);
}

// ---- The outbox's files

static void write_note(struct fixture *f, const char *name, str text) {
    struct buf path;
    buf_init(&path, alloc_heap());
    platform_path_join(&path, buf_str(&f->dir), str_from(name));
    struct error err;
    if (platform_file_write(buf_str(&path), text, &err) != status_ok) {
        fault("test: %s", err.text);
    }
    buf_drop(&path);
}

// A note that can't be read is dropped with an error naming it, and the rest still go.
TEST(an_unreadable_note_is_dropped_and_the_rest_sent) {
    struct fixture f;
    fixture_start(&f, "unreadable");
    struct error err;
    CHECK_EQ(platform_dir_create_all(buf_str(&f.dir), &err), status_ok);
    write_note(&f, "1-a.json", STR("{\"logs\":[1]}"));
    write_note(&f, "2-b.json", STR("{\"logs\":[\"a.log\"]}"));
    write_note(&f, "3-c.tmp", STR("{\"logs\":[\"half.log\"]}"));
    EXPECT_EQ(sessionnote_flush(&f.o, &err), status_failed);
    // decl's words (Go's: "json: cannot unmarshal number into Go struct field Note.logs of type
    // string").
    EXPECT_STR_EQ(error_text(&err), STR("an unreadable session-index note 1-a.json: invalid type: integer `1`, "
                                        "expected a string"));
    CHECK_EQ(index_accepted(&f.x), 1U);
    EXPECT_STR_EQ(buf_str(&f.x.bodies.items[0]), STR("{\"logs\":[\"a.log\"]}"));
    EXPECT_EQ(waiting_count(&f), 0U);
    struct buf half;
    buf_init(&half, alloc_heap());
    platform_path_join(&half, buf_str(&f.dir), STR("3-c.tmp"));
    EXPECT(platform_file_exists(buf_str(&half))); // a half-written note was taken
    buf_drop(&half);
    fixture_stop(&f);
}

// Each writer's notes are files of their own, named by the time and random bytes.
TEST(notes_kept_at_once_are_files_of_their_own) {
    struct fixture f;
    fixture_start(&f, "names");
    index_set(&f.x, 502);
    static const char *const logs[] = {"a.log"};
    struct sessionnote_note n = note(nullptr, 0, logs, 1);
    struct error err;
    for (size_t i = 0; i < 3; i++) {
        EXPECT_EQ(sessionnote_later(&f.o, &n, &err), status_ok);
    }
    EXPECT_EQ(waiting_count(&f), 3U);
    struct platform_buf_list names;
    platform_buf_list_init(&names, alloc_heap());
    CHECK_EQ(platform_dir_list(buf_str(&f.dir), &names, &err), status_ok);
    for (size_t i = 0; i < names.len; i++) {
        str name = buf_str(&names.items[i]);
        size_t dash = str_find(name, STR("-"));
        EXPECT_GE(dash, 19U); // nanoseconds since 1970
        EXPECT_EQ(name.len, dash + 1 + 16 + 5); // 8 bytes in hex, then .json
    }
    platform_buf_list_drop(&names);
    note_drop(&n);
    fixture_stop(&f);
}

// ---- Notes as JSON

static void to_json(const struct sessionnote_note *n, struct buf *out) {
    buf_clear(out);
    decl_json_write(&sessionnote_note_decl, n, decl_json_compact, out);
}

// decl writes as serde_json does: Go's encoder escaped <, >, & and U+2028 too. An empty list is
// left out, as Go's omitempty leaves it.
TEST(a_note_is_written_as_decl_writes_it) {
    static const char *const logs[] = {"a<b>&\xe2\x80\xa8\"\\\n\x01\xc3\xa9"};
    struct sessionnote_note n = note(nullptr, 0, logs, 1);
    struct buf out;
    buf_init(&out, alloc_heap());
    to_json(&n, &out);
    EXPECT_STR_EQ(buf_str(&out), STR("{\"logs\":[\"a<b>&\xe2\x80\xa8\\\"\\\\\\n\\u0001\xc3\xa9\"]}"));
    struct sessionnote_note empty = {0};
    to_json(&empty, &out);
    EXPECT_STR_EQ(buf_str(&out), STR("{}"));
    note_drop(&n);
    buf_drop(&out);
}

// What decl reads; Go's json.Unmarshal differed where noted.
TEST(a_note_is_read_as_decl_reads_it) {
    struct sessionnote_note n;
    struct error err;
    CHECK_EQ(decl_json_read(&sessionnote_note_decl, STR("{\"other\":{\"x\":[1,2]},\"logs\":[\"b\"]}"), &n,
                            alloc_heap(), &err),
             status_ok);
    CHECK_EQ(n.logs.len, 1U);
    EXPECT_STR_EQ(buf_str(&n.logs.items[0]), STR("b"));
    EXPECT_EQ(n.transcripts.len, 0U);
    note_drop(&n);
    // Keys are matched exactly (Go matched them in any case, so this was ["a"]).
    CHECK_EQ(decl_json_read(&sessionnote_note_decl, STR("{\"Logs\":[\"a\"]}"), &n, alloc_heap(), &err), status_ok);
    EXPECT_EQ(n.logs.len, 0U);
    note_drop(&n);
    static const struct {
        const char *text, *error;
    } bad[] = {
        {"{\"logs\":\"x\"}", "invalid type: string \"x\", expected a sequence"},
        {"{\"logs\":[1],\"transcripts\":{}}", "invalid type: integer `1`, expected a string"},
        {"", "EOF while parsing a value at line 1 column 0"},
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        EXPECT_EQ(decl_json_read(&sessionnote_note_decl, str_from(bad[i].text), &n, alloc_heap(), &err),
                  status_failed);
        EXPECT_STR_EQ(error_text(&err), str_from(bad[i].error));
    }
}
