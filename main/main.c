#include <stdio.h>
#include <string.h>
#include <stdbool.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_log.h"
#include "nvs_flash.h"

#include "app_config.h"
#include "buzzer.h"
#include "alarm.h"
#include "track.h"
#include "synth.h"
#include "wifi.h"
#include "http_server.h"

static const char *TAG = "main";

// Пины и частоты кнопок-нот (До...Си)
static const int keys[NUM_NOTES] = {
    GPIO_NUM_13, GPIO_NUM_12, GPIO_NUM_14, GPIO_NUM_27, GPIO_NUM_26, GPIO_NUM_25, GPIO_NUM_33
};
static const uint32_t notes[NUM_NOTES] = { 262, 294, 330, 349, 392, 440, 494 };

// Буфер записи
#define MAX_RECORD_LEN 50
static int  record_buffer[MAX_RECORD_LEN];
static volatile int  record_len = 0;
static volatile bool is_recording = false;
static int  last_note = -1;

// Нота, присланная с веб-страницы (0..NUM_NOTES-1, -1 = ничего).
// Имеет приоритет над физическими кнопками.
static volatile int web_note = -1;

static adc_oneshot_unit_handle_t adc_handle;

// Текущая громкость (заполнение ШИМ), снятая с потенциометра.
// Её же использует звонок будильника — регулятор один.
static volatile uint32_t g_duty = 3000;

static void init_gpio(void)
{
    for (int i = 0; i < NUM_NOTES; i++) {
        gpio_set_direction(keys[i], GPIO_MODE_INPUT);
        gpio_set_pull_mode(keys[i], GPIO_PULLUP_ONLY);
    }
    const int btns[] = { BTN_REC, BTN_PLAY, BTN_CLEAR };
    for (int i = 0; i < 3; i++) {
        gpio_set_direction(btns[i], GPIO_MODE_INPUT);
        gpio_set_pull_mode(btns[i], GPIO_PULLUP_ONLY);
    }
    gpio_set_direction(LED_BUILTIN, GPIO_MODE_OUTPUT);
    gpio_set_level(LED_BUILTIN, 0);
}

static void init_adc(void)
{
    adc_oneshot_unit_init_cfg_t init_config = { .unit_id = ADC_UNIT_1 };
    adc_oneshot_new_unit(&init_config, &adc_handle);
    adc_oneshot_chan_cfg_t config = { .bitwidth = ADC_BITWIDTH_DEFAULT, .atten = ADC_ATTEN_DB_12 };
    adc_oneshot_config_channel(adc_handle, POT_PIN, &config);
}

// Прочитать потенциометр -> заполнение ШИМ (0..8191).
static uint32_t read_pot_duty(void)
{
    int pot = 0;
    adc_oneshot_read(adc_handle, POT_PIN, &pot);
    uint32_t v = (uint32_t)((pot * 8191) / 4095);
    if (v > 0 && v < 500) v = 500;
    return v;
}

// Громкость для остальных модулей (будильник звенит на том же уровне).
uint32_t synth_get_duty(void)
{
    return g_duty;
}

static void play_recorded_melody(uint32_t duty)
{
    if (record_len == 0) {
        return;
    }
    printf("Воспроизведение...\n");
    for (int i = 0; i < record_len; i++) {
        if (alarm_is_ringing()) break;   // звонок будильника важнее
        buzzer_set_tone(notes[record_buffer[i]], duty);
        vTaskDelay(300 / portTICK_PERIOD_MS);
        buzzer_stop();
        vTaskDelay(50 / portTICK_PERIOD_MS);
    }
    buzzer_stop();
}

int synth_record_snapshot(uint8_t *out, int max_notes)
{
    int n = record_len;
    if (n > max_notes) n = max_notes;
    for (int i = 0; i < n; i++) {
        out[i] = (uint8_t)record_buffer[i];
    }
    return n;
}

int synth_record_len(void)
{
    return record_len;
}

void synth_note_on(int note)
{
    if (note < -1 || note >= NUM_NOTES) {
        note = -1;
    }
    web_note = note;
}

void synth_set_recording(bool on)
{
    is_recording = on;
    if (on) {
        record_len = 0;   // новая запись — чистим буфер
    }
}

bool synth_get_recording(void)
{
    return is_recording;
}

void synth_clear_record(void)
{
    record_len = 0;
    is_recording = false;
}

static void play_track(const track_t *t, uint32_t duty)
{
    if (!t || t->count == 0) {
        return;
    }
    printf("Проигрывание трека \"%s\" (%d нот)\n", t->name, t->count);
    for (int i = 0; i < t->count; i++) {
        if (alarm_is_ringing()) break;   // звонок будильника важнее
        int n = t->notes[i];
        if (n >= 0 && n < NUM_NOTES) {
            buzzer_set_tone(notes[n], duty);
        } else {
            buzzer_stop();
        }
        vTaskDelay(300 / portTICK_PERIOD_MS);
        buzzer_stop();
        vTaskDelay(50 / portTICK_PERIOD_MS);
    }
    buzzer_stop();
}

// Любая кнопка (ноты, PLAY, CLEAR) останавливает звонок будильника.
static bool any_key_pressed(void)
{
    for (int i = 0; i < NUM_NOTES; i++) {
        if (gpio_get_level(keys[i]) == 0) return true;
    }
    if (gpio_get_level(BTN_CLEAR) == 0) return true;
    if (gpio_get_level(BTN_PLAY) == 0)  return true;
    return false;
}

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    }

    ESP_ERROR_CHECK(buzzer_init());
    init_gpio();
    init_adc();
    alarm_init();
    track_init();

    wifi_ap_init();
    http_server_start();
    alarm_start_task();

    ESP_LOGI(TAG, "=== Умный будильник запущен ===");
    printf("Wi-Fi: %s  ->  http://192.168.4.1/\n", AP_SSID);

    while (1) {
        // Громкость задаёт только потенциометр
        g_duty = read_pot_duty();
        uint32_t duty = g_duty;

        // Идёт звонок будильника: играем выбранный трек, пока не остановят.
        if (alarm_is_ringing()) {
            gpio_set_level(LED_BUILTIN, 1);
            while (alarm_is_ringing()) {
                if (any_key_pressed()) {
                    alarm_stop();
                    printf("Будильник остановлен кнопкой\n");
                    vTaskDelay(300 / portTICK_PERIOD_MS);
                    break;
                }
                g_duty = read_pot_duty();
                const track_t *t = track_find(alarm_get_ring_track());
                if (t && t->count > 0) {
                    for (int i = 0; i < t->count && alarm_is_ringing(); i++) {
                        if (any_key_pressed()) {
                            alarm_stop();
                            break;
                        }
                        int n = t->notes[i];
                        if (n >= 0 && n < NUM_NOTES) {
                            buzzer_set_tone(notes[n], g_duty);
                        } else {
                            buzzer_stop();
                        }
                        vTaskDelay(300 / portTICK_PERIOD_MS);
                        buzzer_stop();
                        vTaskDelay(50 / portTICK_PERIOD_MS);
                    }
                } else {
                    // трек не найден — запасной писк
                    for (int k = 0; k < 3 && alarm_is_ringing(); k++) {
                        buzzer_set_tone(880, g_duty);
                        vTaskDelay(160 / portTICK_PERIOD_MS);
                        buzzer_stop();
                        vTaskDelay(160 / portTICK_PERIOD_MS);
                    }
                }
                buzzer_stop();
                vTaskDelay(300 / portTICK_PERIOD_MS);
            }
            buzzer_stop();
            gpio_set_level(LED_BUILTIN, 0);
            continue;
        }

        // Просьба проиграть сохранённый трек (пришла с веб-страницы)
        int pid = track_take_play_request();
        if (pid >= 0) {
            printf("Проигрывание трека id=%d, duty=%u\n", pid, (unsigned)duty);
            play_track(track_find(pid), duty);
            continue;
        }

        gpio_set_level(LED_BUILTIN, is_recording ? 1 : 0);

        // Кнопка ЗАПИСЬ
        if (gpio_get_level(BTN_REC) == 0) {
            is_recording = !is_recording;
            if (is_recording) {
                record_len = 0;
                printf(">>> РЕЖИМ ЗАПИСИ ВКЛЮЧЕН <<<\n");
            } else {
                printf(">>> РЕЖИМ ЗАПИСИ ВЫКЛЮЧЕН. Записано нот: %d <<<\n", record_len);
            }
            vTaskDelay(300 / portTICK_PERIOD_MS);
            continue;
        }

        // Кнопка ИГРАТЬ
        if (gpio_get_level(BTN_PLAY) == 0) {
            play_recorded_melody(duty);
            vTaskDelay(300 / portTICK_PERIOD_MS);
            continue;
        }

        // Кнопка ОЧИСТИТЬ
        if (gpio_get_level(BTN_CLEAR) == 0) {
            record_len = 0;
            is_recording = false;
            printf("Память очищена.\n");
            vTaskDelay(300 / portTICK_PERIOD_MS);
            continue;
        }

        // Звук: приоритет у веб-клавиатуры, физические кнопки — запасной вариант
        static int prev_web_note = -1;
        int wn = web_note;
        int active = -1;

        if (wn >= 0) {
            active = wn;
            last_note = -1;   // веб-нота не участвует в защите от дублей кнопок
            if (wn != prev_web_note && is_recording && record_len < MAX_RECORD_LEN) {
                record_buffer[record_len++] = wn;
                printf("Записана нота %d (всего: %d)\n", wn + 1, record_len);
            }
            prev_web_note = wn;
        } else {
            prev_web_note = -1;
            for (int i = 0; i < NUM_NOTES; i++) {
                if (gpio_get_level(keys[i]) == 0) {
                    active = i;
                    if (is_recording && record_len < MAX_RECORD_LEN && last_note != i) {
                        record_buffer[record_len++] = i;
                        printf("Записана нота %d (всего: %d)\n", i + 1, record_len);
                        last_note = i;
                    }
                    break;
                }
            }
            if (active < 0) {
                last_note = -1;
            }
        }

        if (active >= 0) {
            buzzer_set_tone(notes[active], duty);
        } else {
            buzzer_stop();
        }

        vTaskDelay(20 / portTICK_PERIOD_MS);
    }
}
