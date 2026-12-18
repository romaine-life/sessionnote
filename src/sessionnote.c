// The outbox: notes kept as files until session-index accepts them, and the post that sends them.
#include "sessionnote.h"
#include "sessionnote_doors.h"

#include <stdlib.h>

#include "platform/core.h"
#include "platform/file.h"
#include "platform/text.h"

DECL_DESCRIBE(sessionnote_note, SESSIONNOTE_NOTE);

enum : size_t {
    // How much of a refusal's body is kept for its error.
    NOTE_REFUSAL_BODY = 512,
};

static bool note_empty(const struct sessionnote_note *n) {
    return n->transcripts.len == 0 && n->logs.len == 0;
}

// ---- Lists of names

static int note_compare(const void *a, const void *b) {
    str x = buf_str(a), y = buf_str(b);
    size_t n = x.len < y.len ? x.len : y.len;
    for (size_t i = 0; i < n; i++) {
        if (x.ptr[i] != y.ptr[i]) {
            return (unsigned char)x.ptr[i] < (unsigned char)y.ptr[i] ? -1 : 1;
        }
    }
    return x.len < y.len ? -1 : x.len > y.len ? 1 : 0;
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

#define NOTE_APPEND(to, from)                                                                                          \
    for (size_t i_ = 0; i_ < (from).len; i_++) {                                                                       \
        struct buf *item_ = DECL_PUSH((to), alloc_heap());                                                             \
        buf_init(item_, alloc_heap());                                                                                 \
        buf_put(item_, buf_str(&(from).items[i_]));                                                                    \
    }

// ---- The outbox's files

// The notes waiting in dir, as Go's filepath.Glob(dir/*.json) lists them: every entry whose name
// ends in .json, sorted by name, as full paths; none when the folder can't be read.
static void note_waiting(str dir, struct platform_buf_list *paths) {
    struct platform_buf_list names;
    platform_buf_list_init(&names, alloc_heap());
    struct error err;
    if (platform_dir_list(dir, &names, &err) == status_ok && names.len > 0) {
        qsort(names.items, names.len, sizeof *names.items, note_compare);
        for (size_t i = 0; i < names.len; i++) {
            str name = buf_str(&names.items[i]);
            if (name.len >= 5 && str_eq(str_slice(name, name.len - 5, 5), STR(".json"))) {
                struct buf path;
                buf_init(&path, alloc_heap());
                platform_path_join(&path, dir, name);
                platform_buf_list_push(paths, buf_str(&path));
                buf_drop(&path);
            }
        }
    }
    platform_buf_list_drop(&names);
}

// Go's os.Remove: a file, or an empty folder; a failure is ignored, as the Go ignores it.
static void note_remove(str path) {
    struct error err;
    if (platform_file_remove(path, &err) != status_ok) {
        (void)platform_dir_remove(path, &err);
    }
}

// Writes n to a file of its own in the outbox: a .tmp file renamed to .json once whole, named by
// the time and 8 random bytes so writers running at once never write the same file.
STATUS static enum status note_keep(struct sessionnote_outbox *o, const struct sessionnote_note *n,
                                    struct error *err) {
    str dir = buf_str(&o->dir);
    if (platform_dir_create_all(dir, err) != status_ok) {
        return status_failed;
    }
    unsigned char id[8] = {0};
    struct error ignored;
    // A failure leaves the bytes zero, as the Rust's `let _ = getrandom::fill` does.
    (void)platform_random(id, sizeof id, &ignored);
    struct buf leaf, name, tmp, json, text;
    buf_init(&leaf, alloc_heap());
    buf_init(&name, alloc_heap());
    buf_init(&tmp, alloc_heap());
    buf_init(&json, alloc_heap());
    buf_init(&text, alloc_heap());
    buf_format(&leaf, "%lld-", (long long)platform_unix_ns());
    for (size_t i = 0; i < sizeof id; i++) {
        buf_format(&leaf, "%02x", (unsigned)id[i]);
    }
    platform_path_join(&name, dir, buf_str(&leaf));
    buf_put(&tmp, buf_str(&name));
    buf_put(&tmp, STR(".tmp"));
    buf_put(&json, buf_str(&name));
    buf_put(&json, STR(".json"));
    decl_json_write(&sessionnote_note_decl, n, decl_json_compact, &text);
    enum status s = platform_file_write(buf_str(&tmp), buf_str(&text), err);
    if (s == status_ok) {
        s = platform_file_rename(buf_str(&tmp), buf_str(&json), err);
    }
    buf_drop(&text);
    buf_drop(&json);
    buf_drop(&tmp);
    buf_drop(&name);
    buf_drop(&leaf);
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

// Go's errors.Join: each failure a line.
static void note_join(struct buf *lines, str line) {
    if (lines->len > 0) {
        buf_put_byte(lines, '\n');
    }
    buf_put(lines, line);
}

// Reads the waiting notes into all; a note that can't be read is a line of bad, and removed.
static void note_gather(const struct platform_buf_list *files, struct sessionnote_note *all, struct buf *bad) {
    for (size_t i = 0; i < files->len; i++) {
        str f = buf_str(&files->items[i]);
        struct buf bytes;
        buf_init(&bytes, alloc_heap());
        struct error e;
        bool read = platform_file_read(f, &bytes, &e) == status_ok;
        if (!read && !platform_file_exists(f)) {
            buf_drop(&bytes); // Another writer's flush sent it.
            continue;
        }
        struct sessionnote_note n;
        if (read && decl_json_read(&sessionnote_note_decl, buf_str(&bytes), &n, alloc_heap(), &e) == status_ok) {
            NOTE_APPEND(all->transcripts, n.transcripts);
            NOTE_APPEND(all->logs, n.logs);
            decl_drop(&sessionnote_note_decl, &n);
        } else {
            str base = platform_path_file_name(f);
            struct buf line;
            buf_init(&line, alloc_heap());
            buf_format(&line, "an unreadable session-index note %.*s: %s", (int)base.len, base.ptr, e.text);
            note_join(bad, buf_str(&line));
            buf_drop(&line);
            note_remove(f);
        }
        buf_drop(&bytes);
    }
}

enum status sessionnote_flush(struct sessionnote_outbox *o, struct error *err) {
    platform_mutex_lock(&o->flushing);
    struct platform_buf_list files;
    platform_buf_list_init(&files, alloc_heap());
    note_waiting(buf_str(&o->dir), &files);
    struct sessionnote_note all = {0};
    struct buf bad;
    buf_init(&bad, alloc_heap());
    note_gather(&files, &all, &bad);
    note_distinct(all.transcripts.items, &all.transcripts.len);
    note_distinct(all.logs.items, &all.logs.len);
    if (files.len > 0 && !note_empty(&all)) {
        struct note_post why;
        struct error sent;
        bool ok = note_post(o, &all, &why, &sent) == status_ok;
        if (ok || (why.refused && why.status == 400)) {
            for (size_t i = 0; i < files.len; i++) {
                note_remove(buf_str(&files.items[i]));
            }
        }
        if (!ok) {
            note_join(&bad, error_text(&sent));
        }
    }
    decl_drop(&sessionnote_note_decl, &all);
    platform_buf_list_drop(&files);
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
    buf_init(&o->url, alloc_heap());
    buf_put(&o->url, STR(SESSIONNOTE_URL));
    platform_mutex_init(&o->flushing);
    platform_mutex_init(&o->wake);
    platform_cond_init(&o->woken);
    platform_mutex_init(&o->last_lock);
}

void sessionnote_outbox_drop(struct sessionnote_outbox *o) {
    platform_mutex_finish(&o->last_lock);
    platform_cond_finish(&o->woken);
    platform_mutex_finish(&o->wake);
    platform_mutex_finish(&o->flushing);
    buf_drop(&o->url);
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

void sessionnote_run(struct sessionnote_outbox *o) {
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
        struct error e;
        bool failed = sessionnote_flush(o, &e) != status_ok;
        platform_mutex_lock(&o->last_lock);
        o->failed = failed;
        if (failed) {
            o->last = e;
        }
        platform_mutex_unlock(&o->last_lock);
    }
}

void sessionnote_stop(struct sessionnote_outbox *o) {
    platform_mutex_lock(&o->wake);
    o->stopped = true;
    platform_cond_broadcast(&o->woken);
    platform_mutex_unlock(&o->wake);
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
