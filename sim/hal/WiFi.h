#pragma once
// A home router and the ESP32's WiFi as the firmware sees them. Joining takes a
// few seconds, the router can be switched off and on, and scans take time.
#include "esp_wifi.h"
#include <vector>

typedef enum { WL_IDLE_STATUS = 0, WL_NO_SSID_AVAIL = 1, WL_SCAN_COMPLETED = 2, WL_CONNECTED = 3,
               WL_CONNECT_FAILED = 4, WL_CONNECTION_LOST = 5, WL_DISCONNECTED = 6 } wl_status_t;
typedef enum { WIFI_OFF = 0, WIFI_STA = 1, WIFI_AP = 2, WIFI_AP_STA = 3 } wifi_mode_t;
typedef enum { WIFI_POWER_19_5dBm = 78, WIFI_POWER_15dBm = 60, WIFI_POWER_8_5dBm = 34 } wifi_power_t;
#define WIFI_SCAN_RUNNING (-1)
#define WIFI_SCAN_FAILED (-2)

struct IPAddress {
    uint8_t b[4] = {0, 0, 0, 0};
    IPAddress() {}
    IPAddress(uint8_t a, uint8_t c, uint8_t d, uint8_t e) : b{a, c, d, e} {}
    String toString() const { return String(b[0]) + "." + String(b[1]) + "." + String(b[2]) + "." + String(b[3]); }
};

struct SimNetwork { String ssid, pass; int rssi; };

class WiFiClass {
public:
    // the world around the scale
    std::vector<SimNetwork> networks{{"HomeWiFi", "espresso1", -48}, {"Kitchen-5G", "kitchen99", -61}, {"Neighbour", "nope-nope", -79}};
    bool routerOn = true;
    double joinSeconds = 2.5, scanSeconds = 2.5;
    void setRouter(bool on);

    bool mode(wifi_mode_t m);
    bool mode(int m) { return mode((wifi_mode_t)m); }
    wifi_mode_t getMode() { return mode_; }
    wl_status_t begin(const char* ssid, const char* pass = nullptr);
    bool reconnect();
    bool disconnect(bool = false, bool = false);
    wl_status_t status();
    bool setAutoReconnect(bool) { return true; }
    String SSID();
    String SSID(int i) { return i < (int)results.size() ? results[i].ssid : String(); }
    int32_t RSSI();
    int32_t RSSI(int i) { return i < (int)results.size() ? results[i].rssi : 0; }
    int encryptionType(int) { return 3; }
    int32_t channel() { return 6; }
    int32_t channel(int) { return 6; }
    IPAddress localIP() { return status() == WL_CONNECTED ? IPAddress(192, 168, 1, 57) : IPAddress(); }
    IPAddress gatewayIP() { return status() == WL_CONNECTED ? IPAddress(192, 168, 1, 1) : IPAddress(); }
    IPAddress dnsIP() { return gatewayIP(); }

    bool softAP(const char* ssid, const char* pass = nullptr, int ch = 1, int hidden = 0, int maxConn = 4);
    bool softAPConfig(IPAddress, IPAddress, IPAddress) { return true; }
    bool softAPdisconnect(bool = false) { apUp = false; return true; }
    IPAddress softAPIP() { return IPAddress(192, 168, 4, 1); }
    String softAPmacAddress() { return "24:0A:C4:00:00:02"; }
    uint8_t softAPgetStationNum() { return apUp ? 1 : 0; }

    bool setTxPower(wifi_power_t p) { power = p; return true; }
    wifi_power_t getTxPower() { return power; }
    bool setSleep(bool s) { sleep = s; return true; }
    bool getSleep() { return sleep; }
    int16_t scanNetworks(bool async = false);
    int16_t scanComplete();
    void scanDelete() { results.clear(); scanAt = -1; }
    void macAddress(uint8_t* m) { static const uint8_t a[6] = {0x24, 0x0A, 0xC4, 0, 0, 1}; memcpy(m, a, 6); }
    String macAddress() { return "24:0A:C4:00:00:01"; }

    wl_status_t settledStatus();  // what status() says, without moving time

private:
    wifi_mode_t mode_ = WIFI_OFF;
    wifi_power_t power = WIFI_POWER_19_5dBm;
    bool sleep = true, apUp = false;
    String target, targetPass;
    double beganAt = -1, scanAt = -1;
    std::vector<SimNetwork> results;
    const SimNetwork* find(const String& ssid);
};
extern WiFiClass WiFi;
