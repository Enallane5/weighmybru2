#pragma once
#include "esp_wifi.h"
// Counts how often the running firmware was marked good, so tests can see when it happens.
extern int sim_firmware_kept;
inline esp_err_t esp_ota_mark_app_valid_cancel_rollback() { sim_firmware_kept++; return ESP_OK; }
