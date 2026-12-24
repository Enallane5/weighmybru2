#pragma once
#include <Arduino.h>
class Scale;
class Display;
class Brew;

// Bluetooth is not simulated; the tests drive Bluetooth commands through the adapter.
class BluetoothScale {
public:
    void begin() {}
    void begin(Scale*) {}
    void setScale(Scale*) {}
    void setDisplay(Display*) {}
    void setBrew(Brew*) {}
    void update() {}
    void end() {}
    bool isConnected() { return false; }
    void sendWeight(float) {}
    int getBluetoothSignalStrength() { return 0; }
    String getBluetoothConnectionInfo() { return "{}"; }
};
