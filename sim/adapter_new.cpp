#include "adapter.h"
#include "Scale.h"
#include "FlowRate.h"
#include "Brew.h"
#include "WebServer.h"

extern Scale scale;
extern FlowRate flowRate;
extern Brew brew;

void setupWebServer(Scale&, FlowRate&, BluetoothScale&, Display&, BatteryMonitor&, SmbComms&, PowerManager&, Brew&) {}

float fw_weight() { return scale.getCurrentWeight(); }
float fw_flow() { return flowRate.getFlowRate(); }
double fw_timer() { return brew.seconds(); }
bool fw_timer_running() { return brew.running(); }

// The same calls the web and Bluetooth handlers make.
void fw_web_start() { brew.request(Brew::REQ_START_PUMP); }
void fw_web_stop() { brew.request(Brew::REQ_STOP); }
void fw_web_tare() { brew.request(Brew::REQ_TARE); }
void fw_ble_start() { brew.request(Brew::REQ_START); }
void fw_calibrate(float known) { scale.calibrate(known); }

float fw_dose() { return NAN; }
float fw_target() { return NAN; }
float fw_ratio() { return NAN; }
bool fw_cue() { return false; }
double fw_first_drop() { return NAN; }
int fw_shot_count() { return 0; }
bool fw_summary() { return false; }
void fw_set(const char*, float) {}
void fw_pair_smb() {}
