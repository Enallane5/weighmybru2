#pragma once
// What a test needs from a firmware build. NAN / -1 means the build has no such feature.
#include <cmath>

float fw_weight();
float fw_flow();
double fw_timer();
bool fw_timer_running();
void fw_web_start();
void fw_web_stop();
void fw_web_tare();
void fw_ble_start();
void fw_ble_stop();
void fw_ble_reset();
void fw_calibrate(float known);
float fw_dose();
float fw_target();
float fw_ratio();
bool fw_cue();
double fw_first_drop();
int fw_shot_count();
bool fw_summary();
void fw_set(const char* key, float value);
void fw_pair_smb();
