#pragma once

#include "driver/gpio.h"     // GPIO_NUM_*

// ================= Wi-Fi точка доступа =================
// ESP32 создаёт собственную сеть, интернет не требуется.
#define AP_SSID      "SmartAlarm"
#define AP_PASS      "alarm12345"   // не короче 8 символов (WPA2)
#define AP_CHANNEL   1
#define AP_MAX_CONN  4

// ================= Железо =================
#define BUZZER_PIN   GPIO_NUM_4
#define LED_BUILTIN  GPIO_NUM_2

#define BTN_REC      GPIO_NUM_15
#define BTN_PLAY     GPIO_NUM_18
#define BTN_CLEAR    GPIO_NUM_19

#define NUM_NOTES    7
#define POT_PIN      ADC_CHANNEL_4   // GPIO32
