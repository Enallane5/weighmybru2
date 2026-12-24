#include "WiFiManager.h"
#include <Preferences.h>

// A pretend neighbourhood: joining one of these with any password of 8+ characters works.
static const struct { const char* ssid; int rssi; } nearby[] = {
    {"HomeWiFi", -48}, {"Kitchen-5G", -61}, {"Neighbour", -79}};

static bool wifiOn = true;
static bool joined = false;

static String stored(const char* key) {
    Preferences p;
    p.begin("simwifi", true);
    String v = p.getString(key, "");
    p.end();
    return v;
}

static void store(const char* key, const String& v) {
    Preferences p;
    p.begin("simwifi", false);
    p.putString(key, v);
    p.end();
}

static bool known(const char* ssid) {
    for (auto& n : nearby)
        if (!strcmp(n.ssid, ssid)) return true;
    return false;
}

void setupWiFi() { joined = known(stored("ssid").c_str()); }
void setupWiFiForced() { setupWiFi(); }
void saveWiFiCredentials(const char* s, const char* p) { store("ssid", s); store("pass", p); }
void clearWiFiCredentials() { store("ssid", ""); store("pass", ""); joined = false; }
void loadWiFiCredentials(char* s, char* p, size_t n) {
    strncpy(s, stored("ssid").c_str(), n);
    strncpy(p, stored("pass").c_str(), n);
}
bool loadWiFiCredentialsFromEEPROM() { return stored("ssid").length() > 0; }
String getStoredSSID() { return stored("ssid"); }
String getStoredPassword() { return stored("pass"); }
void setupmDNS() {}
void printWiFiStatus() {}
void maintainWiFi() {}
bool attemptSTAConnection(const char* ssid, const char* pass) {
    joined = wifiOn && known(ssid) && strlen(pass) >= 8;
    return joined;
}
void switchToAPMode() { joined = false; }
void applySuperMiniAntennaFix() {}
void applyAPModePowerOptimization() {}
int getWiFiSignalStrength() {
    for (auto& n : nearby)
        if (joined && stored("ssid") == n.ssid) return n.rssi;
    return 0;
}
String getWiFiSignalQuality() { return joined ? "Good" : "Not connected"; }
String getWiFiConnectionInfo() {
    if (!joined) return "{\"connected\":false}";
    return "{\"connected\":true,\"ssid\":\"" + stored("ssid") + "\",\"rssi\":" + String(getWiFiSignalStrength()) + "}";
}
String scanWiFiNetworks() {
    String json = "{\"networks\":[";
    for (size_t i = 0; i < sizeof nearby / sizeof *nearby; i++) {
        if (i) json += ",";
        json += "{\"ssid\":\"" + String(nearby[i].ssid) + "\",\"rssi\":" + String(nearby[i].rssi) + ",\"encryption\":3,\"channel\":6}";
    }
    return json + "],\"count\":3}";
}
bool isWiFiEnabled() { return wifiOn; }
void enableWiFi() { wifiOn = true; }
void disableWiFi() { wifiOn = false; joined = false; }
void toggleWiFi() { wifiOn ? disableWiFi() : enableWiFi(); }
bool loadWiFiEnabledState() { return true; }
void saveWiFiEnabledState(bool e) { wifiOn = e; }
void resetWiFiEnabledState() {}
bool setHotspotPassword(const String& p) { store("hotspot", p); return true; }
bool hasHotspotPassword() { return stored("hotspot").length() > 0; }
bool simWiFiJoined() { return joined; }
