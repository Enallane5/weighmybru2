#pragma once
#include "Arduino.h"
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_ESPNOW_EXIST 0x3069
typedef enum { WIFI_SECOND_CHAN_NONE } wifi_second_chan_t;
typedef enum { WIFI_IF_STA, WIFI_IF_AP } wifi_interface_t;
inline esp_err_t esp_wifi_get_channel(uint8_t* c, wifi_second_chan_t* s) { *c = 1; *s = WIFI_SECOND_CHAN_NONE; return ESP_OK; }
inline const char* esp_err_to_name(esp_err_t) { return "err"; }
