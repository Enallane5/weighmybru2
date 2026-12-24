#pragma once
#include <Arduino.h>
#include <atomic>

class Scale;
class FlowRate;
class SmbComms;

// Owns the shot: timer, tare requests and everything that happens during a brew.
// Other tasks (web, Bluetooth) only post requests; the main loop acts on them.
class Brew {
public:
    enum Request : uint8_t {
        REQ_TARE = 1,
        REQ_START = 2,        // timer only (Bluetooth apps)
        REQ_START_PUMP = 4,   // deliberate press: timer and StopMyBru relay
        REQ_STOP = 8,
        REQ_RESET = 16,
        REQ_BUTTON = 32,      // timer pad: start, stop, reset in turn
    };
    enum State : uint8_t { IDLE, RUNNING, ENDING, DONE };

    Brew(Scale& scale, FlowRate& flow, SmbComms& smb);
    void begin();
    void request(uint8_t r) { pending.fetch_or(r); }
    void loop();
    void onReading(float weight, float flow, uint32_t ms);
    void beforeSleep();

    State state() const { return st; }
    bool running() const { return st == RUNNING; }
    uint32_t elapsedMs() const;
    float seconds() const { return elapsedMs() / 1000.0f; }
    float averageFlow() const;

private:
    Scale& scale;
    FlowRate& flow;
    SmbComms& smb;
    std::atomic<uint8_t> pending{0};
    State st = IDLE;
    uint32_t startMs = 0, endMs = 0;
    uint32_t flowMs = 0, lastMs = 0;
    float flowWeight = 0, lastWeight = 0;

    void start(bool pump, uint32_t at);
    void stop(uint32_t at);
    void reset();
    void tare();
};
