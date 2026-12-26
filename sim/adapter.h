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
float fw_jitter();
double fw_first_drop();
double fw_drop_uncertainty();  // s, as the firmware rates its own first-drop time
int fw_shot_count();
bool fw_summary();
void fw_set(const char* key, float value);
void fw_pair_smb();
// The shot as the firmware sees it; -1 / NAN where the build has no such thing.
int fw_phase();            // 0 ready, 1 waiting for drops, 2 extracting, 3 settling, 4 complete, 5 aborted
float fw_yield();          // the shot's yield: final once complete
int fw_flags();
void fw_mark_pump(bool on);
int fw_cal_state();        // 0 none, 1 running, 2 done, 3 unsteady, 4 bad weight, 5 cancelled
long fw_commands_lost();
// What the OLED shows; NAN / -1 / false where the firmware has no such thing.
float fw_shown_weight();
int fw_shown_decimals();
bool fw_overload();
bool fw_screen_matches();
#include <vector>
#include <cstdint>
#include <string>
// Posts a file to the update route; reply code, or -1 where the firmware has no such route.
int fw_upload(const char* query, const std::vector<uint8_t>& file, std::string& reply);
// Any upload route; with stopAt the transfer stops there and never finishes. 0 when left hanging.
int fw_upload_to(const char* path, const char* query, const std::vector<uint8_t>& file, std::string& reply,
                 size_t stopAt = SIZE_MAX);   // the OLED holds exactly what the firmware drew
#include <string>
// A request through the firmware's web handlers; false when the build has none.
bool fw_web(const char* method, const char* path, const char* body, int& code, std::string& reply);
