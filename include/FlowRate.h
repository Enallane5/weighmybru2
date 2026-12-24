#pragma once
#include <Arduino.h>

// Flow in g/s: least-squares slope of the weight over the last second of readings.
class FlowRate {
public:
    void update(float weight, uint32_t ms);
    void update(float weight) { update(weight, millis()); }
    float getFlowRate() const { return flowRate; }
    void shift(float grams);   // tare happened: move the history so the slope carries on
    void clear();

private:
    static const int N = 96;
    float w[N];
    uint32_t t[N];
    int head = 0, count = 0;
    float flowRate = 0;
    float peak = 0;
    uint32_t settleUntil = 0;
};
