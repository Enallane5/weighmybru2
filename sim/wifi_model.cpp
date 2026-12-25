#include <WiFi.h>
#include <EEPROM.h>
#include <ESPmDNS.h>
#include "world.h"

EEPROMClass EEPROM;
MDNSResponder MDNS;

const SimNetwork* WiFiClass::find(const String& ssid) {
    for (auto& n : networks)
        if (n.ssid == ssid) return &n;
    return nullptr;
}

wl_status_t WiFiClass::settledStatus() {
    if (!(mode_ & WIFI_STA) || beganAt < 0) return WL_DISCONNECTED;
    double since = W.t - beganAt;
    const SimNetwork* n = routerOn ? find(target) : nullptr;
    if (!n) return since > joinSeconds + 1 ? WL_NO_SSID_AVAIL : WL_DISCONNECTED;
    if (n->pass != targetPass) return since > joinSeconds + 1.5 ? WL_CONNECT_FAILED : WL_DISCONNECTED;
    return since >= joinSeconds ? WL_CONNECTED : WL_DISCONNECTED;
}

wl_status_t WiFiClass::status() {
    W.advance(20e-6);
    return settledStatus();
}

void WiFiClass::setRouter(bool on) {
    if (on && !routerOn && beganAt >= 0) beganAt = W.t;  // the driver's own reconnect starts again
    routerOn = on;
}

bool WiFiClass::mode(wifi_mode_t m) {
    if (m != WIFI_OFF) W.radioStarted = W.wifiStarted = true;
    if (!(m & WIFI_STA)) beganAt = -1;
    if (!(m & WIFI_AP)) apUp = false;
    mode_ = m;
    return true;
}

wl_status_t WiFiClass::begin(const char* ssid, const char* pass) {
    if (!(mode_ & WIFI_STA)) mode_ = (wifi_mode_t)(mode_ | WIFI_STA);
    target = ssid;
    targetPass = pass ? pass : "";
    beganAt = W.t;
    return WL_DISCONNECTED;
}

bool WiFiClass::reconnect() {
    if (beganAt < 0) return false;
    beganAt = W.t;
    return true;
}

bool WiFiClass::disconnect(bool, bool) {
    beganAt = -1;
    return true;
}

String WiFiClass::SSID() { return settledStatus() == WL_CONNECTED ? target : String(); }

int32_t WiFiClass::RSSI() {
    const SimNetwork* n = settledStatus() == WL_CONNECTED ? find(target) : nullptr;
    return n ? n->rssi : 0;
}

bool WiFiClass::softAP(const char*, const char*, int, int, int) {
    mode_ = (wifi_mode_t)(mode_ | WIFI_AP);
    apUp = true;
    return true;
}

int16_t WiFiClass::scanNetworks(bool async) {
    scanAt = W.t;
    if (async) return WIFI_SCAN_RUNNING;
    delay((unsigned long)(scanSeconds * 1000));
    return scanComplete();
}

int16_t WiFiClass::scanComplete() {
    if (scanAt < 0) return WIFI_SCAN_FAILED;
    if (W.t - scanAt < scanSeconds) return WIFI_SCAN_RUNNING;
    if (results.empty() && routerOn) results = networks;
    return (int16_t)results.size();
}
