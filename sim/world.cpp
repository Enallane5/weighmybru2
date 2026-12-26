#include "world.h"
#include <Arduino.h>
#include <Preferences.h>
#include <HX711.h>
#include <Wire.h>
#include <SPI.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_sleep.h>
#include <FS.h>
#include <Adafruit_SSD1306.h>
#include "espnow_protocol.h"
#include <filesystem>
#include <stdexcept>

World W;
HardwareSerial Serial;
EspClass ESP;
TwoWire Wire;
SPIClass SPI;
WiFiClass WiFi;

namespace {
std::vector<double> kernel;   // HX711 digital filter impulse response, 1 ms taps
int kernelSps = 0;
double staticMass = 0, staticVel = 0;
double mainsPhase = 0;
std::normal_distribution<double> N01(0.0, 1.0);

void buildKernel(int sps) {
    // Four cascaded boxes of one conversion period: settles in 4 periods like the HX711.
    int T = 1000 / sps;
    std::vector<double> k(T, 1.0 / T);
    std::vector<double> box = k;
    for (int n = 0; n < 3; n++) {
        std::vector<double> c(k.size() + box.size() - 1, 0.0);
        for (size_t i = 0; i < k.size(); i++)
            for (size_t j = 0; j < box.size(); j++) c[i + j] += k[i] * box[j];
        k.swap(c);
    }
    kernel = k;
    kernelSps = sps;
}
}

void World::reset(unsigned seed) {
    *this = World();
    rng.seed(seed);
    win.assign(400, 0.0);
    staticMass = staticVel = 0;
    buildKernel(sps);
}

void World::stepMs() {
    const double dt = 0.001;
    t += dt;

    bool on = pumpOn();
    static bool wasOn = false;
    if (on && !wasOn) { pumpStart = t; pumpStop = -1; firstDrop = -1; flowEnd = -1; }
    if (!on && wasOn) { pumpStop = t; flowAtStop = flow; }
    wasOn = on;

    double q = 0;
    if (on) {
        double tau = t - pumpStart;
        if (tau >= shot.fill) {
            if (firstDrop < 0) firstDrop = t;
            double s = tau - shot.fill;
            q = shot.peak * (1 - std::exp(-s / shot.ramp)) * (1 + shot.slope * s);
        }
    } else if (pumpStop >= 0 && flowAtStop > 0) {
        q = flowAtStop * std::exp(-(t - pumpStop) / shot.dripTau);
        if (q < 0.02) { q = 0; flowAtStop = 0; if (flowEnd < 0) flowEnd = t; }
    }
    flow = q;
    double landing = q + pourRate;
    if (cup > 0) liquid += landing * dt;

    // platform: second-order response to anything placed or removed
    double target = cup + extra;
    for (int pin = 0; pin < 16; pin++) if (t < padUntil[pin]) target += 15.0;
    const double wn = 45.0, zeta = 0.45;
    double acc = wn * wn * (target - staticMass) - 2 * zeta * wn * staticVel;
    staticVel += acc * dt;
    staticMass += staticVel * dt;

    double a = std::exp(-dt / 0.05);
    double vs = on ? vibSigma : 0.0;
    vib = a * vib + std::sqrt(1 - a * a) * vs * N01(rng);
    mainsPhase += 2 * M_PI * 50 * dt;
    double ripple = on ? mainsAmp * std::sin(mainsPhase) : 0.0;
    drift += driftPerMin / 60000.0;

    double force = staticMass + liquid + 0.1 * landing + vib + ripple + drift;
    win[winPos] = force;
    winPos = (winPos + 1) % win.size();

    if (!replay.empty()) {
        if (replayPos < replay.size() && t >= replayT0 + replay[replayPos].first) {
            sample = replay[replayPos++].second;
            ready = hx711Present;
            conversions++;
        }
    } else if (t >= nextConv) {
        if (kernelSps != sps) buildKernel(sps);
        double v = 0;
        for (size_t i = 0; i < kernel.size(); i++) {
            size_t idx = (winPos + win.size() - 1 - i) % win.size();
            v += kernel[i] * win[idx];
        }
        double n = (sps >= 80 ? noise80 : noise10) * N01(rng);
        sample = (long)std::lround(rawOffset + calib * (v + n));
        ready = hx711Present;
        conversions++;
        nextConv += 1.0 / sps;
    }
}

void World::advance(double dt) {
    double end = t + dt;
    while (lastStep + 0.001 <= end) { lastStep += 0.001; stepMs(); }
    t = end;
}

// ---- Arduino core --------------------------------------------------------

unsigned long millis() { W.advance(2e-6); return (unsigned long)(W.t * 1000.0); }
unsigned long micros() { W.advance(2e-6); return (unsigned long)(W.t * 1e6); }
void delay(unsigned long ms) { W.advance(ms / 1000.0); }
void delayMicroseconds(unsigned int us) { W.advance(us / 1e6); }
void yield() {}
void pinMode(uint8_t pin, uint8_t mode) { if (pin == 7) W.batteryPinMode = mode; }
int digitalRead(uint8_t pin) { return pin < 16 && W.t < W.padUntil[pin] ? HIGH : LOW; }
void digitalWrite(uint8_t, uint8_t) {}
// The battery sits behind a 1:2 divider. With nothing wired the pin floats unless pulled down.
static double batteryPinV() {
    bool pulled = W.batteryPinMode == 0x09;
    if (!W.batteryWired) return pulled ? 0 : 0.6;
    return W.batteryV / 2 * (pulled ? 0.7 : 1.0);
}
// Raw counts are not calibrated: a typical S3 reaches 4095 near 3.1 V at 11 dB, not 3.3 V.
int analogRead(uint8_t) { return (int)std::min(4095.0, batteryPinV() / 3.1 * 4095 + 0.5); }
uint32_t analogReadMilliVolts(uint8_t) { return (uint32_t)(batteryPinV() * 1000 + 0.5); }
void analogSetAttenuation(int) {}
void analogSetPinAttenuation(uint8_t, int) {}
void analogReadResolution(int) {}
bool setCpuFrequencyMhz(uint32_t) { return true; }
uint32_t getCpuFrequencyMhz() { return 80; }
long random(long m) { return m ? (long)(W.rng() % (unsigned long)m) : 0; }
long random(long a, long b) { return a + random(b - a); }
void EspClass::restart() { throw std::runtime_error("restart"); }
#include <Update.h>
UpdateClass Update;
void esp_deep_sleep_start() { W.asleep = true; throw std::runtime_error("deep sleep"); }

std::map<std::string, std::map<std::string, Preferences::Blob>>& Preferences::store() {
    static std::map<std::string, std::map<std::string, Blob>> s;
    return s;
}

bool sim_hx711_ready() { W.advance(2e-6); return W.ready; }
long sim_hx711_take() { W.ready = false; W.taken++; return W.sample; }

void sim_oled_invert(bool on) { W.inverted = on; }

static const double I2C_BYTE_S = 9 / 400000.0;

void sim_oled_frame(const uint8_t* buf) {
    memcpy(W.frame.data(), buf, 512);
    W.framePushes++;
    W.oledBytes += 512;
    W.advance(0.0115);   // 512 bytes over I2C at 400 kHz
}

// The SSD1306 side of a partial update: a page and column window, then data that fills it.
static struct { uint8_t cmd = 0, want = 0, got = 0, arg[2] = {}; int page = 0, p0 = 0, p1 = 3, col = 0, c0 = 0, c1 = 127; bool fresh = true; } oled;

void sim_oled_command(uint8_t c) {
    W.advance(3 * I2C_BYTE_S);
    if (oled.want) {
        oled.arg[oled.got++] = c;
        if (oled.got < oled.want) return;
        oled.want = 0;
        if (oled.cmd == 0x22) { oled.page = oled.p0 = oled.arg[0]; oled.p1 = oled.arg[1] & 3; oled.fresh = true; }
        if (oled.cmd == 0x21) { oled.col = oled.c0 = oled.arg[0]; oled.c1 = oled.arg[1]; }
        if (oled.cmd == 0x81) W.contrast = oled.arg[0];
        if (oled.cmd == 0x8D) W.oledPump = oled.arg[0] & 0x04;
        return;
    }
    if (c == 0xAE || c == 0xAF) W.oledOn = c == 0xAF;
    oled.cmd = c;
    oled.got = 0;
    oled.want = c == 0x21 || c == 0x22 ? 2 : c == 0x81 || c == 0x8D ? 1 : 0;
}

void sim_i2c(uint8_t addr, const uint8_t* d, size_t n) {
    W.advance((n + 1) * I2C_BYTE_S);
    if (addr != 0x3C || n < 2 || d[0] != 0x40) return;
    for (size_t i = 1; i < n; i++) {
        W.frame[oled.page * 128 + oled.col] = d[i];
        if (++oled.col > oled.c1) {
            oled.col = oled.c0;
            if (++oled.page > oled.p1) oled.page = oled.p0;
        }
    }
    W.oledBytes += n - 1;
    if (oled.fresh && oled.page == oled.p0) W.framePushes++;
    oled.fresh = false;
}

// ---- ESP-NOW and the StopMyBru box ---------------------------------------

static esp_now_recv_cb_t rxcb = nullptr;
static esp_now_send_cb_t txcb = nullptr;
esp_err_t esp_now_init() {
    if (WiFi.getMode() == WIFI_OFF) throw std::runtime_error("esp_now_init without WiFi");
    if (W.espNowInitFails > 0) { W.espNowInitFails--; return ESP_FAIL; }
    W.espNowUp = true;
    W.espNowInits++;
    return ESP_OK;
}
esp_err_t esp_now_deinit() { W.espNowUp = false; return ESP_OK; }
esp_err_t esp_now_register_recv_cb(esp_now_recv_cb_t cb) { rxcb = cb; return ESP_OK; }
esp_err_t esp_now_register_send_cb(esp_now_send_cb_t cb) { txcb = cb; return ESP_OK; }
esp_err_t esp_now_unregister_recv_cb() { rxcb = nullptr; return ESP_OK; }
esp_err_t esp_now_unregister_send_cb() { txcb = nullptr; return ESP_OK; }
esp_err_t esp_now_add_peer(const esp_now_peer_info_t*) { return ESP_OK; }
esp_err_t esp_now_del_peer(const uint8_t*) { return ESP_OK; }
bool esp_now_is_peer_exist(const uint8_t*) { return true; }
esp_err_t esp_now_send(const uint8_t*, const uint8_t* data, size_t len) {
    if (!len || !W.espNowUp) return ESP_FAIL;
    if (WiFi.getMode() == WIFI_OFF) { W.espNowSendsWifiOff++; return ESP_FAIL; }
    uint8_t type = data[0];
    W.smbRx.push_back({W.t, type});
    bool lost = W.smbLoss > 0 && std::uniform_real_distribution<double>(0, 1)(W.rng) < W.smbLoss;
    if (txcb) txcb(nullptr, W.smbPresent && !lost ? ESP_NOW_SEND_SUCCESS : ESP_NOW_SEND_FAIL);
    if (!W.smbPresent || lost) return ESP_OK;
    switch (type) {
    case PKT_RELAY_ON: W.relay = true; break;
    case PKT_RELAY_OFF: W.relay = false; break;
    case PKT_CONFIG_UPDATE: { PktConfigUpdate p; memcpy(&p, data, sizeof p); W.smbSetpoint = p.setpoint; break; }
    case PKT_WEIGHT_UPDATE: {
        PktWeightUpdate p; memcpy(&p, data, sizeof p);
        if (W.relay && p.weight >= W.smbSetpoint) W.relay = false;
        break;
    }
    }
    return ESP_OK;
}

// ---- LittleFS on a host folder -------------------------------------------

unsigned long sim_fs_opens = 0;
int sim_firmware_kept = 0;

namespace fs {
std::string sim_fs_root() {
    const char* r = getenv("SIM_FS");
    return r ? r : "sim_fs";
}
static std::string hostPath(const char* p) { return sim_fs_root() + p; }
File FS::open(const char* path, const char* mode, bool) {
    ::sim_fs_opens++;
    std::string hp = hostPath(path);
    if (std::filesystem::is_directory(hp)) return File(nullptr, path, true);
    std::string m = mode[0] == 'r' ? "rb" : (mode[0] == 'a' ? "ab" : "wb");
    if (m != "rb") std::filesystem::create_directories(std::filesystem::path(hp).parent_path());
    FILE* f = fopen(hp.c_str(), m.c_str());
    return f ? File(f, path, false) : File();
}
bool FS::exists(const char* p) { return std::filesystem::exists(hostPath(p)); }
bool FS::remove(const char* p) { return std::filesystem::remove(hostPath(p)); }
bool FS::rename(const char* a, const char* b) {
    std::error_code ec;
    std::filesystem::rename(hostPath(a), hostPath(b), ec);
    return !ec;
}
bool FS::mkdir(const char* p) { std::filesystem::create_directories(hostPath(p)); return true; }
File File::openNextFile() {
    if (!_dir) return File();
    std::vector<std::string> names;
    for (auto& e : std::filesystem::directory_iterator(hostPath(_path.c_str())))
        names.push_back(e.path().filename().string());
    std::sort(names.begin(), names.end());
    if (_iter >= names.size()) return File();
    std::string p = _path + (_path.back() == '/' ? "" : "/") + names[_iter++];
    FILE* f = fopen(hostPath(p.c_str()).c_str(), "rb");
    return File(f, p, false);
}
}
fs::FS LittleFS;
