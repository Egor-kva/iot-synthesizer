#include "alarm.h"

#include <string.h>
#include <stdbool.h>
#include <time.h>
#include <sys/time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "nvs.h"

static const char *TAG = "alarm";

// Максимальная длительность звона, дальше будильник замолкает сам.
#define RING_MAX_MS 30000

// ----------------------------- Хранилище -----------------------------
typedef struct {
    int     count;
    int     next_id;
    int     reserved;            // сохранено для совместимости с прежним форматом
    alarm_t items[ALARM_MAX];
} store_t;

static store_t g;

static bool     s_synced = false;
static volatile bool s_ringing = false;
static volatile int  s_ring_track = -1;
static volatile bool s_test = false;
static int64_t  s_ring_start = 0;
static TaskHandle_t s_task = NULL;

static void store_defaults(void)
{
    memset(&g, 0, sizeof(g));
    g.next_id = 1;
}

static void store_load(void)
{
    nvs_handle_t h;
    if (nvs_open("alarm", NVS_READONLY, &h) != ESP_OK) {
        store_defaults();
        return;
    }
    store_t tmp;
    size_t sz = sizeof(tmp);
    esp_err_t err = nvs_get_blob(h, "state", &tmp, &sz);
    nvs_close(h);

    if (err == ESP_OK && sz == sizeof(store_t)) {
        g = tmp;
        if (g.count  < 0) g.count = 0;
        if (g.count  > ALARM_MAX) g.count = ALARM_MAX;
        if (g.next_id < 1) g.next_id = 1;
    } else {
        store_defaults();
    }
}

static void store_save(void)
{
    nvs_handle_t h;
    if (nvs_open("alarm", NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    nvs_set_blob(h, "state", &g, sizeof(g));
    nvs_commit(h);
    nvs_close(h);
}

// ----------------------------- Публичный API -----------------------------
void alarm_init(void)
{
    store_load();
    ESP_LOGI(TAG, "загружено будильников: %d", g.count);
}

int alarm_add(int hour, int minute, int track_id)
{
    if (g.count >= ALARM_MAX)      return -1;
    if (hour < 0 || hour > 23)     return -1;
    if (minute < 0 || minute > 59) return -1;

    alarm_t *a = &g.items[g.count];
    a->id       = g.next_id++;
    a->hour     = hour;
    a->minute   = minute;
    a->enabled  = true;
    a->track_id = track_id;
    g.count++;
    store_save();
    return a->id;
}

static int find_idx(int id)
{
    for (int i = 0; i < g.count; i++) {
        if (g.items[i].id == id) return i;
    }
    return -1;
}

bool alarm_remove(int id)
{
    int i = find_idx(id);
    if (i < 0) return false;
    for (int j = i; j < g.count - 1; j++) {
        g.items[j] = g.items[j + 1];
    }
    g.count--;
    store_save();
    return true;
}

bool alarm_set_enabled(int id, bool enabled)
{
    int i = find_idx(id);
    if (i < 0) return false;
    g.items[i].enabled = enabled;
    store_save();
    return true;
}

bool alarm_set_time(int id, int hour, int minute)
{
    int i = find_idx(id);
    if (i < 0) return false;
    if (hour < 0 || hour > 23 || minute < 0 || minute > 59) return false;
    g.items[i].hour = hour;
    g.items[i].minute = minute;
    store_save();
    return true;
}

bool alarm_set_track(int id, int track_id)
{
    int i = find_idx(id);
    if (i < 0) return false;
    g.items[i].track_id = track_id;
    store_save();
    return true;
}

void alarm_clear_all(void)
{
    g.count = 0;
    store_save();
}

int alarm_count(void)
{
    return g.count;
}

const alarm_t *alarm_get(int idx)
{
    if (idx < 0 || idx >= g.count) return NULL;
    return &g.items[idx];
}

// ----------------------------- Часы -----------------------------
void alarm_set_time_from_epoch(long long epoch_seconds)
{
    struct timeval tv = { .tv_sec = (time_t)epoch_seconds, .tv_usec = 0 };
    settimeofday(&tv, NULL);
    s_synced = true;
}

bool alarm_time_synced(void)
{
    return s_synced;
}

void alarm_get_clock(int *hour, int *minute, int *second)
{
    time_t now = time(NULL);
    struct tm tmv;
    localtime_r(&now, &tmv);
    if (hour)   *hour   = tmv.tm_hour;
    if (minute) *minute = tmv.tm_min;
    if (second) *second = tmv.tm_sec;
}

// ----------------------------- Звон -----------------------------
void alarm_stop(void)
{
    s_ringing = false;
}

bool alarm_is_ringing(void)
{
    return s_ringing;
}

int alarm_get_ring_track(void)
{
    return s_ring_track;
}

void alarm_trigger_test(void)
{
    s_test = true;
}

// Начать звон: сам звук играет главный цикл (единый владелец бузера).
static void start_ring(int track_id)
{
    s_ring_track = track_id;
    s_ring_start = esp_timer_get_time();
    s_ringing = true;
}

static void alarm_task(void *arg)
{
    (void)arg;
    int  last_min = -1;
    bool fired[ALARM_MAX];
    memset(fired, 0, sizeof(fired));

    for (;;) {
        if (s_test) {
            s_test = false;
            int fallback = g.count > 0 ? g.items[0].track_id : -1;
            start_ring(fallback);
        }

        if (s_synced && !s_ringing) {
            time_t now = time(NULL);
            struct tm tmv;
            localtime_r(&now, &tmv);
            int now_min = tmv.tm_hour * 60 + tmv.tm_min;
            if (now_min != last_min) {
                memset(fired, 0, sizeof(fired));
                last_min = now_min;
            }
            for (int i = 0; i < g.count; i++) {
                const alarm_t *a = &g.items[i];
                if (a->enabled && a->hour * 60 + a->minute == now_min && !fired[i]) {
                    fired[i] = true;
                    ESP_LOGI(TAG, "будильник %02d:%02d -> трек %d", a->hour, a->minute, a->track_id);
                    start_ring(a->track_id);
                    break;
                }
            }
        }

        // Страховка: звон не длится бесконечно
        if (s_ringing && (esp_timer_get_time() - s_ring_start) > (int64_t)RING_MAX_MS * 1000) {
            s_ringing = false;
        }

        vTaskDelay(pdMS_TO_TICKS(200));
    }
}

void alarm_start_task(void)
{
    xTaskCreate(alarm_task, "alarm", 4096, NULL, 4, &s_task);
}
