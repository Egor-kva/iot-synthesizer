#pragma once

#include <stdint.h>
#include <stdbool.h>

// Снимок текущей записи синтезатора (индексы нот 0..6).
// Возвращает число скопированных нот.
int synth_record_snapshot(uint8_t *out, int max_notes);

// Сколько нот сейчас в буфере записи.
int synth_record_len(void);

// Текущая громкость (заполнение ШИМ 0..8191), снятая с потенциометра.
uint32_t synth_get_duty(void);

// Проиграть ноту с клиента: note 0..NUM_NOTES-1, -1 = стоп.
void synth_note_on(int note);

// Управление записью из веб-интерфейса.
void synth_set_recording(bool on);
bool synth_get_recording(void);
void synth_clear_record(void);
