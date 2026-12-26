#include "track.h"
#include "app_config.h"

#include <string.h>
#include <stdio.h>

#include "nvs.h"
#include "esp_log.h"

static const char *TAG = "track";

typedef struct {
    int     count;
    int     next_id;
    track_t items[TRACK_MAX];
} track_store_t;

static track_store_t g;
static volatile int s_play_req = -1;

static void defaults(void)
{
    memset(&g, 0, sizeof(g));
    g.next_id = 1;
}

static void load(void)
{
    nvs_handle_t h;
    if (nvs_open("track", NVS_READONLY, &h) != ESP_OK) {
        defaults();
        return;
    }
    track_store_t tmp;
    size_t sz = sizeof(tmp);
    esp_err_t err = nvs_get_blob(h, "list", &tmp, &sz);
    nvs_close(h);

    if (err == ESP_OK && sz == sizeof(track_store_t)) {
        g = tmp;
        if (g.count < 0) g.count = 0;
        if (g.count > TRACK_MAX) g.count = TRACK_MAX;
        if (g.next_id < 1) g.next_id = 1;
    } else {
        defaults();
    }
}

static void save(void)
{
    nvs_handle_t h;
    if (nvs_open("track", NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    nvs_set_blob(h, "list", &g, sizeof(g));
    nvs_commit(h);
    nvs_close(h);
}

void track_init(void)
{
    load();
    ESP_LOGI(TAG, "загружено треков: %d", g.count);
}

int track_add(const char *name, const uint8_t *notes, int count)
{
    if (g.count >= TRACK_MAX) return -1;
    if (!notes || count <= 0) return -1;
    if (count > TRACK_NOTES_MAX) count = TRACK_NOTES_MAX;

    track_t *t = &g.items[g.count];
    t->id = g.next_id++;

    int j = 0;
    if (name && name[0]) {
        for (int i = 0; name[i] && j < TRACK_NAME_LEN - 1; i++) {
            char c = name[i];
            if (c == '"' || c == '\\') c = '_';
            if ((unsigned char)c < 0x20) continue;
            t->name[j++] = c;
        }
        t->name[j] = '\0';
    }
    if (j == 0) {
        snprintf(t->name, TRACK_NAME_LEN, "Трек %d", t->id);
    }

    t->count = count;
    for (int i = 0; i < count; i++) {
        int n = notes[i];
        if (n < 0) n = 0;
        if (n >= NUM_NOTES) n = NUM_NOTES - 1;
        t->notes[i] = (uint8_t)n;
    }

    g.count++;
    save();
    return t->id;
}

int track_count(void)
{
    return g.count;
}

const track_t *track_get(int idx)
{
    if (idx < 0 || idx >= g.count) return NULL;
    return &g.items[idx];
}

const track_t *track_find(int id)
{
    for (int i = 0; i < g.count; i++) {
        if (g.items[i].id == id) return &g.items[i];
    }
    return NULL;
}

bool track_remove(int id)
{
    for (int i = 0; i < g.count; i++) {
        if (g.items[i].id == id) {
            for (int j = i; j < g.count - 1; j++) {
                g.items[j] = g.items[j + 1];
            }
            g.count--;
            save();
            return true;
        }
    }
    return false;
}

void track_request_play(int id)
{
    s_play_req = id;
}

int track_take_play_request(void)
{
    int id = s_play_req;
    s_play_req = -1;
    return id;
}