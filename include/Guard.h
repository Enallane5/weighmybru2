#pragma once
// A short lock for copying small structs between the main loop and the web, Bluetooth and radio tasks.
// Never hold it across flash, network or anything else that can wait.
#ifdef SIM
#include <mutex>
class Guard {
public:
    void lock() { m.lock(); }
    void unlock() { m.unlock(); }
private:
    std::mutex m;
};
#else
#include <freertos/FreeRTOS.h>
class Guard {
public:
    void lock() { portENTER_CRITICAL(&mux); }
    void unlock() { portEXIT_CRITICAL(&mux); }
private:
    portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
};
#endif

class Hold {
public:
    explicit Hold(Guard& g) : g(g) { g.lock(); }
    ~Hold() { g.unlock(); }
    Hold(const Hold&) = delete;
    Hold& operator=(const Hold&) = delete;
private:
    Guard& g;
};
