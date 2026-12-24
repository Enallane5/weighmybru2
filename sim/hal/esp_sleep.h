#pragma once
#include "Arduino.h"
typedef int gpio_num_t;
typedef enum { ESP_SLEEP_WAKEUP_UNDEFINED, ESP_SLEEP_WAKEUP_ALL, ESP_SLEEP_WAKEUP_EXT0, ESP_SLEEP_WAKEUP_EXT1, ESP_SLEEP_WAKEUP_TIMER, ESP_SLEEP_WAKEUP_TOUCHPAD } esp_sleep_wakeup_cause_t;
inline int esp_sleep_enable_ext0_wakeup(gpio_num_t, int) { return 0; }
#define ESP_EXT1_WAKEUP_ANY_HIGH 1
inline int esp_sleep_enable_ext1_wakeup(uint64_t, int) { return 0; }
inline esp_sleep_wakeup_cause_t esp_sleep_get_wakeup_cause() { return ESP_SLEEP_WAKEUP_UNDEFINED; }
void esp_deep_sleep_start();
