#include "http_server.h"
#include "app_config.h"
#include "alarm.h"
#include "track.h"
#include "synth.h"

#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdbool.h>

#include "esp_http_server.h"
#include "esp_log.h"

static const char *TAG = "http";

// ------------------------- Вшитые файлы фронтенда -------------------------
extern const uint8_t index_html_start[] asm("_binary_index_html_start");
extern const uint8_t index_html_end[]   asm("_binary_index_html_end");
extern const uint8_t app_js_start[]     asm("_binary_app_js_start");
extern const uint8_t app_js_end[]       asm("_binary_app_js_end");
extern const uint8_t style_css_start[]  asm("_binary_style_css_start");
extern const uint8_t style_css_end[]    asm("_binary_style_css_end");

// ------------------------- Мини-JSON -------------------------
// cJSON в IDF v6 нет, поэтому собираем/разбираем простой JSON сами.

typedef struct {
    char  *buf;
    size_t cap;
    size_t len;
} sb_t;

static void sb_init(sb_t *s, size_t cap)
{
    s->buf = malloc(cap);
    s->cap = cap;
    s->len = 0;
    if (s->buf) {
        s->buf[0] = '\0';
    }
}

static void sb_printf(sb_t *s, const char *fmt, ...)
{
    if (!s->buf || s->len >= s->cap - 1) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(s->buf + s->len, s->cap - s->len, fmt, ap);
    va_end(ap);
    if (n > 0) {
        s->len += (size_t)n;
        if (s->len > s->cap - 1) {
            s->len = s->cap - 1;
        }
    }
}

static const char *json_find(const char *body, const char *key)
{
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(body, pat);
    if (!p) {
        return NULL;
    }
    p += strlen(pat);
    while (*p && *p != ':') {
        p++;
    }
    if (*p == ':') {
        p++;
    }
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') {
        p++;
    }
    return p;
}

static bool json_number(const char *body, const char *key, int *out)
{
    const char *p = json_find(body, key);
    if (!p) {
        return false;
    }
    char *end = NULL;
    long v = strtol(p, &end, 10);
    if (end == p) {
        return false;
    }
    *out = (int)v;
    return true;
}

static bool json_bool(const char *body, const char *key, bool *out)
{
    const char *p = json_find(body, key);
    if (!p) {
        return false;
    }
    if (strncmp(p, "true", 4) == 0) {
        *out = true;
        return true;
    }
    if (strncmp(p, "false", 5) == 0) {
        *out = false;
        return true;
    }
    return false;
}

static bool json_string(const char *body, const char *key, char *out, int max)
{
    const char *p = json_find(body, key);
    if (!p || *p != '"') {
        return false;
    }
    p++;
    int n = 0;
    while (*p && *p != '"' && n < max - 1) {
        if (*p == '\\' && p[1]) {
            p++;
        }
        out[n++] = *p++;
    }
    out[n] = '\0';
    return true;
}

// Разбор числового массива: "notes": [0, 2, 4]
static int json_int_array(const char *body, const char *key, uint8_t *out, int max)
{
    const char *p = json_find(body, key);
    if (!p || *p != '[') {
        return -1;
    }
    p++;
    int n = 0;
    while (*p && *p != ']' && n < max) {
        char *end = NULL;
        long v = strtol(p, &end, 10);
        if (end == p) {
            break;
        }
        out[n++] = (uint8_t)v;
        p = end;
        while (*p == ',' || *p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') {
            p++;
        }
    }
    return n;
}

// ------------------------- Утилиты HTTP -------------------------
static char *read_body(httpd_req_t *req)
{
    int total = req->content_len;
    if (total <= 0 || total > 8192) {
        return NULL;
    }
    char *buf = malloc(total + 1);
    if (!buf) {
        return NULL;
    }
    int got = 0;
    while (got < total) {
        int r = httpd_req_recv(req, buf + got, total - got);
        if (r <= 0) {
            if (r == HTTPD_SOCK_ERR_TIMEOUT) {
                continue;
            }
            free(buf);
            return NULL;
        }
        got += r;
    }
    buf[total] = '\0';
    return buf;
}

static esp_err_t send_sb(httpd_req_t *req, sb_t *s)
{
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    const char *out = s->buf ? s->buf : "{}";
    size_t n = s->buf ? s->len : 2;
    esp_err_t err = httpd_resp_send(req, out, n);
    free(s->buf);
    s->buf = NULL;
    return err;
}

static esp_err_t send_ok(httpd_req_t *req)
{
    static const char body[] = "{\"ok\":true}";
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    return httpd_resp_send(req, body, sizeof(body) - 1);
}

static esp_err_t send_err(httpd_req_t *req, bool bad_request, const char *msg)
{
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_status(req, bad_request ? "400 Bad Request" : "500 Internal Server Error");
    char buf[128];
    snprintf(buf, sizeof(buf), "{\"error\":\"%s\"}", msg);
    return httpd_resp_sendstr(req, buf);
}

static int uri_id(httpd_req_t *req)
{
    const char *p = strrchr(req->uri, '/');
    if (!p) {
        return -1;
    }
    return atoi(p + 1);
}

// ------------------------- Статика -------------------------
static esp_err_t h_index(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, (const char *)index_html_start, index_html_end - index_html_start);
}

static esp_err_t h_app_js(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/javascript");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, (const char *)app_js_start, app_js_end - app_js_start);
}

static esp_err_t h_style_css(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/css");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, (const char *)style_css_start, style_css_end - style_css_start);
}

// ------------------------- Общее состояние -------------------------
static esp_err_t h_state(httpd_req_t *req)
{
    sb_t s;
    sb_init(&s, 4096);

    int h, m, sec;
    alarm_get_clock(&h, &m, &sec);

    sb_printf(&s,
              "{\"synced\":%s,\"ringing\":%s,\"recording\":%s,\"record_len\":%d,"
              "\"ssid\":\"%s\",\"esp_time\":\"%02d:%02d:%02d\",\"alarms\":[",
              alarm_time_synced() ? "true" : "false",
              alarm_is_ringing() ? "true" : "false",
              synth_get_recording() ? "true" : "false", synth_record_len(),
              AP_SSID, h, m, sec);

    for (int i = 0; i < alarm_count(); i++) {
        const alarm_t *a = alarm_get(i);
        if (!a) continue;
        sb_printf(&s, "%s{\"id\":%d,\"hour\":%d,\"minute\":%d,\"enabled\":%s,\"track_id\":%d}",
                  i ? "," : "", a->id, a->hour, a->minute,
                  a->enabled ? "true" : "false", a->track_id);
    }

    sb_printf(&s, "],\"tracks\":[");
    bool first = true;
    for (int i = 0; i < track_count(); i++) {
        const track_t *t = track_get(i);
        if (!t) continue;
        sb_printf(&s, "%s{\"id\":%d,\"name\":\"%s\",\"count\":%d}",
                  first ? "" : ",", t->id, t->name, t->count);
        first = false;
    }
    sb_printf(&s, "]}");

    return send_sb(req, &s);
}

static esp_err_t h_time(httpd_req_t *req)
{
    char *body = read_body(req);
    if (!body) {
        return send_err(req, true, "empty body");
    }
    int t = 0;
    bool ok = json_number(body, "time", &t);
    free(body);
    if (!ok) {
        return send_err(req, true, "no time");
    }
    alarm_set_time_from_epoch((long long)t);
    ESP_LOGI(TAG, "время синхронизировано (%d)", t);
    return send_ok(req);
}

// ------------------------- Будильники -------------------------
static esp_err_t h_alarm_add(httpd_req_t *req)
{
    char *body = read_body(req);
    if (!body) {
        return send_err(req, true, "empty body");
    }
    int hour = 0, minute = 0, track_id = -1;
    bool ok = json_number(body, "hour", &hour) && json_number(body, "minute", &minute);
    json_number(body, "track_id", &track_id);
    free(body);
    if (!ok) {
        return send_err(req, true, "need hour/minute");
    }

    int id = alarm_add(hour, minute, track_id);
    if (id < 0) {
        return send_err(req, true, "cannot add");
    }

    sb_t s;
    sb_init(&s, 64);
    sb_printf(&s, "{\"ok\":true,\"id\":%d}", id);
    return send_sb(req, &s);
}

static esp_err_t h_alarm_patch(httpd_req_t *req)
{
    int id = uri_id(req);
    if (id < 0) {
        return send_err(req, true, "bad id");
    }
    char *body = read_body(req);
    if (!body) {
        return send_err(req, true, "empty body");
    }

    bool en = false;
    if (json_bool(body, "enabled", &en)) {
        alarm_set_enabled(id, en);
    }
    int hour = 0, minute = 0;
    if (json_number(body, "hour", &hour) && json_number(body, "minute", &minute)) {
        alarm_set_time(id, hour, minute);
    }
    int track_id = 0;
    if (json_number(body, "track_id", &track_id)) {
        alarm_set_track(id, track_id);
    }
    free(body);
    return send_ok(req);
}

static esp_err_t h_alarm_delete(httpd_req_t *req)
{
    int id = uri_id(req);
    if (id < 0) {
        return send_err(req, true, "bad id");
    }
    alarm_remove(id);
    return send_ok(req);
}

static esp_err_t h_test(httpd_req_t *req)
{
    alarm_trigger_test();
    return send_ok(req);
}

static esp_err_t h_stop(httpd_req_t *req)
{
    alarm_stop();
    return send_ok(req);
}

// ------------------------- Виртуальная клавиатура и запись -------------------------
static esp_err_t h_note(httpd_req_t *req)
{
    char *body = read_body(req);
    if (!body) {
        return send_err(req, true, "empty body");
    }
    int note = -1;
    bool ok = json_number(body, "note", &note);
    free(body);
    if (!ok) {
        return send_err(req, true, "no note");
    }
    synth_note_on(note);
    return send_ok(req);
}

static esp_err_t h_record(httpd_req_t *req)
{
    char *body = read_body(req);
    if (!body) {
        return send_err(req, true, "empty body");
    }
    bool on = false;
    bool ok = json_bool(body, "on", &on);
    free(body);
    if (!ok) {
        return send_err(req, true, "no on");
    }
    synth_set_recording(on);
    return send_ok(req);
}

static esp_err_t h_record_clear(httpd_req_t *req)
{
    (void)req;
    synth_clear_record();
    return send_ok(req);
}

// ------------------------- Треки -------------------------
static esp_err_t h_tracks_list(httpd_req_t *req)
{
    sb_t s;
    sb_init(&s, 1024);
    sb_printf(&s, "{\"tracks\":[");
    bool first = true;
    for (int i = 0; i < track_count(); i++) {
        const track_t *t = track_get(i);
        if (!t) continue;
        sb_printf(&s, "%s{\"id\":%d,\"name\":\"%s\",\"count\":%d}",
                  first ? "" : ",", t->id, t->name, t->count);
        first = false;
    }
    sb_printf(&s, "]}");
    return send_sb(req, &s);
}

// Скачать трек файлом (JSON attachment)
static esp_err_t h_track_download(httpd_req_t *req)
{
    int id = uri_id(req);
    const track_t *t = track_find(id);
    if (!t) {
        return send_err(req, true, "no such track");
    }

    sb_t s;
    sb_init(&s, 2048);
    sb_printf(&s, "{\"version\":1,\"id\":%d,\"name\":\"%s\",\"notes\":[",
              t->id, t->name);
    for (int i = 0; i < t->count; i++) {
        sb_printf(&s, "%s%d", i ? "," : "", t->notes[i]);
    }
    sb_printf(&s, "]}");

    char fname[48];
    snprintf(fname, sizeof(fname), "attachment; filename=\"track-%d.json\"", t->id);
    httpd_resp_set_hdr(req, "Content-Disposition", fname);
    return send_sb(req, &s);
}

// Загрузить трек из тела { "name": "...", "notes": [...] }
static esp_err_t h_track_add(httpd_req_t *req)
{
    char *body = read_body(req);
    if (!body) {
        return send_err(req, true, "empty body");
    }
    uint8_t notes[TRACK_NOTES_MAX];
    int count = json_int_array(body, "notes", notes, TRACK_NOTES_MAX);
    char name[TRACK_NAME_LEN];
    name[0] = '\0';
    json_string(body, "name", name, sizeof(name));
    free(body);

    if (count <= 0) {
        return send_err(req, true, "no notes");
    }
    int id = track_add(name[0] ? name : NULL, notes, count);
    if (id < 0) {
        return send_err(req, true, "cannot add (limit)");
    }

    sb_t s;
    sb_init(&s, 64);
    sb_printf(&s, "{\"ok\":true,\"id\":%d,\"count\":%d}", id, count);
    return send_sb(req, &s);
}

// Сохранить текущую запись синтезатора как трек
static esp_err_t h_track_save_record(httpd_req_t *req)
{
    char name[TRACK_NAME_LEN];
    name[0] = '\0';
    char *body = read_body(req);
    if (body) {
        json_string(body, "name", name, sizeof(name));
        free(body);
    }

    uint8_t notes[TRACK_NOTES_MAX];
    int count = synth_record_snapshot(notes, TRACK_NOTES_MAX);
    if (count <= 0) {
        return send_err(req, true, "recording is empty");
    }
    int id = track_add(name[0] ? name : NULL, notes, count);
    if (id < 0) {
        return send_err(req, true, "cannot add (limit)");
    }

    sb_t s;
    sb_init(&s, 64);
    sb_printf(&s, "{\"ok\":true,\"id\":%d,\"count\":%d}", id, count);
    return send_sb(req, &s);
}

static esp_err_t h_track_play(httpd_req_t *req)
{
    char *body = read_body(req);
    if (!body) {
        return send_err(req, true, "empty body");
    }
    int id = 0;
    bool ok = json_number(body, "id", &id);
    free(body);
    if (!ok) {
        return send_err(req, true, "no id");
    }
    if (!track_find(id)) {
        return send_err(req, true, "no such track");
    }
    track_request_play(id);
    return send_ok(req);
}

static esp_err_t h_track_delete(httpd_req_t *req)
{
    int id = uri_id(req);
    if (id < 0) {
        return send_err(req, true, "bad id");
    }
    track_remove(id);
    return send_ok(req);
}

// ------------------------- Регистрация -------------------------
void http_server_start(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.uri_match_fn     = httpd_uri_match_wildcard;
    cfg.max_uri_handlers = 24;
    cfg.lru_purge_enable = true;

    httpd_handle_t server = NULL;
    ESP_ERROR_CHECK(httpd_start(&server, &cfg));

    static const httpd_uri_t routes[] = {
        { .uri = "/",                  .method = HTTP_GET,    .handler = h_index },
        { .uri = "/app.js",            .method = HTTP_GET,    .handler = h_app_js },
        { .uri = "/style.css",         .method = HTTP_GET,    .handler = h_style_css },
        { .uri = "/api/state",         .method = HTTP_GET,    .handler = h_state },
        { .uri = "/api/time",          .method = HTTP_POST,   .handler = h_time },
        { .uri = "/api/alarms",        .method = HTTP_POST,   .handler = h_alarm_add },
        { .uri = "/api/alarms/*",      .method = HTTP_PATCH,  .handler = h_alarm_patch },
        { .uri = "/api/alarms/*",      .method = HTTP_DELETE, .handler = h_alarm_delete },
        { .uri = "/api/test",          .method = HTTP_POST,   .handler = h_test },
        { .uri = "/api/stop",          .method = HTTP_POST,   .handler = h_stop },
        { .uri = "/api/note",          .method = HTTP_POST,   .handler = h_note },
        { .uri = "/api/record",        .method = HTTP_POST,   .handler = h_record },
        { .uri = "/api/record/clear",  .method = HTTP_POST,   .handler = h_record_clear },
        { .uri = "/api/tracks",        .method = HTTP_GET,    .handler = h_tracks_list },
        { .uri = "/api/tracks",        .method = HTTP_POST,   .handler = h_track_add },
        { .uri = "/api/tracks/record", .method = HTTP_POST,   .handler = h_track_save_record },
        { .uri = "/api/tracks/play",   .method = HTTP_POST,   .handler = h_track_play },
        { .uri = "/api/tracks/*",      .method = HTTP_GET,    .handler = h_track_download },
        { .uri = "/api/tracks/*",      .method = HTTP_DELETE, .handler = h_track_delete },
    };

    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
        ESP_ERROR_CHECK(httpd_register_uri_handler(server, &routes[i]));
    }

    ESP_LOGI(TAG, "HTTP-сервер запущен на порту 80");
}