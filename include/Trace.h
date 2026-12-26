#ifndef TRACE_H
#define TRACE_H

#include <Arduino.h>
#include <FS.h>
#include <memory>
#include "Brew.h"

// The raw readings of one shot and what the firmware made of them, to be replayed through the
// firmware later (sim/replay.py). Off until armed from the settings page; one file, replaced each time.
class Trace {
public:
    struct Header {
        uint32_t magic;
        uint16_t version, headerBytes;
        uint32_t time;              // unix seconds at the start, 0 if the clock was never set
        uint32_t samples;
        uint32_t gaps;              // late readings the scale counted while recording
        uint32_t lost;              // readings dropped because the flash fell behind
        float sps, calFactor;
        int32_t offset;             // raw counts at zero when it started
        float brewingThreshold;
        uint16_t stabilityMs;
        uint8_t medianSamples, averageSamples;
        float dose, target;
        int16_t grind10;
        uint16_t recipe;
        uint8_t machine, nEvents;
        uint16_t shotFlags;
        int32_t shotStartMs;        // when the shot's timer started, after the first sample
        char firmware[16];
    };
    struct Sample {
        uint32_t ms;                // after the first sample
        int32_t raw;
        int16_t w100, q100;         // weight and flow as the firmware had them
        uint16_t jitter1000;        // g rms
        uint8_t phase, flags;       // 1: a shot was recording
    };
    // How the scale was set up, taken when the recording starts.
    struct Setup {
        float sps, calFactor, brewingThreshold;
        long offset;
        uint16_t stabilityMs;
        uint8_t medianSamples, averageSamples;
        uint32_t gaps, unixNow;
    };
    static const char* PATH;
    static const uint16_t MAX_SECONDS = 180;

    // From the web task: record the next shot, or from now with now set, for up to the given seconds.
    // The main loop takes the request up; statusJson says how it went.
    bool request(uint16_t seconds, bool now);
    void requestStop() { stopWanted = true; }
    void add(uint32_t ms, long raw, float w, float q, float jitter, uint8_t phase, bool shot);
    void loop(const Brew& brew, const Setup& setup);
    bool busy() const { return state != OFF || wanted; }
    String statusJson() const;

private:
    enum State : uint8_t { OFF, ARMED, RECORDING };
    static const int RING = 160;     // about two seconds before the shot at 80 readings a second
    static const int CHUNK = 32;
    State state = OFF;
    bool fromNow = false, sawShot = false;
    uint16_t seconds = 0;
    std::unique_ptr<Sample[]> ring;
    int head = 0, count = 0;
    uint32_t firstMs = 0, written = 0, lost = 0, endedMs = 0, gaps0 = 0;
    int32_t shotStartMs = -1;
    File file;
    Header h{};
    Brew::Event ev[Brew::MAX_EVENTS];
    uint8_t nEv = 0;
    uint16_t shotFlags = 0;
    const char* error = "";
    volatile bool wanted = false, wantNow = false, stopWanted = false;
    volatile uint16_t wantSeconds = 0;
    void arm(const Brew& brew);
    void cancel();
    void start(const Brew& brew, const Setup& setup);
    bool flush(int n);
    void close(uint32_t gaps);
};

#endif
