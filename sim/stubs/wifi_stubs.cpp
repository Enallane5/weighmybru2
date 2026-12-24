#include "WiFiManager.h"

static bool wifiOn = true;
void setupWiFi() {}
void setupWiFiForced() {}
void saveWiFiCredentials(const char*, const char*) {}
void clearWiFiCredentials() {}
void loadWiFiCredentials(char* s, char* p, size_t) { s[0] = p[0] = 0; }
bool loadWiFiCredentialsFromEEPROM() { return false; }
String getStoredSSID() { return ""; }
String getStoredPassword() { return ""; }
void setupmDNS() {}
void printWiFiStatus() {}
void maintainWiFi() {}
bool attemptSTAConnection(const char*, const char*) { return false; }
void switchToAPMode() {}
void applySuperMiniAntennaFix() {}
void applyAPModePowerOptimization() {}
int getWiFiSignalStrength() { return -50; }
String getWiFiSignalQuality() { return "Good"; }
String getWiFiConnectionInfo() { return "{}"; }
String scanWiFiNetworks() { return "[]"; }
bool isWiFiEnabled() { return wifiOn; }
void enableWiFi() { wifiOn = true; }
void disableWiFi() { wifiOn = false; }
void toggleWiFi() { wifiOn = !wifiOn; }
bool loadWiFiEnabledState() { return true; }
void saveWiFiEnabledState(bool e) { wifiOn = e; }
void resetWiFiEnabledState() {}
bool setHotspotPassword(const String&) { return true; }
bool hasHotspotPassword() { return false; }
