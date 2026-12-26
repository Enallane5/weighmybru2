#ifndef WIFI_MANAGER_H
#define WIFI_MANAGER_H

#include <WiFi.h>
#include <Preferences.h>
#include <ESPmDNS.h>

// Configuration for SuperMini antenna fix
// Set to true to enable maximum power mode for boards with poor antenna design
#define ENABLE_SUPERMINI_ANTENNA_FIX true

void setupWiFi();
void saveWiFiCredentials(const char* ssid, const char* password);
void clearWiFiCredentials(); // Clear stored WiFi credentials
void loadWiFiCredentials(char* ssid, char* password, size_t maxLen);
bool loadWiFiCredentialsFromEEPROM(); // Load and cache WiFi credentials from EEPROM
String getStoredSSID();
String getStoredPassword();
void setupWiFi(); // Setup WiFi based on saved preferences
void setupWiFiForced(); // Force WiFi setup regardless of saved state (for power optimization)
void setupmDNS(); // Setup mDNS for weighmybru.local hostname
void printWiFiStatus(); // Print detailed WiFi status for debugging
void maintainWiFi(); // Periodic WiFi maintenance to ensure AP stability
void requestSTAConnection(const char* ssid, const char* password); // Join a network from the main loop
String wifiJoinStatus(); // JSON fields describing the last join request
void switchToAPMode(); // Switch back to AP mode if STA connection fails
void applySuperMiniAntennaFix(); // Apply maximum power settings for problematic SuperMini boards
void applyAPModePowerOptimization(); // Apply power optimizations specifically for AP mode to reduce battery consumption
int getWiFiSignalStrength(); // Get current WiFi signal strength in dBm
String getWiFiSignalQuality(); // Get WiFi signal quality description
String getWiFiConnectionInfo(); // Get detailed WiFi connection information
String scanWiFiNetworks(); // Networks as JSON, or "" while a background scan runs

// WiFi Power Management
bool isWiFiEnabled(); // Check if WiFi is currently enabled
void enableWiFi(); // Enable WiFi and restore previous mode
void disableWiFi(); // Disable WiFi completely to save battery
void setWiFiOffHook(void (*fn)()); // runs before the radio goes off
void toggleWiFi(); // Toggle WiFi on/off
bool loadWiFiEnabledState(); // Load WiFi enabled state from preferences
void saveWiFiEnabledState(bool enabled); // Save WiFi enabled state to preferences
void resetWiFiEnabledState(); // Clear WiFi state from all storage (debug function)

bool setHotspotPassword(const String& pass);
bool hasHotspotPassword();

#endif
