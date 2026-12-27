#include <curl/curl.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    CURL *easy;
    struct curl_slist *headers;
    curl_mime *mime;
    unsigned char *body;
    size_t len, capacity, limit;
    uint64_t status;
    int added;
} Transfer;

// Single-threaded: easy handles are per request, the connection cache is not.
static CURLM *pool;
static Transfer *indicator;
static void clear_indicator(void);

static void shutdown_http(void) {
    clear_indicator();
    if (pool) curl_multi_cleanup(pool);
    curl_global_cleanup();
}

static int init_http(void) {
    if (pool) return 1;
    if (curl_global_init(CURL_GLOBAL_DEFAULT)) return 0;
    pool = curl_multi_init();
    if (pool && !curl_multi_setopt(pool, CURLMOPT_MAX_TOTAL_CONNECTIONS, 8L) &&
        !atexit(shutdown_http)) return 1;
    shutdown_http();
    pool = NULL;
    return 0;
}

// libcurl always passes size == 1. Check each chunk, even without Content-Length.
static size_t receive(char *src, size_t size, size_t n, void *ctx) {
    Transfer *t = ctx;
    if (size != 1 || !n) return 0;
    if (n > t->limit - t->len) {
        t->status = 2;
        return 0;
    }
    size_t needed = t->len + n;
    if (needed > t->capacity) {
        size_t cap = t->capacity > t->limit / 2 ? t->limit : t->capacity * 2;
        if (cap < needed) cap = needed;
        void *p = realloc(t->body, cap);
        if (!p) return 0;
        t->body = p;
        t->capacity = cap;
    }
    memcpy(t->body + t->len, src, n);
    t->len = needed;
    return n;
}

uint64_t xto_http_body_len(uint64_t id) {
    Transfer *t = (Transfer *)id;
    return t && t->status >= 100 ? t->len : 0;
}

uint64_t xto_http_finish(uint64_t id, unsigned char *dest, size_t len) {
    Transfer *t = (Transfer *)id;
    if (!t) return 0;
    uint64_t status = t->status;
    if (len != xto_http_body_len(id)) status = 0;
    else if (len) memcpy(dest, t->body, len);
    curl_easy_cleanup(t->easy);
    curl_slist_free_all(t->headers);
    curl_mime_free(t->mime);
    free(t->body);
    free(t);
    return status;
}

static int header(Transfer *t, const char *line) {
    struct curl_slist *list = curl_slist_append(t->headers, line);
    if (!list) return 0;
    t->headers = list;
    return 1;
}

// curl copies all inputs before returning to Blood (including short inline strings).
uint64_t xto_http_open(const char *url, const char *auth, const char *json,
                       size_t n, uint64_t limit, uint64_t timeout_ms) {
    if (!timeout_ms || timeout_ms > LONG_MAX || !init_http()) return 0;
    Transfer *t = calloc(1, sizeof(*t));
    if (!t) return 0;
    t->limit = limit;
    t->easy = curl_easy_init();
    if (!t->easy) goto fail;
#define SET(opt, arg) if (curl_easy_setopt(t->easy, CURLOPT_##opt, arg)) goto fail
    SET(URL, url);
    SET(USERAGENT, "xtoimage-telegram-bot/1.0 (public-post image renderer)");
    SET(PROTOCOLS_STR, "https");
    SET(FOLLOWLOCATION, 0L);
    SET(NOSIGNAL, 1L);
    SET(TIMEOUT_MS, (long)timeout_ms);
    if (limit && limit <= INT64_MAX) {
        SET(MAXFILESIZE_LARGE, (curl_off_t)limit);
    }
    SET(WRITEFUNCTION, receive);
    SET(WRITEDATA, t);
    SET(PRIVATE, t);
    if (*auth && !header(t, auth)) goto fail;
    if (n) {
        if (!header(t, "Content-Type: application/json")) goto fail;
        SET(POSTFIELDSIZE_LARGE, (curl_off_t)n);
        SET(COPYPOSTFIELDS, json);
    }
    SET(HTTPHEADER, t->headers);
#undef SET
    return (uint64_t)t;
fail:
    xto_http_finish((uint64_t)t, NULL, 0);
    return 0;
}

static void clear_indicator(void) {
    if (!indicator) return;
    curl_multi_remove_handle(pool, indicator->easy);
    xto_http_finish((uint64_t)indicator, NULL, 0);
    indicator = NULL;
}

// Own at most one optional JSON POST. Its inputs are already copied; the
// same multi loop drives it during lookup, media downloads and delivery.
void xto_http_indicator(uint64_t id) {
    clear_indicator();
    Transfer *t = (Transfer *)id;
    if (!t) return;
    if (curl_multi_add_handle(pool, t->easy) == CURLM_OK) indicator = t;
    else xto_http_finish(id, NULL, 0);
}

static void completions(void) {
    int remaining;
    CURLMsg *msg;
    while ((msg = curl_multi_info_read(pool, &remaining))) {
        if (indicator && msg->easy_handle == indicator->easy) {
            clear_indicator();
            continue;
        }
        char *ctx = NULL;
        if (msg->msg != CURLMSG_DONE || curl_easy_getinfo(msg->easy_handle, CURLINFO_PRIVATE, &ctx)) continue;
        Transfer *t = (Transfer *)ctx;
        if (msg->data.result == CURLE_OPERATION_TIMEDOUT) t->status = 1;
        else if (msg->data.result == CURLE_FILESIZE_EXCEEDED) t->status = 2;
        else if (msg->data.result == CURLE_OK) {
            long code = 0;
            curl_easy_getinfo(t->easy, CURLINFO_RESPONSE_CODE, &code);
            t->status = code;
        }
    }
}

void xto_http_run(const uint64_t *ids, size_t count) {
    if (!pool || !count) return;
    for (size_t i = 0; i < count; ++i) {
        Transfer *t = (Transfer *)ids[i];
        if (t) t->added = curl_multi_add_handle(pool, t->easy) == CURLM_OK;
    }
    int running;
    while (!curl_multi_perform(pool, &running)) {
        completions();
        // After draining completions an attached indicator is still running.
        if (!running || (running == 1 && indicator)) break;
        if (curl_multi_poll(pool, NULL, 0, 1000, NULL)) break;
    }
    for (size_t i = 0; i < count; ++i) {
        Transfer *t = (Transfer *)ids[i];
        if (t && t->added) curl_multi_remove_handle(pool, t->easy);
    }
}

static curl_mimepart *new_part(Transfer *t, const char *name) {
    if (!t) return NULL;
    if (!t->mime) t->mime = curl_mime_init(t->easy);
    if (!t->mime) return NULL;
    curl_mimepart *part = curl_mime_addpart(t->mime);
    return part && !curl_mime_name(part, name) ? part : NULL;
}

int32_t xto_http_add_field(uint64_t id, const char *name, const char *value, size_t n) {
    curl_mimepart *part = new_part((Transfer *)id, name);
    return part && !curl_mime_data(part, n ? value : "", n);
}

typedef struct {
    const unsigned char *data;
    size_t len, pos;
} File;

static size_t read_file(char *dest, size_t size, size_t n, void *ctx) {
    File *file = ctx;
    if (size != 1) return CURL_READFUNC_ABORT;
    if (n > file->len - file->pos) n = file->len - file->pos;
    if (n) memcpy(dest, file->data + file->pos, n);
    file->pos += n;
    return n;
}

static int seek_file(void *ctx, curl_off_t offset, int origin) {
    File *file = ctx;
    if (origin != SEEK_SET || offset < 0 || (size_t)offset > file->len) return CURL_SEEKFUNC_FAIL;
    file->pos = (size_t)offset;
    return CURL_SEEKFUNC_OK;
}

void xto_http_send_file(uint64_t id, const char *name, const char *filename,
                        const unsigned char *data, size_t len) {
    Transfer *t = (Transfer *)id;
    File file = {data, len, 0};
    // A Telegram file_id is already a text field; no file part is needed.
    if (*name) {
        curl_mimepart *part = new_part(t, name);
        if (!part || curl_mime_filename(part, filename) ||
            curl_mime_data_cb(part, (curl_off_t)len, read_file, seek_file, NULL, &file)) return;
    }
    // Drop the callback before its stack context and borrowed Blood slice expire.
    if (!curl_easy_setopt(t->easy, CURLOPT_MIMEPOST, t->mime)) {
        xto_http_run(&id, 1);
        curl_easy_setopt(t->easy, CURLOPT_MIMEPOST, NULL);
    }
    curl_mime_free(t->mime);
    t->mime = NULL;
}
