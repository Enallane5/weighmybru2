#include "adapter.h"
#include "Scale.h"
#include "FlowRate.h"
#include "Brew.h"
#include "ShotLog.h"
#include "WebServer.h"

extern Scale scale;
extern FlowRate flowRate;
extern Brew brew;
extern ShotLog shotLog;

float fw_weight() { return scale.getCurrentWeight(); }
float fw_flow() { return flowRate.getFlowRate(); }
double fw_timer() { return brew.seconds(); }
bool fw_timer_running() { return brew.running(); }

// The same calls the web and Bluetooth handlers make.
void fw_web_start() { brew.post(Command::START_PUMP, Command::WEB); }
void fw_web_stop() { brew.post(Command::STOP, Command::WEB); }
void fw_web_tare() { brew.post(Command::TARE, Command::WEB); }
void fw_ble_start() { brew.post(Command::START, Command::BLE); }
void fw_ble_stop() { brew.post(Command::STOP, Command::BLE); }
void fw_ble_reset() { brew.post(Command::RESET, Command::BLE); }
void fw_calibrate(float known) { brew.post(Command::CALIBRATE, Command::WEB, known); }

float fw_dose() { return brew.dose() > 0 ? brew.dose() : NAN; }
float fw_target() { return brew.target(); }
float fw_ratio() { return brew.ratio(); }
bool fw_cue() { return brew.cue(); }
float fw_jitter() { return scale.jitter(); }
double fw_first_drop() { return brew.firstDropSeconds(); }
double fw_drop_uncertainty() { return brew.dropUncertainty(); }
int fw_shot_count() { return shotLog.count(); }
bool fw_summary() { return brew.state() == Brew::DONE; }
void fw_set(const char*, float) {}
int fw_phase() { return brew.phase(); }
float fw_yield() { return brew.phase() == Brew::READY ? brew.summary().yield : brew.yield(); }
int fw_flags() { return brew.shotFlags(); }
void fw_mark_pump(bool on) { brew.post(on ? Command::MARK_PUMP_ON : Command::MARK_PUMP_OFF, Command::WEB); }
int fw_cal_state() { return scale.calState(); }
long fw_commands_lost() { return brew.status().commandsLost; }
void fw_pair_smb() {}

#include "Display.h"
#include "world.h"
extern Display oledDisplay;
bool fw_screen_matches() { return memcmp(oledDisplay.buffer(), W.frame.data(), 512) == 0; }
float fw_shown_weight() { return oledDisplay.shownWeight(); }
int fw_shown_decimals() { return oledDisplay.shownDecimals(); }
bool fw_overload() { return scale.overloaded(); }

#include <ESPAsyncWebServer.h>
bool sim_http(const std::string&, const std::string&, const std::string&, const std::string&, AsyncWebServerResponse&);
int fw_upload_to(const char* path, const char* query, const std::vector<uint8_t>& file, std::string& reply,
                 size_t stopAt) {
    AsyncWebServerResponse r;
    if (!sim_http_upload(path, query, file, r, stopAt)) return -1;
    if (stopAt < file.size()) return 0;
    reply = r.body.c_str();
    return r.code;
}
int fw_upload(const char* query, const std::vector<uint8_t>& file, std::string& reply) {
    AsyncWebServerResponse r;
    if (!sim_http_upload("/api/update", query, file, r)) return -1;
    reply = r.body.c_str();
    return r.code;
}

bool fw_web(const char* method, const char* path, const char* body, int& code, std::string& reply) {
    AsyncWebServerResponse r;
    std::string url = path, query;
    if (size_t q = url.find('?'); q != std::string::npos) {
        query = url.substr(q + 1);
        url.resize(q);
    }
    if (!sim_http(method, url, query, body, r)) return false;
    code = r.code;
    reply = r.body.c_str();
    return true;
}
