#pragma once

#include <stdbool.h>

#define ALARM_MAX 16

typedef struct {
    int  id;
    int  hour;       // 0..23
    int  minute;     // 0..59
    bool enabled;
    int  track_id;   // id трека, которым будить (-1 = запасной писк)
} alarm_t;

// Загрузить будильники из NVS.
void alarm_init(void);

// CRUD
int  alarm_add(int hour, int minute, int track_id);   // возвращает id или -1
bool alarm_remove(int id);
bool alarm_set_enabled(int id, bool enabled);
bool alarm_set_time(int id, int hour, int minute);
bool alarm_set_track(int id, int track_id);
void alarm_clear_all(void);

int  alarm_count(void);
const alarm_t *alarm_get(int idx);

// Часы
void alarm_set_time_from_epoch(long long epoch_seconds);
bool alarm_time_synced(void);
void alarm_get_clock(int *hour, int *minute, int *second);

// Звон
void alarm_trigger_test(void);
int  alarm_get_ring_track(void);   // какой трек играть (-1 = запасной писк)
void alarm_stop(void);
bool alarm_is_ringing(void);

// Запустить фоновую задачу планировщика.
void alarm_start_task(void);
