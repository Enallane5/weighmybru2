#ifndef POWERMANAGER_H
#define POWERMANAGER_H

#include <Arduino.h>
#include <esp_sleep.h>
#include <Preferences.h>
#include <math.h>

class Display;
class Brew;

class PowerManager {
public:
    PowerManager(uint8_t sleepTouchPin, Display* display = nullptr);
    void begin();
    void update();
    void enterDeepSleep();
    void sleepNow();
    void setSleepTouchThreshold(uint16_t threshold);
    bool isSleepTouchPressed();
    void setDisplay(Display* display);
    
    void setBrew(Brew* b) { brew = b; }
    // Keeps a newly installed firmware; until then a reset boots the previous one again.
    void firmwareGood();
    void handleTimerControl();

    // Auto-sleep feature
    void notifyWeight(float weight);
    void loadAutoSleepSettings();
    void saveAutoSleepSettings();
    void setAutoSleepEnabled(bool enabled) { _autoSleepEnabled = enabled; }
    void setAutoSleepTime(int seconds)     { _autoSleepTime    = seconds; }
    void setAutoSleepDrift(float grams)    { _autoSleepDrift   = grams;   }
    bool getAutoSleepEnabled() const       { return _autoSleepEnabled; }
    int  getAutoSleepTime()    const       { return _autoSleepTime;    }
    float getAutoSleepDrift()  const       { return _autoSleepDrift;   }
    
private:
    uint8_t sleepTouchPin;
    Display* displayPtr;
    uint16_t sleepTouchThreshold;
    bool lastSleepTouchState;
    unsigned long lastSleepTouchTime;
    unsigned long touchStartTime;
    unsigned long debounceDelay;
    unsigned long sleepCountdownStart;
    bool sleepCountdownActive;
    bool longPressDetected;
    bool cancelledRecently;
    unsigned long cancelTime;
    
    Brew* brew = nullptr;
    unsigned long lastTimerControlTime;
    unsigned long bootMs = 0;
    bool firmwareKept = false;
    
    void handleSleepTouch();
    void showSleepCountdown(int seconds);

    // Auto-sleep state
    bool          _autoSleepEnabled;
    int           _autoSleepTime;        // seconds before sleeping
    float         _autoSleepDrift;       // grams of drift to ignore
    float         _autoSleepBaseline;    // weight at start of idle window
    unsigned long _autoSleepWindowStart; // millis() when idle window began
    bool          _autoSleepHasBaseline; // true once first weight received
};

#endif
