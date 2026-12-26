#pragma once

#include <stdint.h>
#include "esp_err.h"

// Инициализация ШИМ-канала бузера.
esp_err_t buzzer_init(void);

// Задать тон: частота (Гц) и заполнение ШИМ (0..8191). duty = 0 -> тишина.
void buzzer_set_tone(uint32_t freq_hz, uint32_t duty);

// Заглушить бузер.
void buzzer_stop(void);
