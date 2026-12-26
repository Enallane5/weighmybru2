#include "TouchSensor.h"
#include "Brew.h"
#include "Display.h"
#include "WiFiManager.h"

TouchSensor::TouchSensor(uint8_t touchPin, Brew* brew) : touchPin(touchPin), brewPtr(brew) {}

void TouchSensor::begin() {
    pinMode(touchPin, INPUT_PULLDOWN);
}

bool TouchSensor::isTouched() {
    return digitalRead(touchPin) == HIGH;
}

void TouchSensor::update() {
    bool touched = isTouched();
    unsigned long now = millis();

    if (touched != lastTouchState && now - lastTouchTime > DEBOUNCE) {
        if (touched) {
            touchStartTime = now;
            longPressDetected = false;
        } else if (!longPressDetected) {
            unsigned long held = now - touchStartTime;
            if (held >= 500) {
                if (displayPtr) displayPtr->toggleStatusPage();
            } else {
                if (displayPtr) displayPtr->showTaringMessage();
                tarePending = true;
                tareAt = now + TARE_DELAY;
            }
        }
        lastTouchState = touched;
        lastTouchTime = now;
    }

    if (touched && !longPressDetected && now - touchStartTime >= WIFI_TOGGLE_DURATION) {
        longPressDetected = true;
        handleWiFiToggle();
    }

    if (tarePending && (long)(now - tareAt) >= 0) {
        tarePending = false;
        brewPtr->post(Command::TARE, Command::PAD);
        if (displayPtr) displayPtr->showTaredMessage();
    }
}

void TouchSensor::handleWiFiToggle() {
    bool on = !isWiFiEnabled();
    brewPtr->post(on ? Command::WIFI_UP : Command::WIFI_DOWN, Command::PAD);
    if (displayPtr) displayPtr->showWiFiStatusMessage(on);
}
