// The outbox: notes kept as records on the house's log until session-index accepts them, and the
// post that sends them.
#include "sessionnote.h"
#include "sessionnote_doors.h"

#include <stdlib.h>

#include "base/codec.h"
#include "house_pc.h"
#include "platform/core.h"
#include "platform/file.h"
#include "platform/text.h"

#include "records/records.h"
#include "records/records.inc"
#include "save.h"
#include "save/save.h"
#include "save/save.inc"

DECL_DESCRIBE(sessionnote_note, SESSIONNOTE_NOTE);

enum : size_t {
    // How much of a refusal's body is kept for its error.
    NOTE_REFUSAL_BODY = 512,
    // The most notes one post carries, so their removal is one change well under the house's entry.
    NOTE_BATCH = 4096,
};

enum : uint64_t {
    // How long the first use waits for this PC's member while ix starts.
    NOTE_HOUSE_WAIT_MS = 30000,
};

static bool note_empty(const struct sessionnote_note *n) {
    return n->transcripts.len == 0 && n->logs.len == 0;
}

// ---- Lists of names

static int note_compare(const void *a, const void *b) {
    return str_compare(buf_str(a), buf_str(b));
}

// Go's slices.Sort then slices.Compact.
static void note_distinct(struct buf *items, size_t *len) {
    if (*len == 0) {
        return;
    }
    qsort(items, *len, sizeof *items, note_compare);
    size_t kept = 1;
    for (size_t i = 1; i < *len; i++) {
        if (str_eq(buf_str(&items[i]), buf_str(&items[kept - 1]))) {
            buf_drop(&items[i]);
        } else {
            items[kept++] = items[i];
        }
    }
    *len = kept;
}

static void note_append(struct sessionnote_note *to, const struct lang_strs *transcripts, const struct lang_strs *logs) {
    for (size_t i = 0; i < transcripts->len; i++) {
        struct buf *item = DECL_PUSH(to->transcripts, alloc_heap());
        buf_init(item, alloc_heap());
        buf_put(item, transcripts->items[i]);
    }
    for (size_t i = 0; i < logs->len; i++) {
        struct buf *item = DECL_PUSH(to->logs, alloc_heap());
        buf_init(item, alloc_heap());
        buf_put(item, logs->items[i]);
    }
}

// Go's errors.Join: each failure a line.
static void note_join(struct buf *lines, str line) {
    if (lines->len > 0) {
        buf_put_byte(lines, '\n');
    }
    buf_put(lines, line);
}

// ---- The records

// n as a record, its names borrowed from n: strs holds them, for note_record_drop.
static void note_record(const struct sessionnote_note *n, struct sessionnote_rec_note *r) {
    size_t t = n->transcripts.len, l = n->logs.len;
    str *strs = t + l > 0 ? ALLOC(alloc_heap(), str, t + l) : nullptr;
    for (size_t i = 0; i < t; i++) {
        strs[i] = buf_str(&n->transcripts.items[i]);
    }
    for (size_t i = 0; i < l; i++) {
        strs[t + i] = buf_str(&n->logs.items[i]);
    }
    *r = (struct sessionnote_rec_note){.transcripts = {strs, t}, .logs = {strs == nullptr ? nullptr : &strs[t], l}};
}

static void note_record_drop(struct sessionnote_rec_note *r) {
    if (r->transcripts.items != nullptr) {
        ALLOC_DROP(alloc_heap(), r->transcripts.items, r->transcripts.len + r->logs.len);
    }
}

// A new note's key: the time and 8 random bytes, so writers running at once never take the same one.
static void note_key(struct buf *key) {
    unsigned char id[8] = {0};
    struct error ignored;
    // A failure leaves the bytes zero, as the Rust's `let _ = getrandom::fill` does.
    (void)platform_random(id, sizeof id, &ignored);
    buf_format(key, "%lld-", (long long)platform_unix_ns());
    hex_encode(key, (str){(const char *)id, sizeof id});
}

// Puts n at key as a new record; true when it is there now (put, or already there).
STATUS static enum status note_put(struct house_host *h, str key, const struct sessionnote_note *n, struct error *err) {
    struct sessionnote_rec_note r;
    note_record(n, &r);
    uint64_t v = 0;
    bool stale = false;
    enum status s = sessionnote_rec_note_put(h, key, &r, &v, &stale, err);
    note_record_drop(&r);
    return s == status_ok || stale ? status_ok : status_failed;
}

// The notes the old outbox folder still holds, made records, each file removed once it is one: a
// note file that can't be read is removed with a line in o->carried, as a flush said it before, and
// a half-written .tmp is removed. The folder goes once it is empty.
static void note_carry_over(struct sessionnote_outbox *o, struct house_host *h) {
    str dir = buf_str(&o->dir);
    struct platform_buf_list names;
    platform_buf_list_init(&names, alloc_heap());
    struct error err;
    if (dir.len > 0 && platform_dir_list(dir, &names, &err) == status_ok) {
        qsort(names.items, names.len, sizeof *names.items, note_compare);
        for (size_t i = 0; i < names.len; i++) {
            str name = buf_str(&names.items[i]);
            struct buf path;
            buf_init(&path, alloc_heap());
            platform_path_join(&path, dir, name);
            if (str_ends_with(name, STR(".tmp"))) {
                (void)platform_file_remove(buf_str(&path), &err);
            } else if (str_ends_with(name, STR(".json"))) {
                struct buf bytes;
                buf_init(&bytes, alloc_heap());
                struct sessionnote_note n;
                if (platform_file_read(buf_str(&path), &bytes, &err) == status_ok &&
                    decl_json_read(&sessionnote_note_decl, buf_str(&bytes), &n, alloc_heap(), &err) == status_ok) {
                    if (note_empty(&n) || note_put(h, str_slice(name, 0, name.len - 5), &n, &err) == status_ok) {
                        (void)platform_file_remove(buf_str(&path), &err);
                    }
                    decl_drop(&sessionnote_note_decl, &n);
                } else if (platform_file_exists(buf_str(&path))) {
                    struct buf line;
                    buf_init(&line, alloc_heap());
                    buf_format(&line, "an unreadable session-index note %.*s: %s", (int)name.len, name.ptr, err.text);
                    note_join(&o->carried, buf_str(&line));
                    buf_drop(&line);
                    (void)platform_file_remove(buf_str(&path), &err);
                }
                buf_drop(&bytes);
            }
            buf_drop(&path);
        }
        (void)platform_dir_remove(dir, &err); // only when it is empty
    }
    platform_buf_list_drop(&names);
}

// The house the notes are kept on, at first use: this PC's member unless one was given, its type
// declared and the old folder carried over. Waited for once; after that, there or not at once.
// Nothing waits on a house that can't take a change: nullptr, with why, when it can't now.
static struct house_host *note_house(struct sessionnote_outbox *o, struct error *err) {
    platform_mutex_lock(&o->house_lock);
    struct house_host *h = o->house;
    if (!o->house_ready) {
        if (h == nullptr) {
            h = house_pc_host(o->house_waited ? 0 : NOTE_HOUSE_WAIT_MS, err);
            o->house_waited = true;
            o->house_pc = h != nullptr;
        }
        if (h != nullptr && o->house_pc && !house_pc_reaches(err)) {
            h = nullptr;
        } else if (h != nullptr && sessionnote_rec_records_declare(h, err) == status_ok) {
            note_carry_over(o, h);
            o->house = h;
            o->house_ready = true;
        } else {
            h = nullptr;
        }
    } else if (o->house_pc && !house_pc_reaches(err)) {
        h = nullptr;
    }
    platform_mutex_unlock(&o->house_lock);
    return h;
}

// ---- The notes held while the house can't take them (ix/save), one save a process

static struct {
    struct platform_mutex lock;
    size_t users;
    struct save_file file;
} note_held = {.lock = PLATFORM_MUTEX_INIT};

// The process's save, opened by the first outbox that needs it (at its save_at, for a test), under
// note_held.lock.
STATUS static enum status note_held_join(struct sessionnote_outbox *o, struct error *err) {
    if (o->held_joined) {
        return status_ok;
    }
    if (note_held.users == 0) {
        bool elsewhere = false;
        enum status s = o->save_at.len > 0
                            ? save_open_at(buf_str(&o->save_at), sessionnote_saved_save_declaration, &note_held.file,
                                           &elsewhere, err)
                            : save_open(STR("sessionnote"), sessionnote_saved_save_declaration, &note_held.file,
                                        &elsewhere, err);
        if (s != status_ok) {
            return status_failed;
        }
    }
    note_held.users++;
    o->held_joined = true;
    return status_ok;
}

static void note_held_leave(struct sessionnote_outbox *o) {
    platform_mutex_lock(&note_held.lock);
    if (o->held_joined && --note_held.users == 0) {
        save_close(&note_held.file);
    }
    o->held_joined = false;
    platform_mutex_unlock(&note_held.lock);
}

// n, held under key until the house takes it.
STATUS static enum status note_hold(struct sessionnote_outbox *o, str key, const struct sessionnote_note *n,
                                    struct error *err) {
    platform_mutex_lock(&note_held.lock);
    struct sessionnote_saved_save s = {0};
    enum save_got got;
    enum status st = note_held_join(o, err);
    if (st == status_ok) {
        st = save_read(&note_held.file, alloc_heap(), &sessionnote_saved_save_desc, &s, &got, err);
    }
    if (st == status_ok) {
        struct sessionnote_saved_held *h = lang_list_push(alloc_heap(), &sessionnote_saved_held_desc, &s.held);
        h->key = lang_str_copy(alloc_heap(), key);
        for (size_t i = 0; i < n->transcripts.len; i++) {
            lang_strs_push(alloc_heap(), &h->transcripts, buf_str(&n->transcripts.items[i]));
        }
        for (size_t i = 0; i < n->logs.len; i++) {
            lang_strs_push(alloc_heap(), &h->logs, buf_str(&n->logs.items[i]));
        }
        st = save_write(&note_held.file, &sessionnote_saved_save_desc, &s, err);
    }
    lang_clear(alloc_heap(), &sessionnote_saved_save_desc, &s);
    platform_mutex_unlock(&note_held.lock);
    return st;
}

// Puts each held note on the records, in the order they were held, and keeps in the save what
// wasn't: ok when none is held now.
STATUS static enum status note_land(struct sessionnote_outbox *o, struct error *err) {
    platform_mutex_lock(&note_held.lock);
    struct sessionnote_saved_save s = {0};
    enum save_got got;
    enum status st = note_held_join(o, err);
    if (st == status_ok) {
        st = save_read(&note_held.file, alloc_heap(), &sessionnote_saved_save_desc, &s, &got, err);
    }
    struct house_host *house = nullptr;
    if (st == status_ok && s.held.len > 0 && (house = note_house(o, err)) == nullptr) {
        st = status_failed;
    }
    size_t landed = 0;
    while (st == status_ok && landed < s.held.len) {
        const struct sessionnote_saved_held *h = &s.held.items[landed];
        struct sessionnote_rec_note r = {.transcripts = h->transcripts, .logs = h->logs};
        uint64_t v = 0;
        bool stale = false;
        if (sessionnote_rec_note_put(house, h->key, &r, &v, &stale, err) != status_ok && !stale) {
            st = status_failed;
        } else {
            landed++;
        }
    }
    if (landed > 0) {
        struct sessionnote_saved_save rest = {.held = {&s.held.items[landed], s.held.len - landed}};
        struct error e;
        if (save_write(&note_held.file, &sessionnote_saved_save_desc, &rest, &e) != status_ok && st == status_ok) {
            *err = e;
            st = status_failed;
        }
    }
    lang_clear(alloc_heap(), &sessionnote_saved_save_desc, &s);
    platform_mutex_unlock(&note_held.lock);
    return st;
}

static enum retry_try note_land_try(void *ctx, uint32_t attempt, struct error *err) {
    (void)attempt;
    return note_land(ctx, err) == status_ok ? retry_done : retry_again;
}

// The house can't say when it takes changes again, so the held notes are tried at retry's pace
// for a while, and again from the next note kept.
static const struct retry_plan note_land_plan = {
    .what = STR("putting the held session-index notes on the house"),
    .limit_ms = 30ULL * 60 * 1000,
    .first_pause_ms = 1000,
    .max_pause_ms = 30000,
};

// Keeps n as a record of its own, or holds it in the save while the house can't take it.
STATUS static enum status note_keep(struct sessionnote_outbox *o, const struct sessionnote_note *n,
                                    struct error *err) {
    struct buf key;
    buf_init(&key, alloc_heap());
    note_key(&key);
    struct error why;
    struct house_host *h = note_house(o, &why);
    enum status s = h != nullptr && note_put(h, buf_str(&key), n, &why) == status_ok ? status_ok : status_failed;
    if (s != status_ok && note_hold(o, buf_str(&key), n, err) == status_ok) {
        s = status_ok;
    } else if (s != status_ok) {
        struct error e = *err;
        error_set(err, "%s; and held: %s", why.text, e.text);
    }
    buf_drop(&key);
    return s;
}

STATUS static enum status note_keep_words(struct sessionnote_outbox *o, const struct sessionnote_note *n,
                                          struct error *err) {
    if (note_keep(o, n, err) != status_ok) {
        struct error e = *err;
        error_set(err, "keeping a session-index note: %s", e.text);
        return status_failed;
    }
    return status_ok;
}

// ---- The post

// Why a post failed: session-index's answer (refused, with its status), or no answer.
struct note_post {
    bool refused;
    uint16_t status;
};

static str note_trim(str s) {
    while (s.len > 0 && (s.ptr[0] == ' ' || (s.ptr[0] >= '\t' && s.ptr[0] <= '\r'))) {
        s = str_slice(s, 1, s.len);
    }
    while (s.len > 0 && (s.ptr[s.len - 1] == ' ' || (s.ptr[s.len - 1] >= '\t' && s.ptr[s.len - 1] <= '\r'))) {
        s.len--;
    }
    return s;
}

// The refusal's first 512 bytes, read as far as they come.
static void note_refusal_body(struct netclient_response *response, struct buf *out) {
    char chunk[NOTE_REFUSAL_BODY];
    size_t got = 1;
    while (got > 0 && out->len < NOTE_REFUSAL_BODY) {
        struct netclient_error e;
        if (netclient_response_read(response, chunk, NOTE_REFUSAL_BODY - out->len, &got, &e) != status_ok) {
            return;
        }
        buf_put(out, (str){chunk, got});
    }
}

STATUS static enum status note_post(struct sessionnote_outbox *o, const struct sessionnote_note *n,
                                    struct note_post *why, struct error *err) {
    *why = (struct note_post){0};
    struct buf bearer, body;
    buf_init(&bearer, alloc_heap());
    buf_init(&body, alloc_heap());
    enum status s = status_ok;
    buf_put(&bearer, STR("Bearer "));
    if (o->token(o->token_ctx, &bearer, err) != status_ok) {
        struct error e = *err;
        error_set(err, "a session-index token: %s", e.text);
        s = status_failed;
    }
    struct netclient_response *response = nullptr;
    if (s == status_ok) {
        decl_json_write(&sessionnote_note_decl, n, decl_json_compact, &body);
        const struct netclient_header headers[] = {
            {STR("Content-Type"), STR("application/json")},
            {STR("Authorization"), buf_str(&bearer)},
        };
        struct netclient_request req = {
            .method = STR("POST"),
            .url = buf_str(&o->url),
            .headers = headers,
            .header_count = 2,
            .has_body = true,
            .body = buf_str(&body),
            // session-index reads the files a note names again, so a repeat is harmless.
            .replay = netclient_replay_idempotent,
        };
        struct netclient_error e;
        // session-index's door (doors.h), or a test's stand-in on loopback.
        struct decl_door_test stand_in;
        bool test = decl_door_stand_in(req.url, &stand_in);
        if (sessionnote_door_session_index(test ? &stand_in : nullptr, o->http, &req, &response, &e) != status_ok) {
            str t = netclient_error_text(&e);
            error_set(err, "sending session-index a note: %.*s", (int)t.len, t.ptr);
            s = status_failed;
        }
    }
    if (s == status_ok && netclient_response_status(response) != 204) {
        why->refused = true;
        why->status = netclient_response_status(response);
        struct buf answer;
        buf_init(&answer, alloc_heap());
        note_refusal_body(response, &answer);
        str t = note_trim(buf_str(&answer));
        error_set(err, "session-index refused a note: %u %.*s", (unsigned)why->status, (int)t.len, t.ptr);
        buf_drop(&answer);
        s = status_failed;
    }
    if (response != nullptr) {
        netclient_response_free(response);
    }
    buf_drop(&body);
    buf_drop(&bearer);
    return s;
}

// ---- Flushing

// The waiting notes, read on the house's thread: their names merged into all, and the removal of
// each record as it was read made ready in gone.
struct note_gathered {
    struct sessionnote_note all;
    struct sessionnote_rec_records_change gone;
    size_t count;
};

static bool note_each(void *ctx, str key, uint64_t version, const struct sessionnote_rec_note *record) {
    struct note_gathered *g = ctx;
    note_append(&g->all, &record->transcripts, &record->logs);
    sessionnote_rec_note_change_remove(&g->gone, key, version);
    return ++g->count < NOTE_BATCH;
}

// Removes what was sent: in one change, or one at a time when another PC's flush removed some first.
static void note_remove_sent(struct house_host *h, const struct sessionnote_rec_records_change *gone) {
    bool stale = false;
    struct error err;
    if (gone->count == 0 || sessionnote_rec_records_change_apply(h, gone, nullptr, &stale, &err) == status_ok || !stale) {
        return;
    }
    for (uint32_t i = 0; i < gone->count; i++) {
        const struct sessionnote_rec_records_change_item *it = &gone->items[i];
        str key = str_slice(buf_str(&gone->data), it->key_at, it->key_len);
        (void)sessionnote_rec_note_remove(h, key, it->version, &stale, &err);
    }
}

// One batch: true when it was whole, so there may be more.
static bool note_flush_batch(struct sessionnote_outbox *o, struct house_host *h, struct buf *bad) {
    struct note_gathered g = {0};
    sessionnote_rec_records_change_init(&g.gone, alloc_heap());
    struct error e;
    bool more = false;
    if (sessionnote_rec_note_list(h, alloc_heap(), STR(""), note_each, &g, &e) != status_ok) {
        struct buf line;
        buf_init(&line, alloc_heap());
        buf_format(&line, "reading the session-index notes: %s", e.text);
        note_join(bad, buf_str(&line));
        buf_drop(&line);
    } else if (g.count > 0) {
        note_distinct(g.all.transcripts.items, &g.all.transcripts.len);
        note_distinct(g.all.logs.items, &g.all.logs.len);
        struct note_post why = {0};
        bool ok = note_empty(&g.all) || note_post(o, &g.all, &why, &e) == status_ok;
        if (ok || (why.refused && why.status == 400)) {
            note_remove_sent(h, &g.gone);
            more = ok && g.count == NOTE_BATCH;
        }
        if (!ok) {
            note_join(bad, error_text(&e));
        }
    }
    sessionnote_rec_records_change_drop(&g.gone);
    decl_drop(&sessionnote_note_decl, &g.all);
    return more;
}

enum status sessionnote_flush(struct sessionnote_outbox *o, struct error *err) {
    platform_mutex_lock(&o->flushing);
    struct buf bad;
    buf_init(&bad, alloc_heap());
    struct error e;
    struct house_host *h = note_house(o, &e);
    platform_mutex_lock(&o->house_lock);
    if (o->carried.len > 0) {
        note_join(&bad, buf_str(&o->carried));
        buf_clear(&o->carried);
    }
    platform_mutex_unlock(&o->house_lock);
    if (h == nullptr) {
        struct buf line;
        buf_init(&line, alloc_heap());
        buf_format(&line, "the session-index notes: %s", e.text);
        note_join(&bad, buf_str(&line));
        buf_drop(&line);
    } else {
        while (note_flush_batch(o, h, &bad)) {
        }
    }
    platform_mutex_unlock(&o->flushing);
    enum status s = bad.len > 0 ? status_failed : status_ok;
    if (s == status_failed) {
        error_set(err, "%.*s", (int)bad.len, bad.ptr);
    }
    buf_drop(&bad);
    return s;
}

// ---- The outbox

void sessionnote_outbox_init(struct sessionnote_outbox *o, str dir, sessionnote_token_fn *token, void *token_ctx) {
    *o = (struct sessionnote_outbox){.token = token, .token_ctx = token_ctx, .http = netclient_shared()};
    buf_init(&o->dir, alloc_heap());
    buf_put(&o->dir, dir);
    buf_init(&o->save_at, alloc_heap());
    buf_init(&o->url, alloc_heap());
    buf_put(&o->url, STR(SESSIONNOTE_URL));
    buf_init(&o->carried, alloc_heap());
    o->stop = retry_stop_new();
    platform_mutex_init(&o->house_lock);
    platform_mutex_init(&o->flushing);
    platform_mutex_init(&o->wake);
    platform_cond_init(&o->woken);
    platform_mutex_init(&o->last_lock);
}

void sessionnote_outbox_drop(struct sessionnote_outbox *o) {
    note_held_leave(o);
    platform_mutex_finish(&o->last_lock);
    platform_cond_finish(&o->woken);
    platform_mutex_finish(&o->wake);
    platform_mutex_finish(&o->flushing);
    platform_mutex_finish(&o->house_lock);
    retry_stop_free(o->stop);
    buf_drop(&o->carried);
    buf_drop(&o->url);
    buf_drop(&o->save_at);
    buf_drop(&o->dir);
}

enum status sessionnote_later(struct sessionnote_outbox *o, const struct sessionnote_note *n, struct error *err) {
    if (note_empty(n)) {
        return status_ok;
    }
    if (note_keep_words(o, n, err) != status_ok) {
        return status_failed;
    }
    platform_mutex_lock(&o->wake);
    o->pending = true;
    platform_cond_broadcast(&o->woken);
    platform_mutex_unlock(&o->wake);
    return status_ok;
}

static void note_said(struct sessionnote_outbox *o, bool failed, const struct error *e) {
    platform_mutex_lock(&o->last_lock);
    o->failed = failed;
    if (failed) {
        o->last = *e;
    }
    platform_mutex_unlock(&o->last_lock);
}

void sessionnote_run(struct sessionnote_outbox *o) {
    struct error e;
    // What was held before (an earlier run's too) goes on the records first, once the house takes it.
    if (retry_run(&note_land_plan, o->stop, note_land_try, o, &e) != status_ok && !retry_stopped(o->stop)) {
        note_said(o, true, &e);
    }
    for (;;) {
        platform_mutex_lock(&o->wake);
        while (!o->pending && !o->stopped) {
            platform_cond_wait(&o->woken, &o->wake);
        }
        bool stopped = o->stopped;
        o->pending = false;
        platform_mutex_unlock(&o->wake);
        if (stopped) {
            return;
        }
        bool failed = retry_run(&note_land_plan, o->stop, note_land_try, o, &e) != status_ok;
        if (retry_stopped(o->stop)) {
            return;
        }
        if (!failed) {
            failed = sessionnote_flush(o, &e) != status_ok;
        }
        note_said(o, failed, &e);
    }
}

void sessionnote_stop(struct sessionnote_outbox *o) {
    platform_mutex_lock(&o->wake);
    o->stopped = true;
    platform_cond_broadcast(&o->woken);
    platform_mutex_unlock(&o->wake);
    retry_stop_now(o->stop);
}

bool sessionnote_problem(struct sessionnote_outbox *o, struct error *out) {
    platform_mutex_lock(&o->last_lock);
    bool failed = o->failed;
    if (failed) {
        *out = o->last;
    }
    platform_mutex_unlock(&o->last_lock);
    return failed;
}

enum status sessionnote_send(struct sessionnote_outbox *o, const struct sessionnote_note *n, struct error *err) {
    if (!note_empty(n) && note_keep_words(o, n, err) != status_ok) {
        return status_failed;
    }
    return sessionnote_flush(o, err);
}
