#include <Update.h>
#include <ESPAsyncWebServer.h>
#include <LittleFS.h>
#include "WebServer.h"
#include "Brew.h"
#include "ShotLog.h"
#include "Trace.h"
#include "Scale.h"
#include "WiFiManager.h"
#include <Preferences.h>
#include <atomic>
#include "FlowRate.h"
#include "Calibration.h"
#include "BluetoothScale.h"
#include "Version.h"

Preferences preferences;

// Cache for display settings to avoid repeated slow EEPROM reads
static int cachedDecimals = -1; // -1 indicates not cached yet
static unsigned long lastDecimalCacheTime = 0;
const unsigned long DECIMAL_CACHE_TIMEOUT = 300000; // 5 minutes cache timeout

int getCachedDecimals() {
    // Fast path - return immediately if already cached and recent
    if (cachedDecimals != -1 && (millis() - lastDecimalCacheTime < DECIMAL_CACHE_TIMEOUT)) {
        return cachedDecimals;
    }
    
    unsigned long startTime = millis();
    
    if (preferences.begin("display", false)) {
        cachedDecimals = preferences.getInt("decimals", 1);
        preferences.end();
        lastDecimalCacheTime = millis();
        Serial.printf("Display: OK in %lums\n", millis() - startTime);
    } else {
        cachedDecimals = 1; // Use default
        lastDecimalCacheTime = millis();
        Serial.println("Display: FAIL");
    }
    
    return cachedDecimals;
}

void setCachedDecimals(int decimals) {
    Serial.println("Saving decimal setting...");
    unsigned long startTime = millis();
    
    if (preferences.begin("display", false)) {
        preferences.putInt("decimals", decimals);
        preferences.end();
        cachedDecimals = decimals; // Update cache
        lastDecimalCacheTime = millis();
        Serial.printf("Decimal setting saved in %lu ms\n", millis() - startTime);
    } else {
        Serial.println("ERROR: Failed to save decimal setting to EEPROM");
    }
}

void diagnoseEEPROMPerformance() {
    Serial.println("=== EEPROM Performance Diagnostics ===");
    
    // Test WiFi preferences
    unsigned long startTime = millis();
    Preferences testPrefs;
    if (testPrefs.begin("test", false)) {
        testPrefs.putInt("testkey", 42);
        testPrefs.getInt("testkey", 0);
        testPrefs.end();
        Serial.printf("EEPROM test write/read took: %lu ms\n", millis() - startTime);
    } else {
        Serial.println("ERROR: Cannot open test preferences namespace");
    }
    
    // Test existing namespaces
    startTime = millis();
    if (testPrefs.begin("wifi", true)) {
        String ssid = testPrefs.getString("ssid", "");
        testPrefs.end();
        Serial.printf("WiFi namespace read took: %lu ms\n", millis() - startTime);
    } else {
        Serial.println("ERROR: Cannot open wifi preferences namespace");
    }
    
    startTime = millis();
    if (testPrefs.begin("display", true)) {
        testPrefs.getInt("decimals", 1);
        testPrefs.end();
        Serial.printf("Display namespace read took: %lu ms\n", millis() - startTime);
    } else {
        Serial.println("ERROR: Cannot open display preferences namespace");
    }
    
    Serial.println("=== End Diagnostics ===");
}

AsyncWebServer server(80);
static AsyncEventSource events("/events");

static Scale* liveScale;
static FlowRate* liveFlow;
static Brew* liveBrew;
static ShotLog* liveShots;
static BatteryMonitor* liveBattery;
static Trace* liveTrace;
static BluetoothScale* liveBle;
static SmbComms* liveSmb;

static void num(char*& p, char* end, const char* key, float v, int digits) {
  if (p >= end) return;
  if (isnan(v)) p += snprintf(p, end - p, ",\"%s\":null", key);
  else p += snprintf(p, end - p, ",\"%s\":%.*f", key, digits, v);
}

static void sendStatus(AsyncEventSourceClient* client) {
  char json[200];
  snprintf(json, sizeof json,
           "{\"battery\":%d,\"voltage\":%.2f,\"low\":%s,\"ble\":%s,\"rssi\":%d,\"smb\":%s,\"shots\":%d,\"version\":\"%s\"}",
           liveBattery->getBatteryPercentage(), liveBattery->getBatteryVoltage(),
           liveBattery->isLowBattery() ? "true" : "false", liveBle->isConnected() ? "true" : "false",
           getWiFiSignalStrength(), liveSmb->isPaired() ? "true" : "false", liveShots->count(),
           WEIGHMYBRU_VERSION_STRING);
  if (client) client->send(json, "status", 0, 2000);
  else events.send(json, "status");
}

// Live readings for open pages: 10 per second, plus battery and links every few seconds.
// A page that falls behind is skipped rather than queued.
// Restarts are left to the main loop so the reply gets out first.
static uint32_t restartAt = 0;

// One update at a time. A transfer that stops arriving is given up, so the scale doesn't keep
// refusing shots and the filesystem comes back.
static const uint32_t STALLED_MS = 15000;
struct UpdateJob {
  AsyncWebServerRequest* owner = nullptr;
  bool fs = false, begun = false, unmounted = false;
  uint32_t lastData = 0;
  String error;
};
static UpdateJob job;

static void endJob() {
  if (job.begun) Update.abort();
  if (job.unmounted) LittleFS.begin(false);
  if (liveBrew) liveBrew->setUpdating(false);
  job = UpdateJob();
}

static const char* refuseUpdate(bool fs, const uint8_t* data, size_t len) {
  if (liveBrew->status().state == Brew::RUNNING) return "Not during a shot";
  if (liveBattery->hasBattery() && liveBattery->isCriticalBattery()) return "Battery too low to update";
  if (liveTrace->busy()) return "Stop the sensor recording first";
  if (fs) return len >= 16 && memcmp(data + 8, "littlefs", 8) == 0 ? nullptr : "Not a filesystem image";
  if (len < 24 || data[0] != 0xE9) return "Not a firmware file";
  if ((data[12] | data[13] << 8) != 0x0009) return "Firmware for a different chip";   // 9: ESP32-S3
  return nullptr;
}

// One web page file replaced on its own, written beside the old one and renamed over it, so saved
// shots and notes stay as they are.
struct AssetJob {
  AsyncWebServerRequest* owner = nullptr;
  File file;
  String name, error;
  uint32_t lastData = 0;
};
static AssetJob asset;

static bool webFileName(const String& n) {
  if (n.length() == 0 || n.length() > 31 || n[0] == '.') return false;
  for (unsigned i = 0; i < n.length(); i++) {
    char c = n[i];
    if (!isalnum((unsigned char)c) && c != '.' && c != '-' && c != '_') return false;
  }
  const char* ext = strrchr(n.c_str(), '.');
  static const char* ok[] = {".html", ".css", ".js", ".png", ".svg", ".ico", ".json", ".gz"};
  for (const char* e : ok)
    if (ext && !strcmp(ext, e)) return true;
  return false;
}

static void endAsset() {
  if (asset.file) asset.file.close();
  if (asset.name.length()) LittleFS.remove("/" + asset.name + ".new");
  asset = AssetJob();
}

// The browser's machines, grinders, coffees, recipes and shot notes, kept as the browser sends them.
// The web task hands the text over and the main loop writes it, beside the old file and renamed over it.
static const char* COMPANION = "/companion.json";
static const size_t COMPANION_MAX = 24 * 1024;
static String companionNext;
static std::atomic<bool> companionWaiting{false};

static void saveCompanion() {
  if (!companionWaiting.load()) return;
  File f = LittleFS.open("/companion.new", FILE_WRITE);
  bool ok = f && f.print(companionNext) == companionNext.length();
  if (f) f.close();
  if (ok && !LittleFS.rename("/companion.new", COMPANION)) {
    LittleFS.remove(COMPANION);
    ok = LittleFS.rename("/companion.new", COMPANION);
  }
  if (!ok) LittleFS.remove("/companion.new");
  companionNext = String();
  companionWaiting.store(false);
}

void webLoop() {
  static uint32_t lastLive = 0, lastStatus = 0;
  uint32_t now = millis();
  saveCompanion();
  if (job.owner && now - job.lastData > STALLED_MS) endJob();
  if (asset.owner && now - asset.lastData > STALLED_MS) endAsset();
  if (restartAt && (int32_t)(now - restartAt) >= 0 && !liveBrew->busy()) {
    restartAt = 0;
    liveSmb->linkDown();
    ESP.restart();
  }
  if (!liveBrew || !events.count() || now - lastLive < 100) return;
  lastLive = now;
  if (events.avgPacketsWaiting() > 4) return;

  Brew::Status s = liveBrew->status();
  char json[360];
  char* p = json;
  char* end = json + sizeof json;
  p += snprintf(p, end - p, "{\"state\":%d,\"phase\":%d,\"flags\":%u,\"ms\":%lu", s.state, s.phase, s.flags,
                (unsigned long)s.elapsedMs);
  num(p, end, "weight", s.weight, 2);
  num(p, end, "flow", s.flow, 2);
  num(p, end, "dose", s.dose > 0 ? s.dose : NAN, 1);
  num(p, end, "target", s.target, 1);
  num(p, end, "ratio", s.ratio, 2);
  num(p, end, "first_drop", s.firstDrop, 1);
  num(p, end, "avg_flow", s.avgFlow, 2);
  num(p, end, "jitter", s.jitter, 3);
  num(p, end, "sps", s.sps, 1);
  if (p < end) snprintf(p, end - p, ",\"cue\":%s,\"manual\":%s,\"overload\":%s,\"sensor\":%s,\"gaps\":%lu}",
                        s.cue ? "true" : "false", s.manual ? "true" : "false", s.overload ? "true" : "false",
                        s.sensorOk ? "true" : "false", (unsigned long)s.gaps);
  events.send(json, "live");

  if (now - lastStatus >= 3000) {
    lastStatus = now;
    sendStatus(nullptr);
  }
}

/*
 * API Endpoints for External Brewing Systems (e.g., GaggiMate):
 * 
 * Ultra-fast weight reading (minimal latency):
 * GET /api/brew/weight
 * Response: "45.2" (weight in grams, 1 decimal)
 * 
 * Fast brewing status:
 * GET /api/brew/status  
 * Response: {"w":45.2,"f":2.1} (weight and flowrate)
 * 
 * Standard dashboard:
 * GET /api/dashboard
 * Response: {"weight":45.23,"flowrate":2.15}
 */

void setupWebServer(Scale &scale, FlowRate &flowRate, BluetoothScale &bluetoothScale, Display &display, BatteryMonitor &battery, SmbComms &smb, PowerManager &powerManager, Brew &brew, ShotLog &shots, Trace &trace) {
  if (!LittleFS.begin()) {
    Serial.println();
    Serial.println("=====================================");
    Serial.println("FILESYSTEM NOT FOUND!");
    Serial.println("=====================================");
    Serial.println("The LittleFS filesystem failed to mount.");
    Serial.println("This means the web interface files are missing.");
    Serial.println();
    Serial.println("To fix this, please run:");
    Serial.println("  pio run -t uploadfs");
    Serial.println();
    Serial.println("Or in PlatformIO IDE:");
    Serial.println("  Project Tasks → Platform → Upload Filesystem Image");
    Serial.println();
    Serial.println("The scale will continue to work, but the web interface will be unavailable.");
    Serial.println("=====================================");
    Serial.println();
    return;
  }

  // Halves of single-file uploads cut off by a restart.
  {
    String stale[8];
    int n = 0;
    File root = LittleFS.open("/");
    if (root && root.isDirectory())
      for (File f = root.openNextFile(); f && n < 8; f = root.openNextFile()) {
        String name = f.name();
        if (name.endsWith(".new")) stale[n++] = "/" + name;
      }
    for (int i = 0; i < n; i++) LittleFS.remove(stale[i]);
  }

  liveScale = &scale;
  liveFlow = &flowRate;
  liveBrew = &brew;
  liveShots = &shots;
  liveBattery = &battery;
  liveTrace = &trace;
  liveBle = &bluetoothScale;
  liveSmb = &smb;
  events.onConnect([](AsyncEventSourceClient* client) { sendStatus(client); });
  server.addHandler(&events);

  // Run EEPROM diagnostics
  diagnoseEEPROMPerformance();

  // Pre-cache settings to avoid delays on first page load
  Serial.println("Pre-caching settings for faster page loads...");
  display.setDecimals(getCachedDecimals());
  getStoredSSID();            // This will cache WiFi credentials

  // Register API route first
  server.on("/api/dashboard", HTTP_GET, [&scale, &brew, &battery, &bluetoothScale](AsyncWebServerRequest *request) {
    Brew::Status s = brew.status();
    String json = "{";
    json += "\"weight\":" + String(s.weight, 2) + ",";
    json += "\"flowrate\":" + String(s.flow, 1) + ",";
    json += "\"scale_connected\":" + String(scale.isHX711Connected() ? "true" : "false") + ",";
    json += "\"filter_state\":\"" + scale.getFilterState() + "\",";
    
    // Always show unified mode
    json += "\"mode\":\"UNIFIED\",";
    
    unsigned long elapsedTime = s.elapsedMs;
    unsigned long minutes = elapsedTime / 60000;
    unsigned long seconds = (elapsedTime % 60000) / 1000;
    unsigned long milliseconds = elapsedTime % 1000;
    char timerText[16];
    snprintf(timerText, sizeof timerText, "%lu:%02lu.%03lu", minutes, seconds, milliseconds);
    json += "\"timer_running\":" + String(s.state == Brew::RUNNING ? "true" : "false") + ",";
    json += "\"timer_elapsed\":" + String(elapsedTime) + ",";
    json += "\"timer_display\":\"" + String(timerText) + "\",";
    json += "\"timer_avg_flowrate\":" + (s.avgFlow > 0 ? String(s.avgFlow, 2) : String("null"));

    // Add battery information
    json += ",\"battery_voltage\":" + String(battery.getBatteryVoltage(), 2);
    json += ",\"battery_percentage\":" + String(battery.getBatteryPercentage());
    json += ",\"battery_status\":\"" + battery.getBatteryStatus() + "\"";
    json += ",\"battery_segments\":" + String(battery.getBatterySegments());
    json += ",\"battery_low\":" + String(battery.isLowBattery() ? "true" : "false");
    json += ",\"battery_critical\":" + String(battery.isCriticalBattery() ? "true" : "false");
    
    // Add signal strength information
    json += ",\"wifi_signal_strength\":" + String(getWiFiSignalStrength());
    json += ",\"wifi_signal_quality\":\"" + getWiFiSignalQuality() + "\"";
    json += ",\"bluetooth_connected\":" + String(bluetoothScale.isConnected() ? "true" : "false");
    json += ",\"bluetooth_signal_strength\":" + String(bluetoothScale.getBluetoothSignalStrength());
    
    // Add device version information
    json += ",\"device_version\":\"" + String(WEIGHMYBRU_VERSION_STRING) + "\"";
    json += ",\"device_board\":\"" + String(WEIGHMYBRU_BOARD_NAME) + "\"";
    json += ",\"device_build_date\":\"" + String(WEIGHMYBRU_BUILD_DATE) + "\"";
    json += ",\"device_full_version\":\"" + String(WEIGHMYBRU_FULL_VERSION) + "\"";
    
    json += "}";
    request->send(200, "application/json", json);
  });

  // A start from the web page is a deliberate press, so it may switch a paired StopMyBru on.
  server.on("/api/timer/start", HTTP_POST, [&brew](AsyncWebServerRequest *request) {
    if (brew.post(Command::START_PUMP, Command::WEB)) request->send(200, "text/plain", "Timer started");
    else request->send(503, "text/plain", "Busy, try again");
  });

  server.on("/api/timer/stop", HTTP_POST, [&brew](AsyncWebServerRequest *request) {
    if (brew.post(Command::STOP, Command::WEB)) request->send(200, "text/plain", "Timer stopped");
    else request->send(503, "text/plain", "Busy, try again");
  });

  server.on("/api/timer/reset", HTTP_POST, [&brew](AsyncWebServerRequest *request) {
    if (brew.post(Command::RESET, Command::WEB)) request->send(200, "text/plain", "Timer reset");
    else request->send(503, "text/plain", "Busy, try again");
  });

  server.on("/api/weight", HTTP_GET, [&brew](AsyncWebServerRequest *request) {
    request->send(200, "text/plain", String(brew.status().weight));
  });

  // Lightweight weight-only endpoint for brewing applications
  server.on("/api/weight-fast", HTTP_GET, [&brew](AsyncWebServerRequest *request) {
    request->send(200, "text/plain", String(brew.status().weight, 2));
  });

  // Brewing mode endpoints for external devices like GaggiMate
  server.on("/api/brew/weight", HTTP_GET, [&brew](AsyncWebServerRequest *request) {
    request->send(200, "text/plain", String(brew.status().weight, 1));
  });
  
  server.on("/api/brew/status", HTTP_GET, [&brew](AsyncWebServerRequest *request) {
    Brew::Status s = brew.status();
    String json = "{\"w\":" + String(s.weight, 1) + ",\"f\":" + String(s.flow, 1) + "}";
    request->send(200, "application/json", json);
  });

  // Battery calibration endpoints (must be before general /api/battery route)
  server.on("/api/battery/calibrate", HTTP_POST, [&battery](AsyncWebServerRequest *request) {
    if (request->hasParam("actualVoltage", true)) {
      String value = request->getParam("actualVoltage", true)->value();
      float actualVoltage = value.toFloat();
      if (actualVoltage > 0.0f && actualVoltage <= 5.0f) {
        battery.calibrateVoltage(actualVoltage);
        String json = "{";
        json += "\"status\":\"success\",";
        json += "\"message\":\"Battery calibrated to " + String(actualVoltage, 3) + "V\",";
        json += "\"new_voltage\":" + String(battery.getBatteryVoltage(), 3) + ",";
        json += "\"new_percentage\":" + String(battery.getBatteryPercentage()) + ",";
        json += "\"calibration_offset\":" + String(battery.getCalibrationOffset(), 3);
        json += "}";
        request->send(200, "application/json", json);
      } else {
        request->send(400, "application/json", "{\"status\":\"error\",\"message\":\"Invalid voltage. Must be between 0.1V and 5.0V\"}");
      }
    } else {
      request->send(400, "application/json", "{\"status\":\"error\",\"message\":\"Missing 'actualVoltage' parameter\"}");
    }
  });

  // GET version for easy browser access
  server.on("/api/battery/calibrate", HTTP_GET, [&battery](AsyncWebServerRequest *request) {
    if (request->hasParam("voltage")) {
      String value = request->getParam("voltage")->value();
      float actualVoltage = value.toFloat();
      if (actualVoltage > 0.0f && actualVoltage <= 5.0f) {
        float beforeVoltage = battery.getBatteryVoltage();
        int beforePercentage = battery.getBatteryPercentage();
        
        battery.calibrateVoltage(actualVoltage);
        
        float afterVoltage = battery.getBatteryVoltage();
        int afterPercentage = battery.getBatteryPercentage();
        
        String json = "{";
        json += "\"status\":\"success\",";
        json += "\"message\":\"Battery calibrated successfully\",";
        json += "\"before_voltage\":" + String(beforeVoltage, 3) + ",";
        json += "\"before_percentage\":" + String(beforePercentage) + ",";
        json += "\"after_voltage\":" + String(afterVoltage, 3) + ",";
        json += "\"after_percentage\":" + String(afterPercentage) + ",";
        json += "\"target_voltage\":" + String(actualVoltage, 3) + ",";
        json += "\"calibration_offset\":" + String(battery.getCalibrationOffset(), 3);
        json += "}";
        request->send(200, "application/json", json);
        Serial.printf("Battery calibrated via GET: %.3fV (was %.3fV, now %.3fV)\n", actualVoltage, beforeVoltage, afterVoltage);
      } else {
        request->send(400, "application/json", "{\"status\":\"error\",\"message\":\"Invalid voltage. Must be between 0.1V and 5.0V\"}");
      }
    } else {
      request->send(400, "application/json", "{\"status\":\"error\",\"message\":\"Missing 'voltage' parameter. Use ?voltage=4.30\"}");
    }
  });

  // Battery monitoring endpoint (general status)
  server.on("/api/battery", HTTP_GET, [&battery](AsyncWebServerRequest *request) {
    String json = "{";
    json += "\"voltage\":" + String(battery.getBatteryVoltage(), 3);
    json += ",\"percentage\":" + String(battery.getBatteryPercentage());
    json += ",\"status\":\"" + battery.getBatteryStatus() + "\"";
    json += ",\"segments\":" + String(battery.getBatterySegments());
    json += ",\"low_battery\":" + String(battery.isLowBattery() ? "true" : "false");
    json += ",\"critical_battery\":" + String(battery.isCriticalBattery() ? "true" : "false");
    json += ",\"charging\":" + String(battery.isCharging() ? "true" : "false");
    json += ",\"calibration_offset\":" + String(battery.getCalibrationOffset(), 3);
    json += "}";
    request->send(200, "application/json", json);
  });

  // Battery debug endpoint for troubleshooting
  server.on("/api/battery/debug", HTTP_GET, [&battery](AsyncWebServerRequest *request) {
    // We need to expose the raw ADC reading for debugging
    // Let's create a temporary battery instance to get raw data
    int rawADC = analogRead(7); // GPIO7 battery pin
    float rawVoltage = ((float)rawADC / 4095.0f) * 3.3f;
    float dividedVoltage = rawVoltage * 2.0f; // Apply voltage divider ratio
    
    String json = "{";
    json += "\"raw_adc\":" + String(rawADC) + ",";
    json += "\"raw_voltage\":" + String(rawVoltage, 3) + ",";
    json += "\"divided_voltage\":" + String(dividedVoltage, 3) + ",";
    json += "\"calibrated_voltage\":" + String(battery.getBatteryVoltage(), 3) + ",";
    json += "\"calibration_offset\":" + String(battery.getCalibrationOffset(), 3) + ",";
    json += "\"percentage\":" + String(battery.getBatteryPercentage());
    json += "}";
    request->send(200, "application/json", json);
  });

  server.on("/api/tare", HTTP_POST, [&brew](AsyncWebServerRequest *request){
    if (brew.post(Command::TARE, Command::WEB)) request->send(200, "text/plain", "Scale tared");
    else request->send(503, "text/plain", "Busy, try again");
  });

  // The barista's own marks for when the pump went on and off, for timing what a scale cannot see.
  server.on("/api/mark", HTTP_POST, [&brew](AsyncWebServerRequest *request) {
    String pump = request->hasParam("pump", true) ? request->getParam("pump", true)->value() : "";
    Command::Type t = pump == "on" ? Command::MARK_PUMP_ON : pump == "off" ? Command::MARK_PUMP_OFF : Command::NONE;
    if (t == Command::NONE) request->send(400, "text/plain", "Use pump=on or pump=off");
    else if (brew.post(t, Command::WEB)) request->send(200, "text/plain", "OK");
    else request->send(503, "text/plain", "Busy, try again");
  });

  server.on("/api/set-calibrationfactor", HTTP_POST, [&brew](AsyncWebServerRequest *request){
    if (!request->hasParam("calibrationfactor", true)) {
      request->send(400, "text/plain", "Missing 'calibrationfactor' parameter");
      return;
    }
    float f = request->getParam("calibrationfactor", true)->value().toFloat();
    if (!isfinite(f) || fabsf(f) < 1.0f) request->send(400, "text/plain", "Not a usable calibration factor");
    else if (brew.set(Brew::K_SCALE_FACTOR, f)) request->send(200, "text/plain", "Calibration factor updated to " + String(f, 3));
    else request->send(503, "text/plain", "Busy, try again");
  });

  server.on("/api/calibrate", HTTP_POST, [&scale, &brew](AsyncWebServerRequest *request){
    if (!request->hasParam("knownWeight", true)) {
      request->send(400, "text/plain", "Missing 'knownWeight' parameter");
      return;
    }
    float knownWeight = request->getParam("knownWeight", true)->value().toFloat();
    Brew::Status s = brew.status();
    if (!(knownWeight >= 1.0f && knownWeight <= 2000.0f) || !scale.isHX711Connected())
      request->send(400, "text/plain", "Invalid known weight or scale reading");
    else if (s.phase != Brew::READY && s.phase != Brew::COMPLETE && s.phase != Brew::ABORTED)
      request->send(409, "text/plain", "Not during a shot");
    else if (brew.post(Command::CALIBRATE, Command::WEB, knownWeight))
      request->send(200, "text/plain", "Calibrating with " + String(knownWeight, 1) + " g");
    else request->send(503, "text/plain", "Busy, try again");
  });

  server.on("/api/calibrationfactor", HTTP_GET, [&brew](AsyncWebServerRequest *request) {
    request->send(200, "text/plain", String(brew.status().calFactor, 6));
  });

  // Scale connection status endpoint
  server.on("/api/scale/status", HTTP_GET, [&scale, &brew](AsyncWebServerRequest *request) {
    static const char* const cal[] = {"none", "running", "done", "unsteady", "bad_weight", "cancelled", "no_sensor"};
    Brew::Status s = brew.status();
    String json = "{";
    json += "\"connected\":" + String(scale.isHX711Connected() && s.sensorOk ? "true" : "false") + ",";
    json += "\"weight\":" + String(s.weight, 2) + ",";
    json += "\"raw_value\":" + String(s.raw) + ",";
    json += "\"calibration_factor\":" + String(s.calFactor, 6) + ",";
    json += "\"calibration\":\"" + String(cal[s.calState < 7 ? s.calState : 0]) + "\",";
    json += "\"sample_rate\":" + String(s.sps, 1) + ",";
    json += "\"gaps\":" + String(s.gaps) + ",";
    json += "\"commands_lost\":" + String(s.commandsLost);
    json += "}";
    request->send(200, "application/json", json);
  });

  server.on("/api/wifi-creds", HTTP_GET, [](AsyncWebServerRequest *request) {
    String ssid = getStoredSSID();
    String json = "{\"ssid\":\"" + ssid + "\",\"password_set\":" + (getStoredPassword().length() ? "true" : "false") + "}";
    request->send(200, "application/json", json);
  });

  server.on("/api/wifi-creds", HTTP_POST, [](AsyncWebServerRequest *request) {
    if (request->hasParam("ssid", true) && request->hasParam("password", true)) {
      String ssid = request->getParam("ssid", true)->value();
      String password = request->getParam("password", true)->value();
      
      Serial.println("New WiFi credentials received via web interface");
      
      // Save credentials first
      saveWiFiCredentials(ssid.c_str(), password.c_str());
      
      requestSTAConnection(ssid.c_str(), password.c_str());
      request->send(202, "application/json", "{\"status\":\"connecting\"}");
    } else {
      request->send(400, "text/plain", "Missing SSID or password");
    }
  });

  server.on("/api/hotspot", HTTP_GET, [](AsyncWebServerRequest *request) {
    request->send(200, "application/json", String("{\"password_set\":") + (hasHotspotPassword() ? "true" : "false") + "}");
  });

  // Takes effect the next time the hotspot starts. Blank removes the password.
  server.on("/api/hotspot", HTTP_POST, [](AsyncWebServerRequest *request) {
    String pass = request->hasParam("password", true) ? request->getParam("password", true)->value() : "";
    if (setHotspotPassword(pass)) request->send(200, "text/plain", pass.length() ? "Hotspot password set" : "Hotspot is open");
    else request->send(400, "text/plain", "Use 8 to 63 characters, or leave blank for an open hotspot");
  });

  server.on("/api/wifi-creds", HTTP_DELETE, [](AsyncWebServerRequest *request) {
    clearWiFiCredentials();
    request->send(200, "text/plain", "WiFi credentials cleared. Reboot to apply changes.");
  });

  // WiFi Power Management endpoints
  server.on("/api/wifi-status", HTTP_GET, [](AsyncWebServerRequest *request) {
    String json = "{";
    json += "\"enabled\":" + String(isWiFiEnabled() ? "true" : "false") + ",";
    json += "\"connected\":" + String((WiFi.status() == WL_CONNECTED) ? "true" : "false");
    if (WiFi.status() == WL_CONNECTED) {
      json += ",\"ssid\":\"" + WiFi.SSID() + "\"";
    }
    json += "," + wifiJoinStatus();
    json += "}";
    request->send(200, "application/json", json);
  });

  // The main loop switches WiFi a moment later, so the reply gets out first.
  server.on("/api/wifi-toggle", HTTP_POST, [&brew](AsyncWebServerRequest *request) {
    if (isWiFiEnabled() && WiFi.getMode() != WIFI_OFF) {
      brew.post(Command::WIFI_DOWN, Command::WEB);
      request->send(200, "text/plain", "WiFi disabled for battery saving. Device will be inaccessible until WiFi is re-enabled.");
    } else {
      brew.post(Command::WIFI_UP, Command::WEB);
      request->send(200, "text/plain", "WiFi enabled");
    }
  });

  server.on("/api/wifi-enable", HTTP_POST, [&brew](AsyncWebServerRequest *request) {
    if (!request->hasParam("enabled", true)) {
      request->send(400, "text/plain", "Missing enabled parameter");
      return;
    }
    if (request->getParam("enabled", true)->value() == "true") {
      brew.post(Command::WIFI_UP, Command::WEB);
      request->send(200, "text/plain", "WiFi enabled");
    } else {
      brew.post(Command::WIFI_DOWN, Command::WEB);
      request->send(200, "text/plain", "WiFi disabled for battery saving. Device will be inaccessible until WiFi is re-enabled.");
    }
  });

  // WiFi Network Scanning
  server.on("/api/wifi-scan", HTTP_GET, [](AsyncWebServerRequest *request) {
    String scanResult = scanWiFiNetworks();
    if (scanResult.isEmpty()) request->send(202, "application/json", "{\"scanning\":true}");
    else request->send(200, "application/json", scanResult);
  });

  // Device information endpoint
  server.on("/api/device/info", HTTP_GET, [](AsyncWebServerRequest *request) {
    String json = "{";
    json += "\"version\":\"" + String(WEIGHMYBRU_VERSION_STRING) + "\",";
    json += "\"full_version\":\"" + String(WEIGHMYBRU_FULL_VERSION) + "\",";
    json += "\"board\":\"" + String(WEIGHMYBRU_BOARD_NAME) + "\",";
    json += "\"build_date\":\"" + String(WEIGHMYBRU_BUILD_DATE) + "\",";
    json += "\"build_time\":\"" + String(WEIGHMYBRU_BUILD_TIME) + "\",";
    json += "\"firmware_size\":" + String(ESP.getSketchSize()) + ",";
    json += "\"free_space\":" + String(ESP.getFreeSketchSpace()) + ",";
    json += "\"chip_model\":\"" + String(ESP.getChipModel()) + "\",";
    json += "\"chip_revision\":" + String(ESP.getChipRevision()) + ",";
    json += "\"cpu_frequency\":" + String(ESP.getCpuFreqMHz()) + ",";
    json += "\"flash_size\":" + String(ESP.getFlashChipSize()) + ",";
    json += "\"free_heap\":" + String(ESP.getFreeHeap()) + ",";
    json += "\"sdk_version\":\"" + String(ESP.getSdkVersion()) + "\"";
    json += "}";
    request->send(200, "application/json", json);
  });

  // Signal strength endpoint for WiFi and Bluetooth monitoring
  server.on("/api/signal-strength", HTTP_GET, [&bluetoothScale](AsyncWebServerRequest *request) {
    String json = "{";
    
    // WiFi signal strength
    json += "\"wifi\":" + getWiFiConnectionInfo() + ",";
    
    // Bluetooth signal strength
    json += "\"bluetooth\":" + bluetoothScale.getBluetoothConnectionInfo();
    
    json += "}";
    request->send(200, "application/json", json);
  });

  server.on("/api/decimal-setting", HTTP_GET, [](AsyncWebServerRequest *request) {
    int decimals = getCachedDecimals();
    String json = "{\"decimals\":" + String(decimals) + "}";
    request->send(200, "application/json", json);
  });

  server.on("/api/decimal-setting", HTTP_POST, [&display](AsyncWebServerRequest *request) {
    if (request->hasParam("decimals", true)) {
      int decimals = request->getParam("decimals", true)->value().toInt();
      if (decimals < 0) decimals = 0;
      if (decimals > 2) decimals = 2;
      setCachedDecimals(decimals);
      display.setDecimals(decimals);
      request->send(200, "text/plain", "Decimal setting saved.");
    } else {
      request->send(400, "text/plain", "Missing decimals parameter");
    }
  });

  server.on("/api/flowrate", HTTP_GET, [](AsyncWebServerRequest *request) {
    request->send(200, "text/plain", String(liveBrew->status().flow, 1));
  });

  // Bluetooth status API
  server.on("/api/bluetooth/status", HTTP_GET, [&bluetoothScale](AsyncWebServerRequest *request) {
    String json = "{";
    json += "\"connected\":" + String(bluetoothScale.isConnected() ? "true" : "false");
    json += "}";
    request->send(200, "application/json", json);
  });

  // Filter settings API endpoints
  server.on("/api/filter-settings", HTTP_GET, [&scale](AsyncWebServerRequest *request) {
    String json = "{";
    json += "\"brewingThreshold\":" + String(scale.getBrewingThreshold(), 2) + ",";
    json += "\"stabilityTimeout\":" + String(scale.getStabilityTimeout()) + ",";
    json += "\"medianSamples\":" + String(scale.getMedianSamples()) + ",";
    json += "\"averageSamples\":" + String(scale.getAverageSamples());
    json += "}";
    request->send(200, "application/json", json);
  });

  server.on("/api/filter-settings", HTTP_POST, [&brew](AsyncWebServerRequest *request) {
    String response = "{\"status\":\"success\",\"message\":\"";
    bool updated = false;
    
    if (request->hasParam("brewingThreshold", true)) {
      float threshold = request->getParam("brewingThreshold", true)->value().toFloat();
      brew.set(Brew::K_BREW_THRESHOLD, threshold);
      response += "Brewing threshold updated. ";
      updated = true;
    }
    if (request->hasParam("stabilityTimeout", true)) {
      unsigned long timeout = request->getParam("stabilityTimeout", true)->value().toInt();
      brew.set(Brew::K_STABILITY_TIMEOUT, timeout);
      response += "Stability timeout updated. ";
      updated = true;
    }
    if (request->hasParam("medianSamples", true)) {
      int samples = request->getParam("medianSamples", true)->value().toInt();
      brew.set(Brew::K_MEDIAN_SAMPLES, samples);
      response += "Median samples updated. ";
      updated = true;
    }
    if (request->hasParam("averageSamples", true)) {
      int samples = request->getParam("averageSamples", true)->value().toInt();
      brew.set(Brew::K_AVERAGE_SAMPLES, samples);
      response += "Average samples updated. ";
      updated = true;
    }
    
    if (updated) {
      response += "\"}";
      request->send(200, "application/json", response);
    } else {
      request->send(400, "application/json", "{\"status\":\"error\",\"message\":\"No valid parameters provided\"}");
    }
  });

  // Filter debug endpoint - shows current filter state
  server.on("/api/filter-debug", HTTP_GET, [&scale](AsyncWebServerRequest *request) {
    String json = "{";
    json += "\"filterState\":\"" + scale.getFilterState() + "\",";
    json += "\"brewingThreshold\":" + String(scale.getBrewingThreshold(), 2) + ",";
    json += "\"stabilityTimeout\":" + String(scale.getStabilityTimeout()) + ",";
    json += "\"medianSamples\":" + String(scale.getMedianSamples()) + ",";
    json += "\"averageSamples\":" + String(scale.getAverageSamples()) + ",";
    json += "\"currentWeight\":" + String(liveBrew->status().weight, 1);
    json += "}";
    request->send(200, "application/json", json);
  });

  // Combined settings endpoint for faster loading
  server.on("/api/settings", HTTP_GET, [&powerManager](AsyncWebServerRequest *request) {
    // Get WiFi credentials (from cache)
    String ssid = getStoredSSID();
    // Get decimal setting (from cache)
    int decimals = getCachedDecimals();
    
    // Combine into single JSON response including auto-sleep settings
    String json = "{";
    json += "\"ssid\":\"" + ssid + "\",";
    json += "\"password_set\":" + String(getStoredPassword().length() ? "true" : "false") + ",";
    json += "\"decimals\":" + String(decimals) + ",";
    json += "\"autoSleepEnabled\":" + String(powerManager.getAutoSleepEnabled() ? "true" : "false") + ",";
    json += "\"autoSleepTime\":" + String(powerManager.getAutoSleepTime()) + ",";
    json += "\"autoSleepDrift\":" + String(powerManager.getAutoSleepDrift(), 1);
    json += "}";
    
    request->send(200, "application/json", json);
  });

  // Emergency NVS reset endpoint (use with caution)
  server.on("/api/reset-nvs", HTTP_POST, [](AsyncWebServerRequest *request) {
    if (request->hasParam("confirm", true) && request->getParam("confirm", true)->value() == "yes") {
      Serial.println("Resetting NVS storage...");
      
      // Clear all preferences
      Preferences clearPrefs;
      clearPrefs.begin("wifi", false);
      clearPrefs.clear();
      clearPrefs.end();
      
      clearPrefs.begin("display", false);
      clearPrefs.clear();
      clearPrefs.end();
      
      clearPrefs.begin("scale", false);
      clearPrefs.clear();
      clearPrefs.end();
      clearPrefs.begin("brew", false);
      clearPrefs.clear();
      clearPrefs.end();
      
      request->send(200, "text/plain", "NVS storage reset. Device will restart in 3 seconds.");
      restartAt = millis() + 3000;
    } else {
      request->send(400, "text/plain", "Missing confirmation parameter. Use 'confirm=yes' to reset NVS.");
    }
  });

  // ── Auto-sleep API ────────────────────────────────────────────────────────

  server.on("/api/auto-sleep", HTTP_GET, [&powerManager](AsyncWebServerRequest *request) {
    String json = "{";
    json += "\"enabled\":"       + String(powerManager.getAutoSleepEnabled() ? "true" : "false") + ",";
    json += "\"timeToSleep\":"   + String(powerManager.getAutoSleepTime()) + ",";
    json += "\"driftIgnore\":"   + String(powerManager.getAutoSleepDrift(), 1);
    json += "}";
    request->send(200, "application/json", json);
  });

  server.on("/api/auto-sleep", HTTP_POST, [&powerManager](AsyncWebServerRequest *request) {
    bool updated = false;
    if (request->hasParam("enabled", true)) {
      powerManager.setAutoSleepEnabled(request->getParam("enabled", true)->value() == "true");
      updated = true;
    }
    if (request->hasParam("timeToSleep", true)) {
      int t = request->getParam("timeToSleep", true)->value().toInt();
      if (t >= 10) powerManager.setAutoSleepTime(t);
      updated = true;
    }
    if (request->hasParam("driftIgnore", true)) {
      float d = request->getParam("driftIgnore", true)->value().toFloat();
      if (d >= 0.0f) powerManager.setAutoSleepDrift(d);
      updated = true;
    }
    if (updated) {
      powerManager.saveAutoSleepSettings();
      request->send(200, "application/json", "{\"status\":\"success\"}");
    } else {
      request->send(400, "application/json", "{\"status\":\"error\",\"message\":\"No valid parameters provided\"}");
    }
  });

  // ── StopMyBru (SMB) API ──────────────────────────────────────────────────

  server.on("/api/smb/status", HTTP_GET, [&smb](AsyncWebServerRequest *request) {
    const uint8_t *mac = smb.getSmbMac();
    char macStr[18];
    snprintf(macStr, sizeof(macStr), "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    String json = "{";
    json += "\"paired\":" + String(smb.isPaired() ? "true" : "false") + ",";
    json += "\"pairingState\":" + String((int)smb.getPairingState()) + ",";
    json += "\"smbMac\":\"" + String(macStr) + "\",";
    json += "\"relayOn\":" + String(smb.getSmbRelayOn() ? "true" : "false") + ",";
    json += "\"setpoint\":" + String(smb.getSetpoint(), 1) + ",";
    json += "\"invert\":" + String(smb.isInverted() ? "true" : "false") + ",";
    json += "\"lastWeight\":" + String(smb.getSmbLastWeight(), 1) + ",";
    json += "\"lastSeenMs\":" + String(smb.getLastSeenMs()) + ",";
    json += "\"relayOffStatus\":" + String(smb.relayOffStatus()) + ",";
    json += "\"sendFailures\":" + String(smb.sendFailures());
    json += "}";
    request->send(200, "application/json", json);
  });

  server.on("/api/smb/pair/start", HTTP_POST, [&smb](AsyncWebServerRequest *request) {
    smb.requestPairing();
    request->send(200, "text/plain", "Pairing started");
  });

  server.on("/api/smb/pair/status", HTTP_GET, [&smb](AsyncWebServerRequest *request) {
    String state;
    switch (smb.getPairingState()) {
      case SmbPairingState::IDLE:              state = "idle";     break;
      case SmbPairingState::BROADCASTING:      state = "scanning"; break;
      case SmbPairingState::AWAITING_CONFIRM:  state = "found";    break;
      case SmbPairingState::PAIRED:            state = "paired";   break;
      default:                                 state = "unknown";  break;
    }
    const uint8_t *mac = smb.getSmbMac();
    char macStr[18];
    snprintf(macStr, sizeof(macStr), "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    String json = "{\"state\":\"" + state + "\",\"smbMac\":\"" + String(macStr) + "\"}";
    request->send(200, "application/json", json);
  });

  server.on("/api/smb/setpoint", HTTP_POST, [&smb](AsyncWebServerRequest *request) {
    if (request->hasParam("value", true)) {
      float val = request->getParam("value", true)->value().toFloat();
      smb.requestConfig(val, smb.isInverted());
      request->send(200, "text/plain", "Setpoint updated");
    } else {
      request->send(400, "text/plain", "Missing 'value' parameter");
    }
  });

  server.on("/api/smb/relay/on", HTTP_POST, [&brew](AsyncWebServerRequest *request) {
    if (brew.post(Command::RELAY_ON, Command::WEB)) request->send(200, "text/plain", "Relay on sent");
    else request->send(503, "text/plain", "Busy, try again");
  });

  server.on("/api/smb/relay/off", HTTP_POST, [&brew](AsyncWebServerRequest *request) {
    brew.post(Command::RELAY_OFF, Command::WEB);
    request->send(200, "text/plain", "Relay off sent");
  });

  server.on("/api/smb/invert", HTTP_POST, [&smb](AsyncWebServerRequest *request) {
    if (request->hasParam("invert", true)) {
      bool inv = request->getParam("invert", true)->value() == "true";
      smb.requestConfig(smb.getSetpoint(), inv);
      request->send(200, "text/plain", "Invert updated");
    } else {
      request->send(400, "text/plain", "Missing 'invert' parameter");
    }
  });

  server.on("/api/smb/unpair", HTTP_POST, [&smb](AsyncWebServerRequest *request) {
    smb.requestUnpair();
    request->send(200, "text/plain", "Unpaired");
  });

  // Serve static files for non-API paths
  server.serveStatic("/", LittleFS, "/").setDefaultFile("index.html").setCacheControl("no-cache");

  server.on("/api/brew", HTTP_GET, [&brew](AsyncWebServerRequest *request) {
    Brew::Status s = brew.status();
    char json[440];
    snprintf(json, sizeof json,
             "{\"dose\":%.1f,\"ratio\":%.2f,\"target\":%.1f,\"target_set\":%.1f,\"auto_start\":%s,\"lag\":%.2f,"
             "\"auto_tare\":%s,\"zero_track\":%s,\"dosing_cup\":%.1f,\"pump_start\":%s,\"pump_level\":%.3f,"
             "\"lead_count\":%u,\"lead_spread\":%.2f,\"machine\":%u,\"grind\":%.1f,\"recipe\":%u}",
             s.dose, s.ratioSet, s.target, s.targetSet, s.autoStart ? "true" : "false", s.lag,
             s.autoTare ? "true" : "false", s.zeroTrack ? "true" : "false", s.dosingCup,
             s.pumpStart ? "true" : "false", s.pumpLevel, s.leadCount, isnan(s.leadSpread) ? -1.0f : s.leadSpread,
             s.machine, s.grind10 / 10.0f, s.recipe);
    request->send(200, "application/json", json);
  });

  server.on("/api/brew", HTTP_POST, [&brew](AsyncWebServerRequest *request) {
    auto num = [request](const char* name, float& out) {
      if (!request->hasParam(name, true)) return false;
      out = request->getParam(name, true)->value().toFloat();
      return true;
    };
    auto flag = [request](const char* name, float& out) {
      if (!request->hasParam(name, true)) return false;
      out = request->getParam(name, true)->value() == "true";
      return true;
    };
    float v;
    bool ok = true;
    if (num("dose", v)) ok &= brew.set(Brew::K_DOSE, v);
    if (num("ratio", v)) ok &= brew.set(Brew::K_RATIO, v);
    if (num("target", v)) ok &= brew.set(Brew::K_TARGET, v);
    if (flag("auto_start", v)) ok &= brew.set(Brew::K_AUTO_START, v);
    if (request->hasParam("reset_lag", true)) ok &= brew.set(Brew::K_RESET_LEARNING, 1);
    if (flag("auto_tare", v)) ok &= brew.set(Brew::K_AUTO_TARE, v);
    if (flag("zero_track", v)) ok &= brew.set(Brew::K_ZERO_TRACK, v);
    if (request->hasParam("forget_dosing_cup", true)) ok &= brew.set(Brew::K_FORGET_DOSING_CUP, 1);
    if (flag("pump_start", v)) ok &= brew.set(Brew::K_PUMP_START, v);
    if (num("pump_level", v)) ok &= brew.set(Brew::K_PUMP_LEVEL, v / 1000);
    if (num("hold_auto_tare", v)) ok &= brew.set(Brew::K_HOLD_AUTO_TARE, v);
    if (num("machine", v)) ok &= brew.set(Brew::K_MACHINE, v);
    if (num("grind", v)) ok &= brew.set(Brew::K_GRIND, v);
    if (num("recipe", v)) ok &= brew.set(Brew::K_RECIPE, v);
    if (ok) request->send(200, "text/plain", "OK");
    else request->send(503, "text/plain", "Busy, some settings were not kept");
  });

  server.on("/api/time", HTTP_POST, [&shots](AsyncWebServerRequest *request) {
    if (!request->hasParam("unix", true)) {
      request->send(400, "text/plain", "Missing 'unix' parameter");
      return;
    }
    shots.setClock(strtoul(request->getParam("unix", true)->value().c_str(), nullptr, 10));
    request->send(200, "text/plain", "OK");
  });

  server.on("/api/shots", HTTP_GET, [&shots](AsyncWebServerRequest *request) {
    request->send(200, "application/json", shots.listJson());
  });

  server.on("/api/shots.csv", HTTP_GET, [&shots](AsyncWebServerRequest *request) {
    AsyncWebServerResponse *response = request->beginResponse(200, "text/csv", shots.summaryCsv());
    response->addHeader("Content-Disposition", "attachment; filename=shots.csv");
    request->send(response);
  });

  server.on("/api/companion", HTTP_GET, [](AsyncWebServerRequest *request) {
    if (LittleFS.exists(COMPANION)) request->send(LittleFS, COMPANION, "application/json");
    else request->send(200, "application/json", "{}");
  });

  server.on("/api/companion", HTTP_POST, [](AsyncWebServerRequest *request) {
    if (!request->hasParam("data", true)) {
      request->send(400, "text/plain", "Missing 'data'");
      return;
    }
    const String& data = request->getParam("data", true)->value();
    if (data.length() > COMPANION_MAX || !data.startsWith("{") || !data.endsWith("}")) {
      request->send(400, "text/plain", "Not a record the scale can keep");
      return;
    }
    if (LittleFS.totalBytes() - LittleFS.usedBytes() < data.length() + 16 * 1024) {
      request->send(507, "text/plain", "Not enough room on the scale");
      return;
    }
    if (companionWaiting.load()) {
      request->send(409, "text/plain", "Busy, try again");
      return;
    }
    companionNext = data;
    companionWaiting.store(true);
    request->send(200, "text/plain", "Saved");
  });

  // Before /api/trace, which would otherwise take this path as well.
  server.on("/api/trace/file", HTTP_GET, [&trace](AsyncWebServerRequest *request) {
    if (trace.busy() || !LittleFS.exists(Trace::PATH)) {
      request->send(404, "text/plain", "No recording");
      return;
    }
    request->send(LittleFS, Trace::PATH, "application/octet-stream", true);
  });

  server.on("/api/trace", HTTP_GET, [&trace](AsyncWebServerRequest *request) {
    request->send(200, "application/json", trace.statusJson());
  });

  server.on("/api/trace", HTTP_POST, [&trace](AsyncWebServerRequest *request) {
    uint16_t secs = request->hasParam("seconds", true) ? request->getParam("seconds", true)->value().toInt() : 60;
    bool now = request->hasParam("now", true) && request->getParam("now", true)->value() == "1";
    if (!trace.request(secs, now)) {
      request->send(409, "text/plain", "Already recording");
      return;
    }
    request->send(200, "text/plain", now ? "Recording" : "The next shot will be recorded");
  });

  server.on("/api/trace", HTTP_DELETE, [&trace](AsyncWebServerRequest *request) {
    trace.requestStop();
    request->send(200, "text/plain", "Stopped");
  });

  // Before /api/shot, which would otherwise take this path as well.
  server.on("/api/shot/info", HTTP_GET, [&shots](AsyncWebServerRequest *request) {
    uint32_t id = request->hasParam("id") ? request->getParam("id")->value().toInt() : 0;
    String json;
    if (!id || !shots.detailsJson(id, json)) {
      request->send(404, "text/plain", "No details for this shot");
      return;
    }
    request->send(200, "application/json", json);
  });

  server.on("/api/shot", HTTP_GET, [&shots](AsyncWebServerRequest *request) {
    uint32_t id = request->hasParam("id") ? request->getParam("id")->value().toInt() : 0;
    String csv;
    if (!id || !shots.shotCsv(id, csv)) {
      request->send(404, "text/plain", "No such shot");
      return;
    }
    AsyncWebServerResponse *response = request->beginResponse(200, "text/csv", csv);
    response->addHeader("Content-Disposition", "attachment; filename=shot-" + String(id) + ".csv");
    request->send(response);
  });

  // New firmware, or with ?fs=1 a new filesystem image, uploaded from the settings page.
  server.on("/api/update", HTTP_POST,
    [](AsyncWebServerRequest *request) {
      if (job.owner != request) {
        request->send(job.owner ? 409 : 400, "text/plain", job.owner ? "Another update is running" : "No file");
        return;
      }
      bool ok = job.error.isEmpty() && Update.isFinished();
      request->send(ok ? 200 : 400, "text/plain", ok ? "Updated, restarting" : job.error.isEmpty() ? "Upload incomplete" : job.error);
      if (!ok) {
        endJob();
        return;
      }
      job = UpdateJob();   // shots stay refused until the restart
      restartAt = millis() + 1000;
    },
    [](AsyncWebServerRequest *request, const String&, size_t index, uint8_t *data, size_t len, bool final) {
      uint32_t now = millis();
      if (!index) {
        if (job.owner && job.owner != request && now - job.lastData < STALLED_MS) return;
        if (job.owner) endJob();
        job.owner = request;
        job.fs = request->hasParam("fs");
        job.lastData = now;
        if (const char* why = refuseUpdate(job.fs, data, len)) {
          job.error = why;
          return;
        }
        liveBrew->setUpdating(true);
        if (job.fs) {
          LittleFS.end();
          job.unmounted = true;
        }
        if (!Update.begin(UPDATE_SIZE_UNKNOWN, job.fs ? U_SPIFFS : U_FLASH)) {
          job.error = Update.errorString();
          return;
        }
        job.begun = true;
      }
      if (job.owner != request || !job.error.isEmpty()) return;
      job.lastData = now;
      if (Update.write(data, len) != len) {
        job.error = Update.errorString();
        return;
      }
      if (final && !Update.end(true)) job.error = Update.errorString();
    });

  server.on("/api/asset", HTTP_POST,
    [](AsyncWebServerRequest *request) {
      if (asset.owner != request) {
        request->send(asset.owner ? 409 : 400, "text/plain", asset.owner ? "Another upload is running" : "No file");
        return;
      }
      if (asset.file) asset.file.close();
      String to = "/" + asset.name, tmp = to + ".new";
      if (asset.error.isEmpty() && !LittleFS.rename(tmp, to)) {
        LittleFS.remove(to);
        if (!LittleFS.rename(tmp, to)) asset.error = "Could not save " + asset.name;
      }
      bool ok = asset.error.isEmpty();
      request->send(ok ? 200 : 400, "text/plain", ok ? "Saved " + asset.name : asset.error);
      if (ok) asset = AssetJob();
      else endAsset();
    },
    [](AsyncWebServerRequest *request, const String&, size_t index, uint8_t *data, size_t len, bool) {
      uint32_t now = millis();
      if (!index) {
        if (asset.owner && asset.owner != request && now - asset.lastData < STALLED_MS) return;
        if (asset.owner) endAsset();
        asset.owner = request;
        asset.lastData = now;
        String name = request->hasParam("name") ? request->getParam("name")->value() : String();
        if (!webFileName(name)) asset.error = "Not a web page file";
        else if (liveBrew->status().state == Brew::RUNNING) asset.error = "Not during a shot";
        else if (LittleFS.totalBytes() - LittleFS.usedBytes() < request->contentLength() + 16384) asset.error = "Not enough room";
        else {
          asset.name = name;
          asset.file = LittleFS.open("/" + name + ".new", FILE_WRITE);
          if (!asset.file) asset.error = "Could not save " + name;
        }
      }
      if (asset.owner != request || !asset.error.isEmpty()) return;
      asset.lastData = now;
      if (asset.file.write(data, len) != len) asset.error = "Not enough room";
    });

  server.on("/api/shot/note", HTTP_POST, [&shots](AsyncWebServerRequest *request) {
    if (!request->hasParam("id", true) || !request->hasParam("note", true)) {
      request->send(400, "text/plain", "Missing 'id' or 'note'");
      return;
    }
    uint32_t id = request->getParam("id", true)->value().toInt();
    if (!shots.requestNote(id, request->getParam("note", true)->value())) {
      request->send(409, "text/plain", "No such shot, or busy");
      return;
    }
    request->send(200, "text/plain", "OK");
  });

  server.on("/api/shot", HTTP_DELETE, [&shots](AsyncWebServerRequest *request) {
    if (request->hasParam("all")) shots.requestClear();
    else if (request->hasParam("id")) shots.requestRemove(request->getParam("id")->value().toInt());
    else {
      request->send(400, "text/plain", "Missing 'id' parameter");
      return;
    }
    request->send(200, "text/plain", "OK");
  });

  // 404 Not Found handler for unmatched routes
  server.onNotFound([](AsyncWebServerRequest *request) {
    String path = request->url();
    // If the request is for an API endpoint that doesn't exist, return 404
    if (path.startsWith("/api/")) {
      request->send(404, "text/plain", "API endpoint not found");
      return;
    }
    // For all other unmatched paths, serve index.html (SPA fallback)
    request->send(LittleFS, "/index.html", "text/html");
  });

  // Pages that moved into settings.html.
  static const char* const moved[][2] = {{"/calibration.html", "/settings.html#scale"},
                                         {"/smb.html", "/settings.html#smb"},
                                         {"/updates.html", "/settings.html#device"}};
  for (auto& m : moved) {
    const char* to = m[1];
    server.on(m[0], HTTP_GET, [to](AsyncWebServerRequest *request) { request->redirect(to); });
  }

  // Only start the web server if WiFi is enabled
  if (isWiFiEnabled()) {
    server.begin();
    Serial.println("Web server started - accessible via WiFi");
  } else {
    Serial.println("Web server NOT started - WiFi is disabled for battery saving");
  }
}

void startWebServer() {
  if (isWiFiEnabled()) {
    server.begin();
    Serial.println("Web server started");
  }
}

void stopWebServer() {
  server.end();
  Serial.println("Web server stopped");
}
