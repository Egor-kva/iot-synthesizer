#pragma once

#include <stdbool.h>
#include <stdint.h>

#define TRACK_MAX        16
#define TRACK_NAME_LEN   24
#define TRACK_NOTES_MAX  128

typedef struct {
    int     id;
    char    name[TRACK_NAME_LEN];
    int     count;
    uint8_t notes[TRACK_NOTES_MAX];   // индексы нот (0..NUM_NOTES-1)
} track_t;

// Загрузить треки из NVS.
void track_init(void);

// Добавить трек. name может быть NULL (имя сгенерируется). Возвращает id или -1.
int  track_add(const char *name, const uint8_t *notes, int count);
bool track_remove(int id);

int  track_count(void);
const track_t *track_get(int idx);
const track_t *track_find(int id);

// Просьба проиграть трек — обрабатывается в главном цикле.
void track_request_play(int id);
int  track_take_play_request(void);