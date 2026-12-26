#include "adapter.h"
#include "Scale.h"
#include "FlowRate.h"
#include "Display.h"
#include "SmbComms.h"
#include "PowerManager.h"
#include "WebServer.h"

extern Scale scale;
extern FlowRate flowRate;
extern Display oledDisplay;
extern SmbComms smbComms;

void setupWebServer(Scale&, FlowRate&, BluetoothScale&, Display&, BatteryMonitor&, SmbComms&, PowerManager&) {}

float fw_weight() { return scale.getCurrentWeight(); }
float fw_flow() { return flowRate.getFlowRate(); }
double fw_timer() { return oledDisplay.getTimerSeconds(); }
bool fw_timer_running() { return oledDisplay.isTimerRunning(); }

// Same statements as the stock /api handlers and BluetoothScale::handleTimerCommand.
void fw_web_start() { oledDisplay.startTimer(); smbComms.sendRelayOn(); }
void fw_web_stop() { oledDisplay.stopTimer(); smbComms.sendRelayOff(); }
void fw_web_tare() { scale.tare(20); oledDisplay.resetTimer(); flowRate.resetTimerAveraging(); }
void fw_ble_start() { oledDisplay.startTimer(); }
void fw_ble_stop() { oledDisplay.stopTimer(); }
void fw_ble_reset() { oledDisplay.resetTimer(); }
void fw_calibrate(float known) {
    long raw = scale.getRawValue();
    if (known > 0 && raw != 0) scale.set_scale((float)raw / known);
}

float fw_dose() { return NAN; }
float fw_target() { return NAN; }
float fw_ratio() { return NAN; }
bool fw_cue() { return false; }
double fw_first_drop() { return NAN; }
double fw_drop_uncertainty() { return NAN; }
float fw_jitter() { return NAN; }
int fw_shot_count() { return 0; }
bool fw_summary() { return false; }
void fw_set(const char*, float) {}
int fw_phase() { return -1; }
float fw_yield() { return NAN; }
int fw_flags() { return -1; }
void fw_mark_pump(bool) {}
int fw_cal_state() { return -1; }
long fw_commands_lost() { return -1; }
void fw_pair_smb() {}
float fw_shown_weight() { return NAN; }
int fw_shown_decimals() { return -1; }
bool fw_overload() { return false; }
bool fw_screen_matches() { return true; }
int fw_upload(const char*, const std::vector<uint8_t>&, std::string&) { return -1; }
int fw_upload_to(const char*, const char*, const std::vector<uint8_t>&, std::string&, size_t) { return -1; }

// The original firmware's web server is not simulated.
#include <string>
bool sim_web_live = false;
void sim_http_line(const std::string&) {}
void sim_events_clients(size_t) {}
void startWebServer() {}
void stopWebServer() {}
bool fw_web(const char*, const char*, const char*, int&, std::string&) { return false; }
