// Forced into every source file in src/: the serial debug messages are left out
// of the build unless WMB_DEBUG is defined (add -DWMB_DEBUG to build_src_flags).
#pragma once
#ifndef WMB_DEBUG
#include <Arduino.h>
struct QuietLog {
    void begin(unsigned long) {}
    void flush() {}
    template <class... T> void print(T&&...) {}
    template <class... T> void println(T&&...) {}
    template <class... T> void printf(const char*, T&&...) {}
};
static QuietLog quietLog;
#define Serial quietLog
#endif
