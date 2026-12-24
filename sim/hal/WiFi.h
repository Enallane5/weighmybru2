#pragma once
#include "esp_wifi.h"
#define WL_CONNECTED 3
#define WL_DISCONNECTED 6
typedef enum { WIFI_OFF, WIFI_STA, WIFI_AP, WIFI_AP_STA } wifi_mode_t;
struct IPAddress { String toString() const { return "192.168.4.1"; } };
bool simWiFiJoined();
String getStoredSSID();
bool isWiFiEnabled();
struct WiFiClass {
    int status() { return simWiFiJoined() ? WL_CONNECTED : WL_DISCONNECTED; }
    IPAddress localIP() { return {}; }
    IPAddress softAPIP() { return {}; }
    String SSID() { return simWiFiJoined() ? getStoredSSID() : ""; }
    wifi_mode_t getMode() { return !isWiFiEnabled() ? WIFI_OFF : simWiFiJoined() ? WIFI_STA : WIFI_AP; }
    bool mode(wifi_mode_t) { return true; }
    bool disconnect(bool = false, bool = false) { return true; }
    bool setSleep(bool) { return true; }
    int32_t RSSI() { return -50; }
    void macAddress(uint8_t* m) { static const uint8_t a[6] = {0x24, 0x0A, 0xC4, 0, 0, 1}; memcpy(m, a, 6); }
};
extern WiFiClass WiFi;
