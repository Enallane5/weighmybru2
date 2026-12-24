#pragma once
#include "Arduino.h"

bool sim_hx711_ready();
long sim_hx711_take();

class HX711 {
public:
    void begin(uint8_t, uint8_t, bool = false) {}
    bool is_ready() { return sim_hx711_ready(); }
    void wait_ready(uint32_t ms = 0) { while (!is_ready()) delay(1); }
    long read() { wait_ready(); return sim_hx711_take(); }
    float read_average(uint8_t n = 10) { double s = 0; for (uint8_t i = 0; i < n; i++) s += read(); return (float)(s / n); }
    float get_value(uint8_t n = 1) { return read_average(n) - _offset; }
    float get_units(uint8_t n = 1) { return get_value(n) / _scale; }
    void tare(uint8_t n = 10) { _offset = (long)read_average(n); }
    void set_scale(float s = 1.0f) { _scale = s; }
    float get_scale() { return _scale; }
    void set_offset(long o) { _offset = o; }
    long get_offset() { return _offset; }
    void power_down() {}
    void power_up() {}
private:
    long _offset = 0; float _scale = 1.0f;
};
