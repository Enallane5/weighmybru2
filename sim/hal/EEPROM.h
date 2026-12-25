#pragma once
#include "Arduino.h"
class EEPROMClass {
    uint8_t mem[4096] = {};
public:
    bool begin(size_t) { return true; }
    uint8_t read(int a) { return mem[a & 4095]; }
    void write(int a, uint8_t v) { mem[a & 4095] = v; }
    bool commit() { return true; }
    void end() {}
};
extern EEPROMClass EEPROM;
