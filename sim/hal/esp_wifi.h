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
typedef enum { WIFI_PS_NONE, WIFI_PS_MIN_MODEM, WIFI_PS_MAX_MODEM } wifi_ps_type_t;
typedef union { struct { uint16_t beacon_interval; } ap; struct { uint8_t ssid[32]; } sta; } wifi_config_t;
inline esp_err_t esp_wifi_get_config(wifi_interface_t, wifi_config_t* c) { c->ap.beacon_interval = 100; return ESP_OK; }
inline esp_err_t esp_wifi_set_config(wifi_interface_t, wifi_config_t*) { return ESP_OK; }
inline esp_err_t esp_wifi_set_max_tx_power(int8_t) { return ESP_OK; }
inline esp_err_t esp_wifi_set_ps(wifi_ps_type_t) { return ESP_OK; }
inline esp_err_t esp_wifi_start() { return ESP_OK; }
inline esp_err_t esp_wifi_stop() { return ESP_OK; }
