#pragma once
#include "Arduino.h"
void sim_i2c(uint8_t addr, const uint8_t* data, size_t n);
class TwoWire {
public:
    bool begin(int = -1, int = -1, uint32_t = 0) { return true; }
    void setClock(uint32_t) {}
    void beginTransmission(uint8_t a) { addr = a; n = 0; }
    uint8_t endTransmission(bool = true) { sim_i2c(addr, buf, n); return 0; }
    size_t write(uint8_t b) { if (n < sizeof buf) buf[n++] = b; return 1; }
private:
    uint8_t addr = 0, buf[128];
    size_t n = 0;
};
extern TwoWire Wire;
