// Runs one test against the firmware linked into this binary.
// usage: wmbsim <test> [--sps 10|80] [--seed n] [--trace file.csv] [--frames dir]
#include "world.h"
#include "adapter.h"
#include "bench.h"
#include "trace_file.h"
#include <Arduino.h>
#include <Preferences.h>
#include <WiFi.h>
#include <Update.h>
#include "WiFiManager.h"
#include <map>
#include <fstream>
#include <string>
#include <stdexcept>
#include <filesystem>
#include <thread>
#include <mutex>
#include <chrono>
#include <deque>
#include <iostream>
#include <sstream>

void setup();
void loop();

static FILE* traceFile = nullptr;
static std::string framesDir;
static double nextTrace = 0;
static double maxGap = 0;
static unsigned long loops = 0;
static std::function<void()> hook;
static std::function<void()> probe;   // watches alongside a test's own hook

static const int PAD_TARE = 4;
static const int PAD_TIMER = 3;

static void tap(int pin, double s = 0.15) { W.padUntil[pin] = W.t + s; }
static void hold(int pin, double s) { W.padUntil[pin] = W.t + s; }

static void loopOnce() {
    double t0 = W.t;
    loop();
    loops++;
    maxGap = std::max(maxGap, W.t - t0);
    if (hook) hook();
    if (probe) probe();
    if (traceFile && W.t >= nextTrace) {
        nextTrace = W.t + 0.02;
        fprintf(traceFile, "%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%d,%d,%.3f\n", W.t, W.truth(), fw_weight(), W.flow + W.pourRate,
                fw_flow(), fw_timer(), fw_timer_running() ? 1 : 0, fw_cue() ? 1 : 0, (double)fw_target());
    }
}

static void run(double s) {
    double end = W.t + s;
    while (W.t < end) loopOnce();
}

static void runUntil(const std::function<bool()>& f, double timeout) {
    double end = W.t + timeout;
    while (W.t < end && !f()) loopOnce();
}

static void saveFrame(const char* name) {
    if (framesDir.empty()) return;
    std::filesystem::create_directories(framesDir);
    std::string p = framesDir + "/" + name + ".pbm";
    FILE* f = fopen(p.c_str(), "wb");
    fprintf(f, "P1\n128 32\n");
    for (int y = 0; y < 32; y++) {
        for (int x = 0; x < 128; x++) fputs(W.frame[x + (y / 8) * 128] & (1 << (y & 7)) ? "1 " : "0 ", f);
        fputc('\n', f);
    }
    fclose(f);
}

static void pairSmb() {
    Preferences p;
    p.begin("smb", false);
    uint8_t mac[6] = {0xA0, 0xB7, 0x65, 0x11, 0x22, 0x33};
    p.putBool("paired", true);
    p.putBytes("smb_mac", mac, 6);
    p.putFloat("setpoint", 36.0f);
    p.end();
}

static int countRx(uint8_t type) {
    int n = 0;
    for (auto& e : W.smbRx) n += e.second == type;
    return n;
}

static void boot() {
    setup();
    run(2.0);
}

// Put a cup down and tare with the pad, the normal way.
static void cupAndTare(double cup = 95) {
    W.cup = cup;
    W.liquid = 0;
    run(1.5);
    tap(PAD_TARE);
    run(4.0);
}

enum StartMode { PRESS, AUTO, WEB };
enum StopMode { BY_CUE, BY_DISPLAY, BY_RELAY, AT_TIME };

struct ShotResult {
    double finalTruth = 0, timerShown = 0, timerStartAbs = NAN, firstDropTrue = 0, pumpStart = 0, pumpStop = 0,
           flowEnd = 0, fwFirstDrop = NAN, fwDropErr = NAN, fwDisplayFinal = 0;
};

static ShotResult pullShot(const ShotProfile& prof, StartMode start, StopMode stop, double target,
                           double reaction = 0.35, double stopAt = 30) {
    W.shot = prof;
    ShotResult r;
    W.machineSwitch = true;
    if (start == PRESS) tap(PAD_TIMER);
    if (start == WEB) fw_web_start();
    double t0 = W.t;
    double switchOffAt = -1;
    bool decided = false;
    hook = [&]() {
        if (switchOffAt < 0 && !decided) {
            bool go = false;
            if (stop == BY_CUE) go = std::isnan((float)fw_target()) ? fw_weight() >= target : fw_cue();
            if (stop == BY_DISPLAY) go = fw_weight() >= target;
            if (stop == AT_TIME) go = W.t - t0 >= stopAt;
            if (stop == BY_RELAY) go = false;
            if (go) { switchOffAt = W.t + reaction; decided = true; }
        }
        if (switchOffAt > 0 && W.t >= switchOffAt) { W.machineSwitch = false; switchOffAt = -2; }
        if (fw_timer_running() && std::isnan(r.timerStartAbs)) r.timerStartAbs = W.t - fw_timer();
    };
    runUntil([&]() { return !W.pumpOn() && W.t - t0 > 1; }, 90);
    if (stop == BY_RELAY) W.machineSwitch = false;
    run(9.0);
    hook = nullptr;
    r.finalTruth = W.liquid;
    r.timerShown = fw_timer();
    r.firstDropTrue = W.firstDrop;
    r.pumpStart = W.pumpStart;
    r.pumpStop = W.pumpStop;
    r.flowEnd = W.flowEnd;
    r.fwFirstDrop = fw_first_drop();
    r.fwDropErr = fw_drop_uncertainty();
    r.fwDisplayFinal = fw_weight();
    return r;
}

static ShotProfile profile(std::mt19937& rng, bool gusher = false) {
    std::uniform_real_distribution<double> u(0, 1);
    ShotProfile p;
    p.fill = gusher ? 2.5 + u(rng) : 5 + 3 * u(rng);
    p.peak = gusher ? 4.0 + u(rng) : 1.5 + 0.9 * u(rng);
    p.ramp = 1.0 + u(rng);
    p.slope = 0.005 + 0.015 * u(rng);
    p.dripTau = 0.8 + 0.2 * u(rng);
    return p;
}

// One shot's first-drop time is plainly wrong only when it is neither close nor within two and a half times
// the band the firmware gave; how good the times are overall is first_drop_accuracy's job.
static std::string urlEncode(const std::string& s) {
    std::string o;
    char b[4];
    for (unsigned char c : s) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.') o += c;
        else { snprintf(b, sizeof b, "%%%02X", c); o += b; }
    }
    return o;
}

static double jsonNum(const std::string& s, const char* key) {
    size_t at = s.find(std::string("\"") + key + "\":");
    if (at == std::string::npos) return NAN;
    const char* p = s.c_str() + at + strlen(key) + 3;
    return strncmp(p, "null", 4) == 0 ? NAN : atof(p);
}

// A recorded trace played through the firmware: the readings come from the recording, and the timer is
// started, stopped and marked when the recording says the barista did, with a pad press so the firmware
// knows a finger is on the platform (its weight is already in the readings). Anything the firmware
// decided for itself it decides again.
struct Replayed { double firstDrop = NAN, yield = NAN, seconds = NAN; int flags = 0; bool shot = false; };
static Replayed replayTrace(const TraceFile& tf) {
    // The recording's zero while the scale starts and tares, however long that takes.
    auto hold = [&](double secs) {
        W.replay.clear();
        for (double s = 0; s < secs; s += 1.0 / tf.h.sps) W.replay.push_back({s, tf.h.offset});
        W.replayPos = 0;
        W.replayT0 = W.t;
    };
    W.cup = W.liquid = W.extra = 0;
    W.machineSwitch = false;
    hold(120);
    boot();
    int code;
    std::string reply;
    char body[64];
    snprintf(body, sizeof body, "calibrationfactor=%.4f", tf.h.calFactor);
    fw_web("POST", "/api/set-calibrationfactor", body, code, reply);
    run(1);
    const double lead = 2.0;
    hold(lead);
    for (const auto& s : tf.samples) W.replay.push_back({lead + s.ms / 1000.0, s.raw});
    std::vector<std::pair<double, int>> acts;   // 1 start, 2 stop, 3 pump on, 4 pump off
    double shot0 = W.replayT0 + lead + tf.h.shotStartMs / 1000.0;
    for (const auto& e : tf.events) {
        double at = shot0 + e.ms / 1000.0;
        if (e.type == 1 && e.source == 1) acts.push_back({at, 1});
        if (e.type == 7 && e.source == 1) acts.push_back({at, 2});
        if (e.type == 2 && e.source == 2) acts.push_back({at, 3});
        if (e.type == 6 && e.source == 2) acts.push_back({at, 4});
    }
    int before = fw_shot_count();
    double end = W.replayT0 + W.replay.back().first;
    size_t next = 0;
    Replayed out;
    hook = [&]() {
        while (next < acts.size() && W.t >= acts[next].first) {
            int a = acts[next++].second;
            if (a == 1 || a == 2) tap(PAD_TIMER);
            if (a == 3 || a == 4) fw_mark_pump(a == 3);
        }
        if (fw_phase() > 0) out.flags = fw_flags();
    };
    runUntil([&]() { return W.t >= end; }, end - W.t + 1);
    run(1);
    hook = nullptr;
    W.replay.clear();
    out.shot = fw_shot_count() > before;
    if (out.shot) {   // as saved, the same way the recorded shot's figures are read
        std::string list;
        fw_web("GET", "/api/shots", "", code, list);
        out.yield = jsonNum(list, "yield");
        out.firstDrop = jsonNum(list, "first_drop");
        out.seconds = jsonNum(list, "seconds");
    }
    return out;
}

static bool dropOk(double err, double limit, double reported) {
    if (std::isnan(err)) return false;
    return std::fabs(err) < limit || (reported <= 0.8 && std::fabs(err) <= 2.5 * reported);
}

std::map<std::string, Test>& benchTests() {
    static std::map<std::string, Test> t;
    return t;
}

static std::map<std::string, Test> tests() {
    std::map<std::string, Test> T;

    T["sample_rate"] = [](Result& r) {
        boot();
        unsigned long c0 = W.conversions, k0 = W.taken;
        run(10);
        double conv = W.conversions - c0, used = W.taken - k0;
        r.m["hx711_per_s"] = conv / 10;
        r.m["used_per_s"] = used / 10;
        r.check(used >= 0.9 * conv, "firmware skips HX711 samples");
    };

    T["flow_step"] = [](Result& r) {
        boot();
        cupAndTare();
        W.pourRate = 2.0;
        double t0 = W.t, reach = -1;
        hook = [&]() { if (reach < 0 && fw_flow() >= 1.8f) reach = W.t - t0; };
        run(6);
        double se = 0; int n = 0;
        hook = [&]() { double e = fw_flow() - 2.0; se += e * e; n++; };
        run(6);
        hook = nullptr;
        W.pourRate = 0;
        r.m["t90_s"] = reach;
        r.m["steady_rms_gps"] = std::sqrt(se / std::max(n, 1));
        double limit = W.sps >= 80 ? 0.8 : 1.2;
        r.check(reach > 0 && reach <= limit, "flow takes too long to reach 90%");
        r.check(r.m["steady_rms_gps"] <= 0.15, "steady flow too noisy");
    };

    T["tare_blocking"] = [](Result& r) {
        boot();
        W.cup = 95;
        run(1.5);
        maxGap = 0;
        tap(PAD_TARE);
        run(4);
        r.m["pad_max_gap_ms"] = maxGap * 1000;
        r.m["after_pad_tare_g"] = fw_weight();
        W.cup = 150;
        run(1.5);
        maxGap = 0;
        fw_web_tare();
        run(3);
        r.m["web_max_gap_ms"] = maxGap * 1000;
        r.m["after_web_tare_g"] = fw_weight();
        r.check(r.m["pad_max_gap_ms"] < 60 && r.m["web_max_gap_ms"] < 60, "tare freezes the main loop");
        r.check(std::fabs(fw_weight()) < 0.05, "tare not accurate");
    };

    // Home WiFi drops in the middle of a shot: the scale must keep reading.
    T["wifi_drop"] = [](Result& r) {
        saveWiFiCredentials("HomeWiFi", "espresso1");
        boot();
        r.check(WiFi.settledStatus() == WL_CONNECTED, "did not join the saved network at boot");
        cupAndTare();
        W.shot = ShotProfile();
        W.machineSwitch = true;
        run(4);
        maxGap = 0;
        WiFi.setRouter(false);
        run(30);
        r.m["shot_max_gap_ms"] = maxGap * 1000;
        W.machineSwitch = false;
        WiFi.setRouter(true);
        run(20);
        r.m["back_on_wifi"] = WiFi.settledStatus() == WL_CONNECTED;
        WiFi.setRouter(false);
        run(60);
        r.m["hotspot_after_long_outage"] = (WiFi.getMode() & WIFI_AP) != 0;
        r.check(r.m["shot_max_gap_ms"] < 60, "a WiFi drop froze the scale");
        r.check(r.m["back_on_wifi"] == 1, "did not reconnect when the router came back");
        r.check(r.m["hotspot_after_long_outage"] == 1, "no hotspot after a long outage");
    };

    // Joining a network from the settings page, wrong password first.
    T["wifi_join"] = [](Result& r) {
        boot();
        int code = 0;
        std::string reply;
        auto ask = [&](const char* m, const char* path, const char* body) {
            double t0 = W.t;
            if (!fw_web(m, path, body, code, reply)) return -1.0;
            return (W.t - t0) * 1000;
        };
        auto waitJoin = [&]() {
            for (int i = 0; i < 40; i++) {
                run(0.5);
                ask("GET", "/api/wifi-status", "");
                if (reply.find("\"join\":\"connecting\"") == std::string::npos) break;
            }
        };
        maxGap = 0;
        double ms = ask("POST", "/api/wifi-creds", "ssid=Kitchen-5G&password=wrongpass");
        if (ms < 0) { r.check(false, "this build has no web server"); return; }
        r.m["handler_ms"] = ms;
        waitJoin();
        r.m["wrong_password_reported"] = reply.find("wrong password") != std::string::npos;
        r.m["hotspot_kept"] = (WiFi.getMode() & WIFI_AP) != 0;
        ms = ask("POST", "/api/wifi-creds", "ssid=HomeWiFi&password=espresso1");
        r.m["handler_ms"] = std::max(r.m["handler_ms"], ms);
        waitJoin();
        r.m["joined"] = reply.find("\"join\":\"connected\"") != std::string::npos;
        r.m["hotspot_during"] = (WiFi.getMode() & WIFI_AP) != 0;
        run(20);
        r.m["hotspot_after"] = (WiFi.getMode() & WIFI_AP) != 0;
        r.m["loop_max_gap_ms"] = maxGap * 1000;
        r.check(r.m["handler_ms"] < 100, "the web request waits for the router");
        r.check(r.m["loop_max_gap_ms"] < 60, "joining froze the scale");
        r.check(r.m["wrong_password_reported"] == 1 && r.m["hotspot_kept"] == 1, "wrong password not handled");
        r.check(r.m["joined"] == 1 && r.m["hotspot_during"] == 1 && r.m["hotspot_after"] == 0, "join did not finish as expected");
    };

    T["wifi_scan"] = [](Result& r) {
        boot();
        int code = 0;
        std::string reply;
        maxGap = 0;
        double t0 = W.t;
        if (!fw_web("GET", "/api/wifi-scan", "", code, reply)) { r.check(false, "this build has no web server"); return; }
        r.m["handler_ms"] = (W.t - t0) * 1000;
        r.m["first_code"] = code;
        for (int i = 0; i < 20 && code != 200; i++) {
            run(0.7);
            fw_web("GET", "/api/wifi-scan", "", code, reply);
        }
        r.m["networks_found"] = reply.find("HomeWiFi") != std::string::npos;
        r.m["loop_max_gap_ms"] = maxGap * 1000;
        r.check(r.m["handler_ms"] < 100 && r.m["first_code"] == 202, "the scan holds the web server");
        r.check(r.m["networks_found"] == 1 && r.m["loop_max_gap_ms"] < 60, "scan results missing");
    };

    T["auto_tare"] = [](Result& r) {
        boot();
        W.cup = 95;
        run(3);
        r.m["after_cup_down"] = fw_weight();
        W.shot = ShotProfile();
        W.machineSwitch = true;
        run(12);
        r.m["mid_shot"] = fw_weight();
        W.machineSwitch = false;
        run(10);
        W.cup = 0; W.liquid = 0;
        run(3);
        for (int i = 1; i <= 30; i++) {  // beans poured straight onto the platform
            W.extra = 30.0 * i / 30;
            run(0.2);
        }
        run(3);
        r.m["slow_fill"] = fw_weight();
        r.check(std::fabs(r.m["after_cup_down"]) < 0.2, "cup not tared when set down");
        r.check(r.m["mid_shot"] > 5, "tared during the shot");
        r.check(std::fabs(r.m["slow_fill"] - 30) < 0.3, "tared something being weighed");
    };

    T["zero_track"] = [](Result& r) {
        boot();
        run(3);
        W.driftPerMin = 0.3;
        run(300);
        r.m["empty_after_5min"] = fw_weight();
        W.driftPerMin = 0;
        cupAndTare();
        for (int i = 1; i <= 60; i++) {  // a slow drip into the tared cup, 0.05 g/s
            W.extra = 0.05 * i;
            run(1);
        }
        r.m["slow_drip_kept"] = fw_weight();
        r.check(std::fabs(r.m["empty_after_5min"]) < 0.1, "empty scale drifted away from zero");
        r.check(std::fabs(r.m["slow_drip_kept"] - 3.0) < 0.2, "zero tracking ate a slow drip");
    };

    T["dosing_cup"] = [](Result& r) {
        boot();
        W.cup = 40;
        run(1.5);
        tap(PAD_TARE);
        run(4);
        W.extra = 18.0;
        run(3);
        tap(PAD_TARE);  // the usual way: tare the cup, add beans, tare again
        run(4);
        W.cup = 0; W.extra = 0;
        run(3);
        int code; std::string reply;
        fw_web("POST", "/api/brew", "dose=0", code, reply);
        W.cup = 40;  // next morning: the same cup goes down, beans go in
        run(3);
        for (int i = 1; i <= 20; i++) {
            W.extra = 18.4 * i / 20;
            run(0.2);
        }
        run(4);
        r.m["dose"] = fw_dose();
        r.m["timer_running"] = fw_timer_running();
        r.check(std::fabs(r.m["dose"] - 18.4) < 0.15, "dose not taken from the dosing cup");
        r.check(r.m["timer_running"] == 0, "beans going in started the timer");
    };

    // A reading sitting on a rounding edge must not flip the last digit.
    T["oled_flicker"] = [](Result& r) {
        boot();
        cupAndTare();
        W.extra = 18.05;
        run(3);
        int flips = 0;
        float last = fw_shown_weight();
        for (int i = 0; i < 200; i++) {
            run(0.05);
            float now = fw_shown_weight();
            if (now != last) flips++;
            last = now;
        }
        r.m["flips_in_10s"] = std::isnan(last) ? -1 : flips;
        r.check(r.m["flips_in_10s"] >= 0 && r.m["flips_in_10s"] <= 1, "last digit flickers");
    };

    T["hundredths"] = [](Result& r) {
        boot();
        int code;
        std::string reply;
        if (!fw_web("POST", "/api/decimal-setting", "decimals=2", code, reply)) { r.check(false, "no decimals setting"); return; }
        cupAndTare();
        W.extra = 18.26;
        run(4);
        r.m["steady_shown"] = fw_shown_weight();
        r.m["steady_decimals"] = fw_shown_decimals();
        r.m["screen_vs_reading"] = std::fabs(fw_shown_weight() - fw_weight());
        {
            int flips = 0;
            float last = fw_shown_weight();
            for (int i = 0; i < 100; i++) {
                run(0.05);
                if (fw_shown_weight() != last) flips++;
                last = fw_shown_weight();
            }
            r.m["hundredths_flips_5s"] = flips;
        }
        W.extra = 0;
        run(3);
        W.shot = ShotProfile();
        W.machineSwitch = true;
        run(12);
        r.m["shot_decimals"] = fw_shown_decimals();
        W.machineSwitch = false;
        fw_web("POST", "/api/decimal-setting", "decimals=1", code, reply);
        run(1);
        r.m["setting_1_decimals"] = fw_shown_decimals();
        r.check(r.m["steady_decimals"] == 2 && r.m["screen_vs_reading"] <= 0.03, "no hundredths when steady");
        r.check(r.m["hundredths_flips_5s"] <= 2, "hundredths flicker");
        r.check(std::fabs(r.m["steady_shown"] - 18.26) < 0.04, "hundredths too far from the true weight");
        r.check(r.m["shot_decimals"] == 1, "hundredths during a shot");
        r.check(r.m["setting_1_decimals"] == 1, "setting ignored");
    };

    T["overload"] = [](Result& r) {
        boot();
        cupAndTare(300);
        W.extra = 150;
        run(2);
        r.m["at_450g"] = fw_overload();
        W.extra = 250;
        run(2);
        r.m["at_550g"] = fw_overload();
        W.extra = 0;
        run(2);
        r.m["back_to_300g"] = fw_overload();
        r.check(r.m["at_450g"] == 0 && r.m["at_550g"] == 1 && r.m["back_to_300g"] == 0, "overload not shown past 500 g");
    };

    T["oled_traffic"] = [](Result& r) {
        boot();
        cupAndTare();
        unsigned long b0 = W.oledBytes;
        double t0 = W.t;
        bool same = true;
        W.shot = ShotProfile();
        W.machineSwitch = true;
        for (int i = 0; i < 300; i++) {
            run(0.05);
            same = same && fw_screen_matches();
        }
        W.machineSwitch = false;
        r.m["bytes_per_s_in_shot"] = (W.oledBytes - b0) / (W.t - t0);
        r.m["screen_matches"] = same;
        r.check(same, "the OLED shows something other than what was drawn");
        r.check(r.m["bytes_per_s_in_shot"] < 3000, "whole frames sent during the shot");
    };

    T["oled_dim"] = [](Result& r) {
        boot();
        run(5);
        r.m["contrast_at_start"] = W.contrast;
        run(40);
        r.m["contrast_idle"] = W.contrast;
        W.cup = 95;
        run(1);
        r.m["contrast_cup_down"] = W.contrast;
        tap(PAD_TARE);
        run(3);
        W.shot = ShotProfile();
        W.machineSwitch = true;
        int lowest = 255;
        for (int i = 0; i < 40; i++) {
            run(1);
            lowest = std::min(lowest, W.contrast);
        }
        W.machineSwitch = false;
        r.m["lowest_in_shot"] = lowest;
        r.check(r.m["contrast_idle"] < r.m["contrast_at_start"], "not dimmed when idle");
        r.check(r.m["contrast_cup_down"] == r.m["contrast_at_start"], "not bright again when used");
        r.check(lowest == r.m["contrast_at_start"], "dimmed during a shot");
    };

    T["wifi_update"] = [](Result& r) {
        boot();
        std::string reply;
        std::vector<uint8_t> firmware(1100000), image(917504, 0xFF), junk(50000, 0x42);
        for (size_t i = 0; i < firmware.size(); i++) firmware[i] = (uint8_t)(i * 31);
        firmware[0] = 0xE9;
        firmware[12] = 9;   // ESP32-S3
        firmware[13] = 0;
        memcpy(image.data() + 8, "littlefs", 8);

        r.m["junk_refused"] = fw_upload("", junk, reply) == 400 && Update.data.empty();
        if (r.m["junk_refused"] < 0) { r.check(false, "no update route"); return; }
        r.m["firmware_as_fs_refused"] = fw_upload("fs=1", firmware, reply) == 400 && Update.data.empty();

        cupAndTare();
        W.shot = ShotProfile();
        W.machineSwitch = true;
        for (int i = 0; i < 40 && !fw_timer_running(); i++) run(0.5);
        r.m["refused_during_shot"] = fw_upload("", firmware, reply) == 400 && reply == "Not during a shot";
        W.machineSwitch = false;
        run(25);
        W.cup = 0; W.liquid = 0;
        run(3);

        int code = fw_upload("", firmware, reply);
        r.m["firmware_written"] = code == 200 && Update.target == U_FLASH && Update.data == firmware;
        bool restarted = false;
        try { run(2); } catch (const std::runtime_error&) { restarted = true; }
        r.m["restarted"] = restarted;
        boot();
        code = fw_upload("fs=1", image, reply);
        r.m["image_written"] = code == 200 && Update.target == U_SPIFFS && Update.data == image;
        r.check(r.m["junk_refused"] == 1 && r.m["firmware_as_fs_refused"] == 1, "wrong file accepted");
        r.check(r.m["refused_during_shot"] == 1, "update allowed during a shot");
        r.check(r.m["firmware_written"] == 1 && r.m["restarted"] == 1, "firmware update failed");
        r.check(r.m["image_written"] == 1, "filesystem update failed");
    };

    // One update at a time; a transfer that stops is given up and the scale brews again.
    T["update_safety"] = [](Result& r) {
        extern int sim_firmware_kept;
        boot();
        std::string reply;
        std::vector<uint8_t> firmware(600000);
        for (size_t i = 0; i < firmware.size(); i++) firmware[i] = (uint8_t)(i * 17);
        firmware[0] = 0xE9;
        firmware[12] = 9;
        firmware[13] = 0;
        std::vector<uint8_t> esp32 = firmware;
        esp32[12] = 0;
        int code = fw_upload("", esp32, reply);
        if (code < 0) { r.check(false, "no update route"); return; }
        r.m["other_chip_refused"] = code == 400 && Update.data.empty();

        r.m["hanging"] = fw_upload_to("/api/update", "", firmware, reply, 300000) == 0;
        run(1);
        r.m["second_refused"] = fw_upload("", firmware, reply) == 409;
        cupAndTare();
        fw_web_start();
        run(1);
        r.m["shot_while_updating"] = fw_timer_running();
        run(20);
        fw_web_start();
        run(1);
        r.m["shot_after_stall"] = fw_timer_running();
        fw_web_stop();
        run(1);
        fw_ble_reset();
        run(1);

        W.batteryV = 3.3;
        run(15);   // the reading is smoothed over several seconds
        r.m["low_battery_refused"] = fw_upload("", firmware, reply) == 400 && reply.find("Battery") != std::string::npos;
        W.batteryV = 3.95;
        run(15);
        code = fw_upload("", firmware, reply);
        r.m["update_after"] = code == 200 && Update.data == firmware;

        r.check(r.m["other_chip_refused"] == 1, "firmware for another chip accepted");
        r.check(r.m["hanging"] == 1 && r.m["second_refused"] == 1, "two updates at once");
        r.check(r.m["shot_while_updating"] == 0, "a shot started while firmware was being written");
        r.check(r.m["shot_after_stall"] == 1, "a stalled update left the scale refusing shots");
        r.check(r.m["low_battery_refused"] == 1, "updated on a nearly flat battery");
        r.check(r.m["update_after"] == 1, "no update after a stalled one");
    };

    // A new firmware is only kept once it has run for a while, or before a deliberate sleep.
    T["firmware_kept"] = [](Result& r) {
        extern int sim_firmware_kept;
        boot();
        sim_firmware_kept = 0;
        boot();
        run(20);
        r.m["kept_at_20s"] = sim_firmware_kept;
        run(15);
        r.m["kept_at_35s"] = sim_firmware_kept;
        sim_firmware_kept = 0;
        boot();
        run(3);
        W.batteryV = 3.05;
        try { run(20); } catch (std::exception&) {}
        r.m["asleep"] = W.asleep;
        r.m["kept_before_sleep"] = sim_firmware_kept;
        r.check(r.m["kept_at_20s"] == 0, "kept before it had run for long");
        r.check(r.m["kept_at_35s"] == 1, "never kept");
        r.check(r.m["asleep"] == 1 && r.m["kept_before_sleep"] == 1, "a sleep would bring the old firmware back");
    };

    // Web page files replaced one at a time keep the saved shots.
    T["web_file_update"] = [](Result& r) {
        std::string root = getenv("SIM_FS") ? getenv("SIM_FS") : "sim_fs";
        boot();
        cupAndTare();
        pullShot(ShotProfile(), PRESS, AT_TIME, 36, 0, 25);
        W.cup = 0; W.liquid = 0;
        run(3);
        int shots = fw_shot_count();
        std::string page = "<!doctype html><p>new page</p>", reply;
        std::vector<uint8_t> body(page.begin(), page.end());
        int code = fw_upload_to("/api/asset", "name=index.html", body, reply);
        if (code < 0) { r.check(false, "no single-file route"); return; }
        std::ifstream f(root + "/index.html", std::ios::binary);
        std::string saved((std::istreambuf_iterator<char>(f)), {});
        r.m["saved"] = code == 200 && saved == page;
        r.m["no_leftover"] = !std::filesystem::exists(root + "/index.html.new");
        int bad = 0;
        for (const char* q : {"name=../shots/00001.bin", "name=shots", "name=run.exe", "name=.hidden.js", ""})
            bad += fw_upload_to("/api/asset", q, body, reply) == 400;
        r.m["bad_names_refused"] = bad;
        std::vector<uint8_t> big(6000, 'x');
        fw_upload_to("/api/asset", "name=app.js", big, reply, 2000);
        r.m["second_refused"] = fw_upload_to("/api/asset", "name=app.css", body, reply) == 409;
        run(20);
        r.m["after_stall"] = fw_upload_to("/api/asset", "name=app.css", body, reply) == 200;
        r.m["shots_kept"] = fw_shot_count() == shots && shots > 0;
        r.check(r.m["saved"] == 1 && r.m["no_leftover"] == 1, "web file not replaced");
        r.check(r.m["bad_names_refused"] == 5, "a file outside the web pages accepted");
        r.check(r.m["second_refused"] == 1 && r.m["after_stall"] == 1, "uploads overlapped or stuck");
        r.check(r.m["shots_kept"] == 1, "saved shots lost");
    };

    T["calibrate"] = [](Result& r) {
        boot();
        int code;
        std::string reply;
        fw_web("POST", "/api/brew", "hold_auto_tare=120", code, reply);  // the page does this while open
        fw_web_tare();
        run(3);
        W.extra = 100;
        run(2);
        maxGap = 0;
        fw_calibrate(100);
        run(4);
        r.m["cal_max_gap_ms"] = maxGap * 1000;
        W.extra = 0;
        run(2);
        fw_web_tare();
        run(3);
        W.extra = 250;
        run(3);
        r.m["read_250g"] = fw_weight();
        r.check(r.m["cal_max_gap_ms"] < 60, "calibration freezes the main loop");
        r.check(std::fabs(fw_weight() - 250) < 0.25, "calibration inaccurate");
    };

    T["timer_shared"] = [](Result& r) {
        boot();
        fw_web_start();
        run(3);
        tap(PAD_TIMER);
        run(1.5);
        double a = fw_timer();
        run(1.0);
        double b = fw_timer();
        r.m["web_then_pad_running"] = fw_timer_running();
        r.check(!fw_timer_running() && a == b, "pad tap after a web start does not stop the timer");
        tap(PAD_TIMER);
        run(1.5);
        tap(PAD_TIMER);
        run(1.5);
        fw_ble_start();
        run(2);
        tap(PAD_TIMER);
        run(1.5);
        r.m["ble_then_pad_running"] = fw_timer_running();
        r.check(!fw_timer_running(), "pad tap after a Bluetooth start does not stop the timer");
    };

    T["relay_auto"] = [](Result& r) {
        pairSmb();
        boot();
        W.smbPresent = false;
        cupAndTare();
        std::mt19937 rng(7);
        pullShot(profile(rng), AUTO, AT_TIME, 36, 0, 25);
        r.m["relay_on_packets"] = countRx(0x10);
        r.check(countRx(0x10) == 0, "automatic start sent RELAY_ON");
    };

    T["relay_sleep"] = [](Result& r) {
        pairSmb();
        boot();
        W.smbPresent = true;
        W.machineSwitch = true;
        tap(PAD_TIMER);
        run(3);
        r.m["relay_on_before_sleep"] = W.relay;
        int offs = countRx(0x11);
        hold(PAD_TIMER, 1.3);
        try { run(10); } catch (std::exception&) {}
        r.m["asleep"] = W.asleep;
        r.m["relay_off_packets"] = countRx(0x11) - offs;
        r.check(W.asleep, "never went to sleep");
        r.check(countRx(0x11) > offs && !W.relay, "went to sleep with the pump relay on");
    };

    T["target_bar"] = [](Result& r) {
        auto barLen = []() { int n = 0; for (int x = 0; x < 128; x++) n += (W.frame[384 + x] & 0x80) != 0; return n; };
        boot();
        cupAndTare();
        r.m["bar_idle"] = barLen();
        W.shot = ShotProfile();
        W.machineSwitch = true;
        tap(PAD_TIMER);
        runUntil([]() { return W.liquid > 18; }, 40);
        run(0.5);
        r.m["shown"] = fw_weight();
        r.m["bar_mid"] = barLen();
        double want = 128 * fw_weight() / 36.0;
        W.machineSwitch = false;
        run(6);
        if (fw_timer_running()) { tap(PAD_TIMER); run(1); }
        tap(PAD_TIMER);
        run(1);
        r.m["bar_reset"] = barLen();
        r.check(r.m["bar_idle"] == 0, "target bar shown before the shot");
        r.check(std::fabs(r.m["bar_mid"] - want) <= 4, "target bar doesn't match the weight");
        r.check(r.m["bar_reset"] == 0, "target bar left on after the timer was reset");
    };

    // A tap to clear a shot that is still settling clears it, and never starts another one, even
    // when lifting the finger dips the platform like a cup coming off.
    T["tap_while_settling"] = [](Result& r) {
        boot();
        int started = 0, cleared = 0;
        std::mt19937 rng(W.rng());
        for (int i = 0; i < 6; i++) {
            cupAndTare();
            W.shot = profile(rng);
            W.machineSwitch = true;
            tap(PAD_TIMER);
            runUntil([]() { return W.liquid > 30; }, 60);
            W.machineSwitch = false;
            runUntil([]() { return fw_phase() == 3; }, 10);
            run(0.3 + 0.2 * i);
            // The finger rocks off the platform before the pad lets go.
            tap(PAD_TIMER, 0.25);
            run(0.1);
            W.extra -= 20;
            run(0.15 + 0.03 * i);
            W.extra += 20;
            run(2);
            started += fw_timer_running() || fw_phase() == 1 || fw_phase() == 2;
            cleared += fw_phase() == 0;
            W.cup = 0; W.liquid = 0;
            run(2);
        }
        r.m["new_shots_started"] = started;
        r.m["cleared"] = cleared;
        r.check(started == 0, "a tap to clear started a new shot");
        r.check(cleared == 6, "a tap didn't clear the settling shot");
    };

    // The finger that starts a shot rocks off the platform and dips it below the empty cup.
    T["start_press_dip"] = [](Result& r) {
        boot();
        int manual = 0, timed = 0;
        std::mt19937 rng(W.rng());
        for (int i = 0; i < 5; i++) {
            cupAndTare();
            W.shot = profile(rng);
            W.machineSwitch = true;
            tap(PAD_TIMER, 0.25);
            run(0.1);
            W.extra -= 20;
            run(0.15 + 0.03 * i);
            W.extra += 20;
            runUntil([]() { return W.liquid > 30; }, 60);
            manual += (fw_flags() & 1) != 0;
            timed += !std::isnan(fw_first_drop());
            W.machineSwitch = false;
            run(8);
            W.cup = 0; W.liquid = 0;
            run(3);
        }
        r.m["kept_manual"] = manual;
        r.m["first_drop_timed"] = timed;
        r.check(manual == 5 && timed == 5, "a dip from the starting finger cancelled the shot");
    };

    // Saved shots and the truth behind them, for the shot measurements to be checked against
    // (sim/metrics_check.py); without METRICS_OUT it only checks that each shot's details are served.
    T["metrics_export"] = [](Result& r) {
        const char* dir = getenv("METRICS_OUT");
        boot();
        std::mt19937 rng(W.rng());
        int served = 0;
        for (int k = 0; k < 8; k++) {
            cupAndTare();
            std::vector<std::pair<double, double>> truth;
            double next = 0;
            probe = [&]() { if (W.t >= next) { truth.push_back({W.t, W.liquid}); next = W.t + 0.1; } };
            ShotResult s = pullShot(profile(rng, k % 4 == 3), PRESS, BY_CUE, 36);
            probe = nullptr;
            W.cup = 0;   // saved once the cup comes off
            W.liquid = 0;
            run(4);
            int code = 0;
            std::string list, csv, info;
            fw_web("GET", "/api/shots", "", code, list);
            size_t at = list.find("\"id\":");
            long id = at == std::string::npos ? 0 : atol(list.c_str() + at + 5);
            bool ok = id && fw_web("GET", ("/api/shot?id=" + std::to_string(id)).c_str(), "", code, csv) && code == 200 &&
                      fw_web("GET", ("/api/shot/info?id=" + std::to_string(id)).c_str(), "", code, info) && code == 200 &&
                      info.find("\"events\":[[") != std::string::npos;
            served += ok;
            if (ok && dir) {
                std::string base = std::string(dir) + "/" + std::to_string(k);
                FILE* f = fopen((base + ".csv").c_str(), "w");
                fputs(csv.c_str(), f); fclose(f);
                f = fopen((base + ".json").c_str(), "w");
                fputs(info.c_str(), f); fclose(f);
                f = fopen((base + ".truth.json").c_str(), "w");
                fprintf(f, "{\"timer0\":%.3f,\"pump_on\":%.3f,\"drop\":%.3f,\"pump_off\":%.3f,\"flow_end\":%.3f,\"curve\":[",
                        s.timerStartAbs, s.pumpStart, s.firstDropTrue, s.pumpStop, s.flowEnd);
                for (size_t i = 0; i < truth.size(); i++) fprintf(f, "%s[%.3f,%.3f]", i ? "," : "", truth[i].first, truth[i].second);
                fputs("]}", f);
                fclose(f);
            }
        }
        r.m["served"] = served;
        r.check(served == 8, "a saved shot's details were not served");
    };

    // A shot recorded on the scale, then played back through a freshly started firmware, comes out the same.
    T["trace_roundtrip"] = [](Result& r) {
        boot();
        cupAndTare();
        int code;
        std::string reply;
        fw_web("POST", "/api/trace", "seconds=90", code, reply);
        r.check(code == 200, "a trace could not be armed");
        fw_web("POST", "/api/trace", "seconds=90", code, reply);
        r.check(code == 409, "a second trace was armed over the first");
        std::string file;
        fw_web("GET", "/api/trace/file", "", code, file);
        r.check(code == 404, "a recording still under way was offered for download");
        run(3);
        std::mt19937 rng(W.rng());
        pullShot(profile(rng), PRESS, BY_CUE, 36);
        W.cup = 0;
        W.liquid = 0;
        run(5);
        std::string list, status;
        fw_web("GET", "/api/shots", "", code, list);
        fw_web("GET", "/api/trace", "", code, status);
        double yield0 = jsonNum(list, "yield"), drop0 = jsonNum(list, "first_drop");
        std::string root = getenv("SIM_FS") ? getenv("SIM_FS") : "sim_fs";
        TraceFile tf;
        bool read = tf.read(root + "/trace.bin");
        r.check(status.find("\"off\"") != std::string::npos && read, "no trace was saved after the shot");
        fw_web("GET", "/api/trace/file", "", code, file);
        r.check(code == 200 && file == "/trace.bin", "the saved trace is not offered for download");
        if (!read) return;
        double secs = tf.samples.empty() ? 0 : tf.samples.back().ms / 1000.0;
        // During the shot, where the platform is still, the filtered weight and the raw reading agree; while it
        // moves the filter lags, and once the cup is off the scale zeros again.
        int off = 0;
        auto grams = [&](size_t i) { return (tf.samples[i].raw - tf.h.offset) / tf.h.calFactor; };
        for (size_t i = 8; i < tf.samples.size(); i++)
            off += (tf.samples[i].flags & 1) && std::fabs(grams(i) - grams(i - 8)) < 0.3 &&
                   std::fabs(grams(i) - tf.samples[i].w100 / 100.0) > 0.3;
        r.m["samples"] = tf.samples.size();
        r.m["seconds"] = secs;
        r.m["events"] = tf.events.size();
        r.m["lost"] = tf.h.lost;
        r.check(tf.h.samples == tf.samples.size() && tf.h.lost == 0, "the trace lost readings");
        r.check(std::fabs(tf.samples.size() / secs - tf.h.sps) < 0.1 * tf.h.sps, "the trace does not hold every reading");
        r.check(tf.h.shotStartMs > 0 && tf.events.size() >= 5, "the trace misses the shot's start or events");
        r.m["off_from_raw"] = off;
        r.check(off < 0.01 * tf.samples.size(), "the recorded weights do not follow the raw readings");
        Replayed p = replayTrace(tf);
        r.m["yield"] = yield0;
        r.m["replay_yield"] = p.yield;
        r.m["first_drop"] = drop0;
        r.m["replay_first_drop"] = p.firstDrop;
        r.check(p.shot && std::fabs(p.yield - yield0) < 0.3, "the replayed shot weighs differently");
        r.check(std::fabs(p.firstDrop - drop0) < 0.3, "the replayed shot finds its first drop elsewhere");
    };

    // The browser's records: kept whole, replaced whole, refused when they are not a record or too big,
    // and never written by the web task itself.
    T["companion_store"] = [](Result& r) {
        boot();
        std::string root = getenv("SIM_FS") ? getenv("SIM_FS") : "sim_fs";
        auto saved = [&]() { std::ifstream f(root + "/companion.json", std::ios::binary); return std::string(std::istreambuf_iterator<char>(f), {}); };
        int code;
        std::string reply;
        fw_web("GET", "/api/companion", "", code, reply);
        r.check(code == 200, "no answer before anything was saved");
        std::string a = "{\"v\":1,\"machines\":[{\"name\":\"Gaggia Classic & co\",\"opv\":null}],\"note\":\"50% \u00e9\"}";
        fw_web("POST", "/api/companion", ("data=" + urlEncode(a)).c_str(), code, reply);
        r.check(code == 200, "a record was refused");
        bool notYet = saved() != a;
        fw_web("POST", "/api/companion", ("data=" + urlEncode(a)).c_str(), code, reply);
        r.check(code == 409, "a second record was taken before the first was written");
        run(0.5);
        r.check(notYet && saved() == a, "the record was not written as sent, or was written by the web task");
        std::string b = "{\"v\":1,\"coffees\":[]}";
        fw_web("POST", "/api/companion", ("data=" + urlEncode(b)).c_str(), code, reply);
        run(0.5);
        r.check(saved() == b, "a new record did not replace the old one");
        fw_web("POST", "/api/companion", "data=not%20json", code, reply);
        r.check(code == 400, "text that is not a record was taken");
        std::string big = "{\"x\":\"" + std::string(25000, 'a') + "\"}";
        fw_web("POST", "/api/companion", ("data=" + big).c_str(), code, reply);
        r.check(code == 400, "an oversized record was taken");
        run(0.5);
        r.check(saved() == b, "a refused record changed what was kept");
        fw_web("GET", "/api/companion", "", code, reply);
        r.check(code == 200 && reply == "/companion.json", "the kept record is not served");
    };

    // One sensor recording with labelled stretches for the vibration calibration: the scale sitting still,
    // knocks and a cup lifted and set down, the pump running before the first drop, and the pump just off.
    // With VIB_OUT set it is copied there with its labels, for sim/vib_check.py.
    T["vibration_traces"] = [](Result& r) {
        boot();
        cupAndTare();
        int code;
        std::string reply, status;
        fw_web("POST", "/api/trace", "seconds=150&now=1", code, reply);
        run(0.5);
        fw_web("GET", "/api/trace", "", code, status);
        double first = jsonNum(status, "first");
        r.check(code == 200 && status.find("recording") != std::string::npos && first > 0, "the recording did not start");
        std::ostringstream labels;
        labels << "{\"labels\":[";
        bool comma = false;
        auto label = [&](const char* kind, double from, double to) {
            labels << (comma ? "," : "") << "{\"kind\":\"" << kind << "\",\"from\":" << std::lround(from - first)
                   << ",\"to\":" << std::lround(to - first) << "}";
            comma = true;
        };
        auto now = []() { return (double)millis(); };
        std::uniform_real_distribution<double> amp(0.1, 0.5);
        double t0 = now();
        run(12);
        label("idle", t0, now());
        for (int k = 0; k < 3; k++) {
            double a = amp(W.rng), at = W.t + 1, from = now();
            hook = [&, a, at]() { W.extra = W.t > at && W.t < at + 0.4 ? a * std::sin(W.t * 60) : 0; };
            run(5);
            hook = nullptr;
            W.extra = 0;
            label("knock", from, now());
        }
        double from = now();
        W.cup = 0;
        run(1.5);
        W.cup = 95;
        run(5);
        label("knock", from, now());
        tap(PAD_TARE);
        run(5);
        from = now();
        run(6);
        label("idle", from, now());
        std::mt19937 rng(W.rng());
        ShotProfile p = profile(rng);
        p.fill = 7;
        W.shot = p;
        W.machineSwitch = true;
        from = now();
        double t = W.t;
        runUntil([]() { return W.firstDrop >= 0; }, 30);
        label("pump", from, now() - 300);
        r.check(W.firstDrop > t + 4, "the pump ran too short a time before the first drop");
        runUntil([]() { return W.liquid > 30; }, 60);
        W.machineSwitch = false;
        from = now() + 500;
        run(6);
        label("off", from, now());
        labels << "]}";
        fw_web("DELETE", "/api/trace", "", code, reply);
        run(1);
        std::string root = getenv("SIM_FS") ? getenv("SIM_FS") : "sim_fs";
        TraceFile tf;
        bool read = tf.read(root + "/trace.bin");
        r.check(read && tf.h.lost == 0 && !tf.samples.empty(), "the recording was not saved whole");
        r.m["seconds"] = read && !tf.samples.empty() ? tf.samples.back().ms / 1000.0 : 0;
        if (const char* out = getenv("VIB_OUT")) {
            std::filesystem::copy_file(root + "/trace.bin", std::string(out) + "/trace.bin", std::filesystem::copy_options::overwrite_existing);
            std::ofstream(std::string(out) + "/labels.json") << labels.str();
        }
    };

    // Plays the trace named by SIM_REPLAY through the firmware (sim/replay.py).
    T["replay"] = [](Result& r) {
        TraceFile tf;
        const char* path = getenv("SIM_REPLAY");
        bool read = path && tf.read(path);
        r.check(read, "SIM_REPLAY does not name a readable trace");
        if (!read) return;
        W.sps = tf.h.sps > 40 ? 80 : 10;
        Replayed p = replayTrace(tf);
        r.m["samples"] = tf.samples.size();
        r.m["sps"] = tf.h.sps;
        r.m["yield"] = p.yield;
        r.m["first_drop"] = p.firstDrop;
        r.m["flags"] = p.flags;
        for (const auto& e : tf.events)
            if (e.type == 3) r.m["recorded_first_drop"] = e.ms / 1000.0;
        r.check(p.shot, "the replay made no shot");
    };

    T["battery_reading"] = [](Result& r) {
        W.batteryV = 3.95;
        boot();
        run(3);
        int code;
        std::string reply;
        fw_web("GET", "/api/battery", "", code, reply);
        size_t i = reply.find("\"voltage\":");
        r.m["voltage"] = i == std::string::npos ? 0 : atof(reply.c_str() + i + 10);
        r.check(std::fabs(r.m["voltage"] - 3.95) < 0.03, "battery voltage reads wrong");
    };

    T["battery_flat_boot"] = [](Result& r) {
        W.batteryV = 3.1;
        try { boot(); } catch (std::exception&) {}
        r.m["asleep"] = W.asleep;
        r.m["radio_started"] = W.radioStarted;
        r.check(W.asleep && !W.radioStarted, "a flat battery still powers up the radios");
    };

    T["battery_usb_only"] = [](Result& r) {
        W.batteryWired = false;
        try { boot(); run(10); } catch (std::exception&) {}
        r.m["asleep"] = W.asleep;
        r.check(!W.asleep, "a board with no battery wired went to sleep");
    };

    T["battery_flat_running"] = [](Result& r) {
        W.batteryV = 3.9;
        boot();
        W.batteryV = 3.0;
        run(2);
        W.batteryV = 3.9;
        try { run(15); } catch (std::exception&) {}
        r.m["asleep_after_dip"] = W.asleep;
        cupAndTare();
        W.shot = ShotProfile();
        W.machineSwitch = true;
        tap(PAD_TIMER);
        run(2);
        W.batteryV = 3.05;
        try { run(25); } catch (std::exception&) {}
        r.m["asleep_during_shot"] = W.asleep;
        W.machineSwitch = false;
        try {
            run(3);
            if (fw_timer_running()) tap(PAD_TIMER);
            run(30);
        } catch (std::exception&) {}
        r.m["asleep_after_shot"] = W.asleep;
        r.check(!r.m["asleep_after_dip"], "a short dip put the scale to sleep");
        r.check(!r.m["asleep_during_shot"], "a flat battery cut off a shot");
        r.check(r.m["asleep_after_shot"] == 1, "kept running on a flat battery");
    };

    T["wifi_off_boot"] = [](Result& r) {
        Preferences p;
        p.begin("wifi", false);
        p.putBool("enabled", false);
        p.end();
        double t0 = W.t;
        boot();
        r.m["boot_s"] = W.t - t0;
        r.m["wifi_started"] = W.wifiStarted;
        bool wifiAtBoot = W.wifiStarted;
        hold(PAD_TARE, 5.5);
        run(8);
        r.m["wifi_after_hold"] = WiFi.getMode() != WIFI_OFF;
        r.m["smb_link_after_hold"] = W.espNowUp;
        r.check(!wifiAtBoot, "WiFi started at boot while switched off");
        r.check(r.m["wifi_after_hold"] == 1 && W.espNowUp, "holding the tare pad didn't bring WiFi and StopMyBru back");
    };

    T["oled_sleep"] = [](Result& r) {
        boot();
        hold(PAD_TIMER, 1.3);
        try { run(10); } catch (std::exception&) {}
        r.m["asleep"] = W.asleep;
        r.m["screen_on"] = W.oledOn;
        r.m["charge_pump_on"] = W.oledPump;
        r.check(W.asleep && !W.oledOn && !W.oledPump, "screen's charge pump left running in deep sleep");
    };

    T["idle_noise"] = [](Result& r) {
        boot();
        cupAndTare();
        float last = fw_weight(), worst = 0;
        int changes = 0;
        hook = [&]() {
            float w = std::round(fw_weight() * 10) / 10;
            if (w != last) changes++;
            last = w;
            worst = std::max(worst, std::fabs(fw_weight()));
        };
        run(60);
        hook = nullptr;
        r.m["display_changes_per_min"] = changes;
        r.m["max_abs_g"] = worst;
        r.m["frames_per_s"] = 0;
        unsigned long f0 = W.framePushes;
        run(10);
        r.m["frames_per_s"] = (W.framePushes - f0) / 10.0;
        r.check(worst < 0.1, "idle reading wanders");
        r.check(!fw_timer_running(), "timer started by itself");
    };

    T["drift"] = [](Result& r) {
        boot();
        cupAndTare();
        W.driftPerMin = 0.15;
        run(240);
        r.m["shown_after_4min_g"] = fw_weight();
        r.check(!fw_timer_running(), "drift started the timer");
    };

    T["cup_place"] = [](Result& r) {
        boot();
        fw_web_tare();
        run(3);
        W.cup = 120;
        run(5);
        r.m["timer_after_cup"] = fw_timer();
        r.check(!fw_timer_running() && fw_timer() == 0, "placing a cup started the timer");
        tap(PAD_TARE);
        run(4);
        W.extra = 25;
        run(0.3);
        W.extra = 0;
        run(4);
        r.check(!fw_timer_running() && fw_timer() == 0, "a bump started the timer");
    };

    T["slow_drips"] = [](Result& r) {
        boot();
        cupAndTare();
        W.pourRate = 0.08;
        run(30);
        W.pourRate = 0;
        r.m["timer"] = fw_timer();
        r.check(!fw_timer_running() && fw_timer() == 0, "slow drips started the timer");
    };

    T["shot_auto"] = [](Result& r) {
        boot();
        cupAndTare();
        std::mt19937 rng(W.rng());
        ShotResult s = pullShot(profile(rng), AUTO, AT_TIME, 36, 0, 28);
        r.m["start_err_s"] = s.timerStartAbs - s.firstDropTrue;
        double endAbs = s.timerStartAbs + s.timerShown;
        r.m["stop_err_s"] = endAbs - s.flowEnd;
        r.m["timer_s"] = s.timerShown;
        r.m["reported_err_s"] = s.fwDropErr;
        r.check(dropOk(r.m["start_err_s"], 0.35, s.fwDropErr), "auto start not at first drops");
        r.check(!std::isnan(s.timerStartAbs) && std::fabs(r.m["stop_err_s"]) < 1.0, "auto stop not at end of flow");
        r.check(!fw_timer_running(), "timer still running after the shot");
        W.cup = 0; W.liquid = 0;
        run(5);
        r.check(!fw_timer_running(), "removing the cup restarted the timer");
    };

    T["shot_manual"] = [](Result& r) {
        boot();
        cupAndTare();
        std::mt19937 rng(W.rng());
        ShotResult s = pullShot(profile(rng), PRESS, BY_DISPLAY, 36);
        r.m["start_err_s"] = s.timerStartAbs - s.pumpStart;
        r.m["first_drop_err_s"] = s.fwFirstDrop - (s.firstDropTrue - s.pumpStart);
        r.m["reported_err_s"] = s.fwDropErr;
        r.check(std::fabs(r.m["start_err_s"]) < 0.25, "manual start not counted from the press");
        r.check(!std::isnan(s.fwFirstDrop) && dropOk(r.m["first_drop_err_s"], 0.4, s.fwDropErr), "time to first drop missing or wrong");
    };

    // Twenty shots in a row: how far off the first-drop times are, and how often the band holds the truth.
    T["first_drop_accuracy"] = [](Result& r) {
        boot();
        std::mt19937 rng(W.rng());
        double sq = 0, worst = 0, bands = 0;
        int n = 0, inside = 0, missing = 0;
        for (int k = 0; k < 20; k++) {
            cupAndTare();
            ShotResult s = pullShot(profile(rng), PRESS, BY_DISPLAY, 36);
            double e = s.fwFirstDrop - (s.firstDropTrue - s.pumpStart);
            W.cup = 0;
            W.liquid = 0;
            run(4);
            if (std::isnan(e)) { missing++; continue; }
            n++;
            sq += e * e;
            worst = std::max(worst, std::fabs(e));
            bands += s.fwDropErr;
            if (std::fabs(e) <= s.fwDropErr) inside++;
        }
        r.m["shots"] = n;
        r.m["rms_s"] = n ? std::sqrt(sq / n) : NAN;
        r.m["worst_s"] = worst;
        r.m["mean_band_s"] = n ? bands / n : NAN;
        r.m["inside_band"] = n ? (double)inside / n : 0;
        r.check(missing == 0, "a shot got no first-drop time");
        r.check(n && r.m["rms_s"] < 0.3, "first-drop times too far off");
        r.check(n && r.m["inside_band"] >= 0.65, "the stated uncertainty is too narrow");
        r.check(n && r.m["mean_band_s"] < 0.6, "the stated uncertainty is too wide to be useful");
    };

    auto session = [](Result& r, bool gusher) {
        boot();
        std::mt19937 rng(W.rng());
        std::vector<double> err;
        for (int i = 0; i < 6; i++) {
            cupAndTare();
            ShotResult s = pullShot(profile(rng, gusher), PRESS, BY_CUE, 36);
            err.push_back(s.finalTruth - 36);
            r.m["err_shot" + std::to_string(i + 1)] = s.finalTruth - 36;
            W.cup = 0; W.liquid = 0;
            run(4);
        }
        double late = (std::fabs(err[3]) + std::fabs(err[4]) + std::fabs(err[5])) / 3;
        r.m["mean_abs_err_last3"] = late;
        r.check(late < (gusher ? 1.5 : 0.8), "stopping by hand misses the target");
    };
    T["shot36_cue"] = [session](Result& r) { session(r, false); };
    T["gusher_cue"] = [session](Result& r) { session(r, true); };

    T["tare_mid"] = [](Result& r) {
        boot();
        cupAndTare();
        W.shot = ShotProfile();
        W.machineSwitch = true;
        tap(PAD_TIMER);
        runUntil([]() { return W.liquid > 15; }, 40);
        fw_web_tare();
        float minF = 99, maxF = -99, minW = 99;
        double t0 = W.t;
        hook = [&]() { if (W.t - t0 > 0.3) { minF = std::min(minF, fw_flow()); maxF = std::max(maxF, fw_flow()); } minW = std::min(minW, fw_weight()); };
        run(4);
        hook = nullptr;
        W.machineSwitch = false;
        run(8);
        r.m["flow_min"] = minF;
        r.m["flow_max"] = maxF;
        r.m["weight_min"] = minW;
        r.check(minF > 0.8 && maxF < 4.0, "flow jumps after a mid-stream tare");
        r.check(minW > -0.5, "weight goes negative after a mid-stream tare");
    };

    // With a load cell wired the other way round the calibration factor is negative.
    // A tare mid-pour must still skip its refine step, or it reads low by part of the pour.
    T["reversed_cell"] = [](Result& r) {
        W.calib = -4195.7;
        boot();
        int code;
        std::string reply;
        fw_web("POST", "/api/brew", "hold_auto_tare=120", code, reply);
        fw_web_tare();
        run(3);
        W.extra = 100;
        run(2);
        fw_calibrate(100);
        run(4);
        W.extra = 0;
        fw_web("POST", "/api/brew", "hold_auto_tare=0", code, reply);
        run(2);
        cupAndTare();
        W.shot = ShotProfile();
        W.machineSwitch = true;
        tap(PAD_TIMER);
        runUntil([]() { return W.liquid > 15; }, 40);
        double atTare = W.liquid;
        fw_web_tare();
        run(4);
        W.machineSwitch = false;
        run(8);
        r.m["error"] = fw_weight() - (W.liquid - atTare);
        r.check(std::fabs(r.m["error"]) < 0.25, "a tare during the pour zeroes on the wrong weight when the load cell is wired backwards");
    };

    // Pump start from vibration. Off by default; set up the way a user would, from the jitter
    // read with the pump off and on. When the two are too close it must at least never misfire.
    T["pump_start"] = [](Result& r) {
        pairSmb();
        boot();
        W.smbPresent = false;
        cupAndTare();
        double idle = 0, pumping = 0;
        int ni = 0, np = 0;
        hook = [&]() { idle += fw_jitter(); ni++; };
        run(20);
        idle /= ni;
        r.m["idle_jitter_mg"] = idle * 1000;

        std::mt19937 rng(11);
        ShotProfile p = profile(rng);
        p.fill = 7;
        W.shot = p;
        W.machineSwitch = true;
        double started = NAN;
        hook = [&]() {
            if (W.pumpOn() && W.firstDrop < 0 && W.t - W.pumpStart > 1) { pumping += fw_jitter(); np++; }
            if (std::isnan(started) && fw_timer_running()) started = W.t - fw_timer();
        };
        runUntil([]() { return W.liquid > 30; }, 60);
        W.machineSwitch = false;
        run(9);
        hook = nullptr;
        pumping /= np;
        r.m["pump_jitter_mg"] = pumping * 1000;
        r.check(started > W.pumpStart + 3, "timer started with the pump while the setting was off");
        fw_ble_reset();
        run(2);

        double level = (idle + pumping) / 2;
        bool apart = pumping > 2 * idle;
        r.m["separable"] = apart;
        if (!apart) level = pumping * 1.2;
        int code;
        std::string reply;
        std::string body = "pump_start=true&pump_level=" + std::to_string((int)std::lround(level * 1000));
        fw_web("POST", "/api/brew", body.c_str(), code, reply);

        bool misfire = false;
        hook = [&]() { misfire = misfire || fw_timer_running(); };
        W.cup = 300;
        run(1);
        W.cup = 95;
        run(6);
        cupAndTare();
        double t0 = W.t;
        hook = [&]() {
            double s = W.t - t0;
            W.extra = s > 2 && s < 2.4 ? 0.3 * std::sin(s * 60) : 0;
            misfire = misfire || fw_timer_running();
        };
        run(20);
        hook = nullptr;
        W.extra = 0;
        r.m["misfire"] = misfire;
        r.check(!misfire, "a cup set down, a tare or a knock started the timer");
        if (misfire) fw_ble_reset();
        if (!apart) return;

        cupAndTare();
        W.shot = p;
        W.machineSwitch = true;
        started = NAN;
        hook = [&]() { if (std::isnan(started) && fw_timer_running()) started = W.t - fw_timer(); };
        runUntil([]() { return W.liquid > 30; }, 60);
        W.machineSwitch = false;
        run(9);
        hook = nullptr;
        r.m["start_error_s"] = started - W.pumpStart;
        r.m["first_drop_error_s"] = fw_first_drop() - (W.firstDrop - W.pumpStart);
        r.m["relay_on_packets"] = countRx(0x10);
        // The simulated pump shakes at random, so some shots stand out from idle late.
        r.check(started > W.pumpStart - 0.5 && started < std::min(W.pumpStart + 3, W.firstDrop), "timer did not start with the pump");
        r.check(!std::isnan(fw_first_drop()), "time to first drops not recorded");
        r.check(countRx(0x10) == 0, "vibration start sent RELAY_ON");
    };

    T["dose"] = [](Result& r) {
        boot();
        W.cup = 40;
        run(1.5);
        tap(PAD_TARE);
        run(4);
        W.extra = 18.0;
        run(3);
        tap(PAD_TARE);
        run(4);
        r.m["dose"] = fw_dose();
        W.cup = 0; W.extra = 0;
        run(2);
        cupAndTare(95);
        r.m["dose_after_cup_tare"] = fw_dose();
        r.m["target"] = fw_target();
        std::mt19937 rng(3);
        ShotResult s = pullShot(profile(rng), PRESS, AT_TIME, 36, 0, 20);
        r.m["ratio_shown"] = fw_ratio();
        r.m["ratio_true"] = s.finalTruth / 18.0;
        r.check(std::fabs(fw_dose() - 18.0) < 0.15, "dose not captured");
        r.check(std::fabs(fw_target() - 36.0) < 0.3, "target not dose x ratio");
        r.check(std::fabs(fw_ratio() - s.finalTruth / 18.0) < 0.05, "ratio wrong");
    };

    T["shot_notes"] = [](Result& r) {
        boot();
        std::mt19937 rng(6);
        auto shot = [&]() {
            cupAndTare();
            ShotProfile p = profile(rng);
            p.fill = 1; p.peak = 3;
            pullShot(p, PRESS, AT_TIME, 36, 0, 6);
            W.cup = 0; W.liquid = 0;
            run(2);
        };
        auto lastId = [](const std::string& list) {
            size_t i = list.find("\"id\":");
            return i == std::string::npos ? 0 : atoi(list.c_str() + i + 5);
        };
        int code;
        std::string list, csv, reply;
        shot();
        shot();
        if (!fw_web("GET", "/api/shots", "", code, list)) { r.check(false, "no web server"); return; }
        int id = lastId(list);
        fw_web("POST", "/api/shot/note", ("id=" + std::to_string(id) + "&note=Sour%2C+%22grind+finer%22").c_str(), code, reply);
        r.m["note_accepted"] = code == 200;
        run(0.5);
        fw_web("GET", "/api/shots", "", code, list);
        r.m["note_in_list"] = list.find("\"note\":\"Sour, \\\"grind finer\\\"\"") != std::string::npos;
        fw_web("GET", "/api/shots.csv", "", code, csv);
        r.m["note_in_csv"] = csv.find("\"Sour, \"\"grind finer\"\"\"") != std::string::npos;
        boot();
        fw_web("GET", "/api/shots", "", code, list);
        r.m["note_after_restart"] = list.find("grind finer") != std::string::npos;
        fw_web("DELETE", ("/api/shot?id=" + std::to_string(id)).c_str(), "", code, reply);
        run(0.5);
        shot();  // gets the deleted shot's number back
        fw_web("GET", "/api/shots", "", code, list);
        r.m["note_gone_with_shot"] = list.find("grind finer") == std::string::npos;
        r.check(r.m["note_accepted"] == 1 && r.m["note_in_list"] == 1, "note not saved");
        r.check(r.m["note_in_csv"] == 1, "note missing from the CSV");
        r.check(r.m["note_after_restart"] == 1, "note lost on restart");
        r.check(r.m["note_gone_with_shot"] == 1, "note outlived its shot");
    };

    T["shot_list_cache"] = [](Result& r) {
        extern unsigned long sim_fs_opens;
        boot();
        std::mt19937 rng(7);
        for (int i = 0; i < 6; i++) {
            cupAndTare();
            ShotProfile p = profile(rng);
            p.fill = 1; p.peak = 3;
            pullShot(p, PRESS, AT_TIME, 36, 0, 6);
            W.cup = 0; W.liquid = 0;
            run(2);
        }
        int code;
        std::string first, second, after, reply;
        if (!fw_web("GET", "/api/shots", "", code, first)) { r.check(false, "no web server"); return; }
        unsigned long opens = sim_fs_opens;
        fw_web("GET", "/api/shots", "", code, second);
        r.m["files_opened_for_list"] = (double)(sim_fs_opens - opens);
        fw_web("DELETE", "/api/shot?id=3", "", code, reply);
        run(0.5);
        fw_web("GET", "/api/shots", "", code, after);
        r.m["deleted_shot_listed"] = after.find("\"id\":3,") != std::string::npos;
        r.m["same_list"] = first == second;
        r.check(r.m["files_opened_for_list"] == 0, "the list reads every shot file");
        r.check(r.m["same_list"] == 1 && r.m["deleted_shot_listed"] == 0, "cached list is wrong");
    };

    T["summary_history"] = [](Result& r) {
        boot();
        int before = fw_shot_count();
        std::mt19937 rng(5);
        for (int i = 0; i < 55; i++) {
            cupAndTare();
            ShotProfile p = profile(rng);
            p.fill = 1; p.peak = 3;
            pullShot(p, PRESS, AT_TIME, 36, 0, 6);
            if (i == 0) { r.m["summary_shown"] = fw_summary(); saveFrame("summary"); }
            W.cup = 0; W.liquid = 0;
            run(2);
        }
        r.m["shots_kept"] = fw_shot_count();
        size_t bytes = 0;
        std::string root = getenv("SIM_FS") ? getenv("SIM_FS") : "sim_fs";
        if (std::filesystem::exists(root))
            for (auto& e : std::filesystem::recursive_directory_iterator(root)) if (e.is_regular_file()) bytes += e.file_size();
        r.m["history_bytes"] = (double)bytes;
        r.check(fw_summary() || r.m["summary_shown"] > 0, "no end-of-shot summary");
        r.check(fw_shot_count() == 50 && before == 0, "history not capped at 50");
        r.check(bytes <= 160 * 1024, "history uses too much flash");
    };

    // Shot files carry a checksum, keep missing readings blank, survive a cut-off save and still read
    // the first layout.
    T["history_file"] = [](Result& r) {
        namespace fsys = std::filesystem;
        std::string root = getenv("SIM_FS") ? getenv("SIM_FS") : "sim_fs";
        auto crc32 = [](const std::vector<uint8_t>& b) {
            uint32_t c = 0xFFFFFFFF;
            for (uint8_t x : b) {
                c ^= x;
                for (int k = 0; k < 8; k++) c = c >> 1 ^ (0xEDB88320u & (0u - (c & 1)));
            }
            return ~c;
        };
        auto load = [&](int id) {
            char name[32];
            snprintf(name, sizeof name, "/shots/%05d.bin", id);
            std::ifstream f(root + name, std::ios::binary);
            return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), {});
        };
        auto u32 = [](const std::vector<uint8_t>& b, size_t at) { uint32_t v; memcpy(&v, b.data() + at, 4); return v; };
        auto u16 = [](const std::vector<uint8_t>& b, size_t at) { uint16_t v; memcpy(&v, b.data() + at, 2); return v; };
        boot();
        std::mt19937 rng(11);
        for (int i = 0; i < 3; i++) {
            cupAndTare();
            ShotProfile p = profile(rng);
            W.shot = p;
            W.machineSwitch = true;
            tap(PAD_TIMER);
            runUntil([]() { return W.liquid > 12; }, 40);
            if (i == 1) {
                W.hx711Present = false;
                run(1.2);
                W.hx711Present = true;
            }
            runUntil([]() { return W.liquid > 34; }, 40);
            W.machineSwitch = false;
            run(10);
            W.cup = 0; W.liquid = 0;
            run(2);
        }
        r.m["shots"] = fw_shot_count();
        int good = 0;
        for (int id = 1; id <= 3; id++) {
            std::vector<uint8_t> b = load(id);
            if (b.size() < 32 || u32(b, 0) != 0x53424D57 || u16(b, 4) != 2) continue;
            uint32_t want = u32(b, 20);
            memset(b.data() + 20, 0, 4);
            good += crc32(b) == want && b.size() == u16(b, 6) + 4u * u16(b, 8);
        }
        r.m["files_checked"] = good;
        int code;
        std::string csv, list;
        fw_web("GET", "/api/shot?id=2", "", code, csv);
        r.m["blank_readings"] = 0;
        {
            std::istringstream in(csv);
            std::string line;
            std::getline(in, line);
            while (std::getline(in, line)) {
                size_t c1 = line.find(',');
                if (c1 != std::string::npos && line.compare(c1, 2, ",,") == 0) r.m["blank_readings"]++;
            }
        }
        int zeros = 0;
        {
            std::istringstream in(csv);
            std::string line;
            std::getline(in, line);
            bool started = false;
            while (std::getline(in, line)) {
                double t, w;
                if (sscanf(line.c_str(), "%lf,%lf", &t, &w) == 2) {
                    if (w > 5 && t > 3) started = true;   // not the press on the timer pad
                    else if (started && w == 0) zeros++;
                }
            }
        }
        r.m["zero_readings_mid_shot"] = zeros;

        // Damage shot 2, leave a half-written save and put back a shot in the first layout.
        {
            std::vector<uint8_t> b = load(2);
            if (b.size() > 600) b[b.size() - 7] ^= 0x5A;
            std::ofstream(root + "/shots/00002.bin", std::ios::binary).write((const char*)b.data(), b.size());
            std::ofstream(root + "/shots/tmp", std::ios::binary) << "half a shot";
            std::vector<uint8_t> old(32 + 4 * 10, 0);
            uint32_t magic = 0x53424D57, time = 1700000000, dur = 28500;
            int32_t fd = 6200;
            uint16_t ver = 1, n = 10;
            int16_t dose = 180, yield = 362, target = 360, flow = 145;
            memcpy(&old[0], &magic, 4); memcpy(&old[4], &ver, 2); memcpy(&old[6], &n, 2);
            memcpy(&old[8], &time, 4); memcpy(&old[12], &dur, 4); memcpy(&old[16], &fd, 4);
            memcpy(&old[20], &dose, 2); memcpy(&old[22], &yield, 2); memcpy(&old[24], &target, 2);
            memcpy(&old[26], &flow, 2); old[28] = 1;
            std::ofstream(root + "/shots/00004.bin", std::ios::binary).write((const char*)old.data(), old.size());
        }
        boot();
        fw_web("GET", "/api/shots", "", code, list);
        r.m["damaged_listed"] = list.find("\"id\":2,") != std::string::npos;
        r.m["good_listed"] = list.find("\"id\":1,") != std::string::npos && list.find("\"id\":3,") != std::string::npos;
        r.m["old_listed"] = list.find("\"id\":4,") != std::string::npos && list.find("\"yield\":36.2") != std::string::npos;
        r.m["half_save_left"] = fsys::exists(root + "/shots/tmp");
        std::string reply;
        r.m["damaged_served"] = fw_web("GET", "/api/shot?id=2", "", code, reply) && code == 200;

        r.check(r.m["shots"] == 3 && r.m["files_checked"] == 3, "shot files without a valid checksum");
        r.check(r.m["blank_readings"] >= 3 && r.m["zero_readings_mid_shot"] == 0, "missing readings saved as 0 g");
        r.check(r.m["damaged_listed"] == 0 && r.m["damaged_served"] == 0, "a damaged shot file was used");
        r.check(r.m["good_listed"] == 1, "good shots lost beside a damaged one");
        r.check(r.m["old_listed"] == 1, "a shot saved in the first layout no longer shows");
        r.check(r.m["half_save_left"] == 0, "a cut-off save left behind");
    };

    T["frames"] = [](Result& r) {
        boot();
        saveFrame("boot");
        cupAndTare();
        saveFrame("tared");
        W.shot = ShotProfile();
        W.machineSwitch = true;
        tap(PAD_TIMER);
        runUntil([]() { return W.liquid > 20; }, 40);
        saveFrame("brewing");
        runUntil([]() { return fw_cue(); }, 30);
        saveFrame("cue");
        W.machineSwitch = false;
        run(8);
        saveFrame("done");
        r.m["ok"] = 1;
    };

    // Regressions for the audit; each fails on the audited build.

    // The yield is read once the cup has stopped dripping, not the moment the flow looks over.
    T["final_yield"] = [](Result& r) {
        boot();
        cupAndTare();
        std::mt19937 rng(W.rng());
        W.shot = profile(rng);
        W.machineSwitch = true;
        tap(PAD_TIMER);
        runUntil([]() { return W.liquid >= 34; }, 60);
        W.machineSwitch = false;
        run(6);
        // The group head lets go a few last drops, well apart.
        for (int i = 0; i < 8; i++) {
            W.extra += 0.12;
            run(1.8);
        }
        runUntil([]() { return fw_phase() >= 4; }, 60);
        run(10);
        double inCup = W.liquid + W.extra;
        r.m["yield"] = fw_yield();
        r.m["in_cup"] = inCup;
        r.m["error"] = fw_yield() - inCup;
        r.check(fw_phase() == 4, "shot never completed");
        r.check(std::fabs(r.m["error"]) < 0.25, "final yield taken before the last drops landed");
    };

    // Pressing the timer just after the automatic start must not stop the shot.
    T["late_press"] = [](Result& r) {
        boot();
        cupAndTare();
        std::mt19937 rng(W.rng());
        W.shot = profile(rng);
        W.machineSwitch = true;
        runUntil([]() { return fw_timer_running(); }, 30);
        run(0.6);
        tap(PAD_TIMER);
        run(4);
        r.m["running_after_press"] = fw_timer_running();
        r.m["start_err_s"] = (W.t - fw_timer()) - W.firstDrop;
        r.check(fw_timer_running(), "a late press stopped a shot the automatic start had begun");
        r.m["reported_err_s"] = fw_drop_uncertainty();
        r.check(dropOk(r.m["start_err_s"], 0.35, fw_drop_uncertainty()), "timer moved off the first drops");
    };

    // A stop, reset and start sent together, as some apps do, end with a fresh shot running.
    T["commands_in_order"] = [](Result& r) {
        boot();
        cupAndTare();
        fw_ble_start();
        run(5);
        fw_ble_stop();
        fw_ble_reset();
        fw_ble_start();
        run(1);
        r.m["running"] = fw_timer_running();
        r.m["timer"] = fw_timer();
        r.check(fw_timer_running() && fw_timer() < 1.5, "commands sent together ran out of order");
    };

    // Taking the cup away for good ends the shot with what was in it.
    T["cup_removed"] = [](Result& r) {
        boot();
        cupAndTare();
        W.shot = ShotProfile();
        W.machineSwitch = true;
        tap(PAD_TIMER);
        runUntil([]() { return W.liquid > 20; }, 40);
        W.machineSwitch = false;
        run(3);
        double inCup = W.liquid;
        W.cup = 0;
        W.liquid = 0;
        run(8);
        r.m["yield"] = fw_yield();
        r.m["in_cup"] = inCup;
        r.m["timer_running"] = fw_timer_running();
        r.check(!fw_timer_running(), "timer kept running with the cup gone");
        r.check(std::fabs(fw_yield() - inCup) < 1.0, "yield taken after the cup came off");
    };

    // A choked puck that never drips must not hold the timer open.
    T["choke"] = [](Result& r) {
        boot();
        cupAndTare();
        ShotProfile p;
        p.fill = 1e6;
        W.shot = p;
        W.machineSwitch = true;
        tap(PAD_TIMER);
        run(5);
        r.m["running_at_5s"] = fw_timer_running();
        W.machineSwitch = false;
        run(120);
        r.m["running_at_125s"] = fw_timer_running();
        r.check(r.m["running_at_5s"] == 1, "timer did not start");
        r.check(!fw_timer_running(), "a shot with no drops kept the timer running");
    };

    // Nor the battery guard: a flat cell during a choke still puts the scale to sleep.
    T["choke_battery"] = [](Result& r) {
        boot();
        cupAndTare();
        ShotProfile p;
        p.fill = 1e6;
        W.shot = p;
        W.machineSwitch = true;
        tap(PAD_TIMER);
        run(3);
        W.batteryV = 3.05;
        double t0 = W.t;
        try { run(85); } catch (std::exception&) {}
        r.m["asleep"] = W.asleep;
        r.m["after_s"] = W.t - t0;
        r.check(W.asleep, "a choked shot kept a flat battery from shutting down");
    };

    // With the load cell gone mid-shot the timer stops and the pump relay goes off.
    T["sensor_lost"] = [](Result& r) {
        pairSmb();
        boot();
        W.smbPresent = true;
        cupAndTare();
        W.shot = ShotProfile();
        W.machineSwitch = true;
        tap(PAD_TIMER);
        runUntil([]() { return W.liquid > 10; }, 40);
        r.m["relay_during"] = W.relay;
        W.hx711Present = false;
        run(5);
        r.m["timer_running"] = fw_timer_running();
        r.m["relay_after"] = W.relay;
        r.check(r.m["relay_during"] == 1, "relay never switched on");
        r.check(!fw_timer_running(), "the timer kept running with the load cell gone");
        r.check(!W.relay, "pump relay left on with the load cell gone");
    };

    // A weight being pushed on while it is read must not become the calibration.
    T["calibrate_unsteady"] = [](Result& r) {
        boot();
        int code;
        std::string before, after;
        fw_web("POST", "/api/brew", "hold_auto_tare=60", code, before);
        fw_web_tare();
        run(3);
        fw_web("GET", "/api/calibrationfactor", "", code, before);
        W.extra = 100;
        run(2);
        double t0 = W.t;
        hook = [t0]() { W.extra = 100 + 3 * std::fabs(std::sin(6.0 * (W.t - t0))); };
        fw_calibrate(100);
        run(5);
        hook = nullptr;
        W.extra = 100;
        fw_web("GET", "/api/calibrationfactor", "", code, after);
        double f0 = atof(before.c_str()), f1 = atof(after.c_str());
        r.m["factor_change_pct"] = 100 * (f1 - f0) / f0;
        r.m["cal_state"] = fw_cal_state();
        r.check(f0 != 0 && std::fabs(r.m["factor_change_pct"]) < 0.2, "calibrated on a weight that was being pushed");
    };

    // Switching WiFi off switches the pump relay off first, and ESP-NOW stops with it.
    T["relay_wifi_off"] = [](Result& r) {
        pairSmb();
        boot();
        W.smbPresent = true;
        cupAndTare();
        W.machineSwitch = true;
        tap(PAD_TIMER);
        run(2);
        r.m["relay_on"] = W.relay;
        int code;
        std::string reply;
        fw_web("POST", "/api/wifi-toggle", "", code, reply);
        run(3);
        r.m["relay_after_wifi_off"] = W.relay;
        r.m["sends_with_wifi_off"] = W.espNowSendsWifiOff;
        r.check(r.m["relay_on"] == 1, "relay never switched on");
        r.check(!W.relay, "WiFi went off with the pump relay on");
        r.check(W.espNowSendsWifiOff == 0, "kept sending on ESP-NOW after WiFi went off");
    };

    // On a link that drops half its packets the relay still goes off after a stop.
    T["relay_lossy"] = [](Result& r) {
        pairSmb();
        boot();
        W.smbPresent = true;
        cupAndTare();
        W.machineSwitch = true;
        tap(PAD_TIMER);
        run(1);
        W.relay = true;
        W.smbLoss = 0.5;
        run(2);
        fw_web_stop();
        run(3);
        r.m["relay_after_stop"] = W.relay;
        r.m["off_packets"] = countRx(0x11);
        r.check(!W.relay, "relay left on after a stop over a lossy link");
    };

    // ESP-NOW failing to start once must not leave the relay unreachable until a reboot.
    T["smb_init_retry"] = [](Result& r) {
        pairSmb();
        W.espNowInitFails = 1;
        boot();
        W.smbPresent = true;
        run(5);
        cupAndTare();
        W.machineSwitch = true;
        tap(PAD_TIMER);
        run(2);
        r.m["inits"] = W.espNowInits;
        r.m["relay"] = W.relay;
        r.check(W.relay, "ESP-NOW never came back after a failed start");
    };

    for (auto& b : benchTests()) T[b.first] = b.second;
    return T;
}

// ---- live mode: the firmware runs in real time and is driven from sim/live.py ----

static void saveNvs(const std::string& path) {
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return;
    for (auto& ns : Preferences::store())
        for (auto& kv : ns.second) {
            fprintf(f, "%s %s %zu ", ns.first.c_str(), kv.first.c_str(), kv.second.size());
            for (uint8_t b : kv.second) fprintf(f, "%02x", b);
            fputc('\n', f);
        }
    fclose(f);
}

static void loadNvs(const std::string& path) {
    std::ifstream in(path);
    std::string ns, key, hex;
    size_t n;
    while (in >> ns >> key >> n) {
        hex.clear();
        if (n) in >> hex;
        Preferences::Blob b(n);
        for (size_t i = 0; i < n; i++) b[i] = (uint8_t)std::stoi(hex.substr(i * 2, 2), nullptr, 16);
        Preferences::store()[ns][key] = b;
    }
}

// The machine's settings, with a little shot-to-shot spread when vary is on.
static ShotProfile liveProfile(std::mt19937& rng, const ShotProfile& base, bool vary) {
    if (!vary) return base;
    std::normal_distribution<double> n(0, 1);
    ShotProfile p = base;
    p.fill = std::max(0.5, base.fill * (1 + 0.12 * n(rng)));
    p.peak = std::max(0.1, base.peak * (1 + 0.10 * n(rng)));
    p.ramp = std::max(0.2, base.ramp * (1 + 0.15 * n(rng)));
    p.slope = base.slope * (1 + 0.3 * n(rng));
    return p;
}

extern bool sim_web_live;
void sim_http_line(const std::string& line);
void sim_events_clients(size_t n);

static int live(const std::string& nvs, bool smb) {
    sim_web_live = true;
    std::mutex m;
    std::deque<std::string> cmds;
    std::thread([&]() {
        std::string line;
        while (std::getline(std::cin, line)) { std::lock_guard<std::mutex> g(m); cmds.push_back(line); }
        std::lock_guard<std::mutex> g(m);
        cmds.push_back("quit");
    }).detach();

    if (!nvs.empty()) loadNvs(nvs);
    if (smb) { pairSmb(); W.smbPresent = true; }
    // Unlike in the tests, this load cell doesn't match the firmware's default factor, so it needs calibrating.
    W.calib = 4450;
    std::mt19937 rng(W.rng());
    ShotProfile base;
    bool vary = true, barista = false;
    double reaction = 0.4, stopAt = -1;
    double bumpUntil = -1, baseExtra = 0, nextCup = -1, nextCupAt = 0;
    double downAt[16] = {};
    unsigned long lastFrame = ~0ul;
    double nextOut = 0;

    auto out = [&](bool withFrame) {
        std::ostringstream o;
        o.setf(std::ios::fixed);
        o.precision(3);
        o << "{\"t\":" << W.t << ",\"truth\":" << W.truth() << ",\"cup\":" << W.cup << ",\"liquid\":" << W.liquid
          << ",\"extra\":" << W.extra << ",\"shown\":" << fw_weight() << ",\"flow\":" << fw_flow()
          << ",\"flow_true\":" << W.flow + W.pourRate << ",\"timer\":" << fw_timer()
          << ",\"running\":" << (fw_timer_running() ? 1 : 0) << ",\"pump\":" << (W.pumpOn() ? 1 : 0)
          << ",\"machine\":" << (W.machineSwitch ? 1 : 0) << ",\"relay\":" << (W.relay ? 1 : 0)
          << ",\"smb\":" << (W.smbPresent ? 1 : 0) << ",\"cue\":" << (fw_cue() ? 1 : 0)
          << ",\"inv\":" << (W.inverted ? 1 : 0) << ",\"pour\":" << W.pourRate << ",\"sps\":" << W.sps << ",\"battery\":" << W.batteryV
          << ",\"ble\":" << (W.bleConnected ? 1 : 0) << ",\"router\":" << (WiFi.routerOn ? 1 : 0)
          << ",\"wifi\":" << (WiFi.settledStatus() == WL_CONNECTED ? 1 : 0) << ",\"hotspot\":" << ((WiFi.getMode() & WIFI_AP) ? 1 : 0) << ",\"barista\":" << (barista ? 1 : 0) << ",\"vary\":" << (vary ? 1 : 0)
          << ",\"machine_cfg\":[" << base.fill << "," << base.peak << "," << base.ramp << "," << base.slope << "," << base.dripTau << "]";
        auto num = [&](const char* k, double v) { o << ",\"" << k << "\":"; if (std::isnan(v)) o << "null"; else o << v; };
        num("dose", fw_dose());
        num("target", fw_target());
        num("ratio", fw_ratio());
        num("first_drop", fw_first_drop());
        o << ",\"shots\":" << fw_shot_count();
        if (withFrame) {
            o << ",\"frame\":\"";
            static const char* hx = "0123456789abcdef";
            for (uint8_t b : W.frame) o << hx[b >> 4] << hx[b & 15];
            o << "\"";
        }
        o << "}\n";
        std::cout << o.str() << std::flush;
    };

    auto handle = [&](const std::string& line) {
        std::istringstream in(line);
        std::string c;
        in >> c;
        double v = 0;
        in >> v;
        if (c == "tap") W.padUntil[(int)v] = W.t + 0.15;
        else if (c == "down") { downAt[(int)v & 15] = W.t; W.padUntil[(int)v & 15] = 1e18; }
        else if (c == "up") W.padUntil[(int)v & 15] = std::max(W.t, downAt[(int)v & 15] + 0.12);
        else if (c == "cup") {
            // Hands lift the old cup off before the new one goes down.
            if (W.truth() > 0.5 && v > 0) { W.cup = W.liquid = W.extra = baseExtra = 0; nextCup = v; nextCupAt = W.t + 0.8; }
            else { W.cup = v; W.liquid = 0; nextCup = -1; }
        }
        else if (c == "empty") W.liquid = 0;
        else if (c == "extra") { baseExtra = v; if (bumpUntil < 0) W.extra = v; }
        else if (c == "bump") { bumpUntil = W.t + 0.3; W.extra = baseExtra + 25; }
        else if (c == "pour") W.pourRate = v;
        else if (c == "machine") {
            if (v && !W.machineSwitch) W.shot = liveProfile(rng, base, vary);
            W.machineSwitch = v != 0;
            stopAt = -1;
        }
        else if (c == "machine_cfg") { base.fill = v; in >> base.peak >> base.ramp >> base.slope >> base.dripTau >> vary; }
        else if (c == "barista") { barista = v != 0; in >> reaction; }
        else if (c == "battery") W.batteryV = v;
        else if (c == "ble") W.bleConnected = v != 0;
        else if (c == "router") WiFi.setRouter(v != 0);
        else if (c == "ble_stop") fw_ble_stop();
        else if (c == "ble_reset") fw_ble_reset();
        else if (c == "drift") W.driftPerMin = v;
        else if (c == "web_tare" || c == "ble_tare") fw_web_tare();
        else if (c == "web_start") fw_web_start();
        else if (c == "web_stop") fw_web_stop();
        else if (c == "ble_start") fw_ble_start();
        else if (c == "calibrate") fw_calibrate((float)v);
        else if (c == "http") sim_http_line(line);
        else if (c == "sse") sim_events_clients((size_t)v);
        else if (c == "quit") return false;
        return true;
    };

    try {
        setup();
        auto origin = std::chrono::steady_clock::now() - std::chrono::microseconds((long long)(W.t * 1e6));
        for (;;) {
            std::deque<std::string> batch;
            { std::lock_guard<std::mutex> g(m); batch.swap(cmds); }
            for (auto& line : batch) if (!handle(line)) { if (!nvs.empty()) saveNvs(nvs); return 0; }
            if (bumpUntil > 0 && W.t >= bumpUntil) { W.extra = baseExtra; bumpUntil = -1; }
            if (nextCup >= 0 && W.t >= nextCupAt) { W.cup = nextCup; W.liquid = 0; nextCup = -1; }
            // A barista who switches the machine off when the scale says stop, a moment late.
            if (barista && W.machineSwitch && stopAt < 0 && fw_cue()) stopAt = W.t + reaction;
            if (stopAt > 0 && W.t >= stopAt) { W.machineSwitch = false; stopAt = -1; }
            loop();
            if (W.t >= nextOut) {
                nextOut = W.t + 0.05;
                bool fresh = W.framePushes != lastFrame;
                lastFrame = W.framePushes;
                out(fresh);
            }
            auto due = origin + std::chrono::microseconds((long long)(W.t * 1e6));
            if (due > std::chrono::steady_clock::now()) std::this_thread::sleep_until(due);
        }
    } catch (std::exception& e) {
        if (!nvs.empty()) saveNvs(nvs);
        std::cout << "{\"asleep\":1,\"reason\":\"" << e.what() << "\"}\n" << std::flush;
        return 3;
    }
}

int main(int argc, char** argv) {
    if (argc < 2) { fprintf(stderr, "usage: wmbsim <test> [--sps n] [--seed n] [--trace f] [--frames d]\n"); return 2; }
    std::string name = argv[1];
    int sps = 10; unsigned seed = 1;
    std::string trace, nvs;
    bool smb = false;
    for (int i = 2; i + 1 < argc; i += 2) {
        std::string k = argv[i], v = argv[i + 1];
        if (k == "--sps") sps = atoi(v.c_str());
        else if (k == "--seed") seed = (unsigned)atoi(v.c_str());
        else if (k == "--trace") trace = v;
        else if (k == "--frames") framesDir = v;
        else if (k == "--nvs") nvs = v;
        else if (k == "--smb") smb = v == "1";
    }
    if (name == "live") {
        W.reset(seed);
        W.sps = sps;
        return live(nvs, smb);
    }
    auto T = tests();
    if (name == "list") { for (auto& t : T) if (t.first != "replay") printf("%s\n", t.first.c_str()); return 0; }  // replay needs a file
    if (!T.count(name)) { fprintf(stderr, "unknown test %s\n", name.c_str()); return 2; }
    W.reset(seed);
    W.sps = sps;
    if (!trace.empty()) {
        traceFile = fopen(trace.c_str(), "w");
        fprintf(traceFile, "t,truth,weight,flow_true,flow,timer,running,cue,target\n");
    }
    Result r;
    try { T[name](r); }
    catch (std::exception& e) { r.pass = false; r.notes += std::string("crashed: ") + e.what() + "; "; }
    if (traceFile) fclose(traceFile);
    printf("{\"test\":\"%s\",\"sps\":%d,\"seed\":%u,\"pass\":%s,\"notes\":\"%s\"", name.c_str(), sps, seed,
           r.pass ? "true" : "false", r.notes.c_str());
    for (auto& kv : r.m) printf(",\"%s\":%.4f", kv.first.c_str(), std::isnan(kv.second) ? -999.0 : kv.second);
    printf("}\n");
    return r.pass ? 0 : 1;
}
