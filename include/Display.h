#ifndef DISPLAY_H
#define DISPLAY_H

#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>

class Scale; // Forward declaration
class FlowRate; // Forward declaration
class BluetoothScale; // Forward declaration
class PowerManager; // Forward declaration
class BatteryMonitor; // Forward declaration

class Display {
public:
    Display(uint8_t sdaPin, uint8_t sclPin, Scale* scale, FlowRate* flowRate);
    bool begin();
    bool isConnected() const { return displayConnected; } // Check if display is available
    void update();
    void showWeight(float weight);
    void showMessage(const String& message, int duration = 2000);
    void showBatteryLowMessage(float voltage, int duration = 3000);
    void showSleepCountdown(int seconds); // Show sleep countdown in large format
    void showSleepMessage(); // Show initial sleep message with big/small text format
    void showGoingToSleepMessage(); // Show "Touch To / Wake Up" message like WeighMyBru Ready
    void showSleepCancelledMessage(); // Show "Sleep / Cancelled" message like WeighMyBru Ready
    void showTaringMessage(); // Show "Taring..." message like WeighMyBru Ready
    void showTaredMessage(); // Show "Tared!" message like WeighMyBru Ready
    void showWiFiStatusMessage(bool isEnabled); // Show WiFi status message like WeighMyBru Ready
    void clearMessageState(); // Clear message state to return to weight display
    void showIPAddresses(); // Show startup ready message
    void showStatusPage(); // Show status page with battery, BLE, WiFi, and scale status
    void toggleStatusPage(); // Toggle between main display and status page
    void clear();
    void setPowerSave(bool on);
    void setBrightness(uint8_t brightness);
    
    // Bluetooth connection status
    void setBluetoothScale(BluetoothScale* bluetooth);
    
    // Power manager reference for timer state synchronization
    void setPowerManager(PowerManager* powerManager);
    
    // Battery monitor reference for battery status display
    void setBatteryMonitor(BatteryMonitor* battery);
    
    // WiFi manager reference for network status display  
    void setWiFiManager(class WiFiManager* wifi);
    
    void setBrew(class Brew* b) { brew = b; }
    void setDecimals(int d) { decimals = constrain(d, 0, 2); }
    float shownWeight() const { return shownSteps * stepFor(shownPlaces); }
    int shownDecimals() const { return shownPlaces; }
    const uint8_t* buffer() const { return display->getBuffer(); }
    
private:
    uint8_t sdaPin;
    uint8_t sclPin;
    Scale* scalePtr;
    FlowRate* flowRatePtr;
    BluetoothScale* bluetoothPtr;
    PowerManager* powerManagerPtr;
    BatteryMonitor* batteryPtr;
    class WiFiManager* wifiManagerPtr;
    Adafruit_SSD1306* display;
    bool displayConnected; // Track if display is actually connected
    
    static const uint8_t SCREEN_WIDTH = 128;
    static const uint8_t SCREEN_HEIGHT = 32;
    static const uint8_t OLED_RESET = -1; // Reset pin not used
    static const uint8_t SCREEN_ADDRESS = 0x3C; // Common I2C address for SSD1306
    
    unsigned long messageStartTime;
    int messageDuration; // Store the duration for each message
    bool showingMessage;
    String currentMessage;
    
    class Brew* brew = nullptr;
    float getTimerSeconds() const;
    uint8_t lastFrame[128 * 32 / 8];
    bool lastFrameValid = false;
    bool inverted = false;
    uint8_t decimals = 1, shownPlaces = 1;
    int32_t shownSteps = 0;
    float fine = 0;
    uint32_t fineMs = 0;
    static float stepFor(int places) { return places == 2 ? 0.01f : places == 1 ? 0.1f : 1.0f; }
    uint32_t doseShown = 0;
    static const uint32_t DIM_AFTER_MS = 30000;
    uint32_t changedMs = 0;
    uint8_t brightness = 0x8F;
    bool dimmed = false;
    void push();
    void showDoseMessage(float grams);
    void showSummary();
    
    // Status page system
    bool showingStatusPage;
    unsigned long statusPageStartTime;
    static const unsigned long STATUS_PAGE_TIMEOUT = 10000; // 10 seconds timeout
    
    void drawWeight(float weight);
    void showWeightWithFlowAndTimer(float weight); // Main display showing weight, flow rate, and timer
    void setupDisplay();
    void drawBluetoothStatus(); // Draw Bluetooth connection status icon
    void drawBatteryStatus(); // Draw battery status with 3-segment indicator
};

#endif
