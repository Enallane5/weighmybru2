#pragma once
#include <Arduino.h>
#include "world.h"
class Scale;
class Display;
class Brew;

// Bluetooth is not simulated; the simulator drives Bluetooth commands through the adapter.
class BluetoothScale {
public:
    void begin() { W.radioStarted = true; }
    void begin(Scale*) {}
    void setScale(Scale*) {}
    void setDisplay(Display*) {}
    void setBrew(Brew*) {}
    void update() {}
    void end() {}
    bool isConnected() { return W.bleConnected; }
    void sendWeight(float) {}
    int getBluetoothSignalStrength() { return 0; }
    String getBluetoothConnectionInfo() { return "{}"; }
};
