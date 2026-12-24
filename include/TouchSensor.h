#ifndef TOUCHSENSOR_H
#define TOUCHSENSOR_H

#include <Arduino.h>

class Brew;
class Display;

// Tare pad: tap to tare, hold 0.5 s for the status page, hold 5 s to toggle WiFi.
class TouchSensor {
public:
    TouchSensor(uint8_t touchPin, Brew* brew);
    void begin();
    void update();
    bool isTouched();
    void setDisplay(Display* display) { displayPtr = display; }

private:
    uint8_t touchPin;
    Brew* brewPtr;
    Display* displayPtr = nullptr;
    bool lastTouchState = false;
    unsigned long lastTouchTime = 0;
    unsigned long touchStartTime = 0;
    bool longPressDetected = false;
    bool tarePending = false;
    unsigned long tareAt = 0;

    static const unsigned long DEBOUNCE = 200;
    // The pad is often mounted on the platform, so wait for the finger to leave before taring.
    static const unsigned long TARE_DELAY = 1500;
    static const unsigned long WIFI_TOGGLE_DURATION = 5000;

    void handleWiFiToggle();
};

#endif
