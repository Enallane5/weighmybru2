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
        REQ_CALIBRATE = 64,
    };
    enum State : uint8_t { IDLE, RUNNING, DONE };

    Brew(Scale& scale, FlowRate& flow, SmbComms& smb);
    void begin();
    void request(uint8_t r) { pending.fetch_or(r); }
    void button(uint32_t pressedMs) {
        buttonMs = pressedMs;
        pending.fetch_or(REQ_BUTTON);
    }
    void requestCalibration(float knownGrams) {
        calGrams = knownGrams;
        pending.fetch_or(REQ_CALIBRATE);
    }
    void holdAutoTare(uint32_t ms);  // while the calibration page is open
    void loop();
    void onReading(float weight, float flow, uint32_t ms);
    void beforeSleep();

    State state() const { return st; }
    bool running() const { return st == RUNNING; }
    uint32_t elapsedMs() const;
    float seconds() const { return elapsedMs() / 1000.0f; }
    float averageFlow() const;
    float firstDropSeconds() const;     // NAN unless a start with the pump has seen its first drops
    bool manualStart() const { return manual; }
    bool justFinished();                // true once per shot, when it is final

    float dose() const { return doseG; }
    uint32_t doseSetAt() const { return doseMs; }
    float target() const { return doseG > 0 ? doseG * ratioSet : targetSet; }
    float yield() const { return st == DONE ? finalG : (st == RUNNING ? lastWeight : 0); }
    float ratio() const { return doseG > 0 && st != IDLE ? yield() / doseG : NAN; }
    bool cue() const { return cueOn; }
    float lagSeconds() const { return lag; }

    float ratioSetting() const { return ratioSet; }
    float targetSetting() const { return targetSet; }
    bool autoStart() const { return autoOn; }
    bool autoTare() const { return autoTareOn; }
    bool zeroTracking() const { return zeroTrackOn; }
    bool pumpStart() const { return vibOn; }
    float pumpLevel() const { return vibLevel; }
    float dosingCup() const { return dosingCupG; }
    void setDose(float g);
    void setRatio(float r);
    void setTarget(float g);
    void setAutoStart(bool on);
    void setAutoTare(bool on);
    void setZeroTracking(bool on);
    void setPumpStart(bool on);
    void setPumpLevel(float g);
    void forgetDosingCup();
    void resetLearning();

private:
    Scale& scale;
    FlowRate& flow;
    SmbComms& smb;
    std::atomic<uint8_t> pending{0};
    volatile uint32_t buttonMs = 0;
    State st = IDLE;
    bool manual = false;

    uint32_t startMs = 0, endMs = 0, dropMs = 0;
    uint32_t lastMs = 0, quietSince = 0, tareMs = 0, stepMs = 0;
    float lastWeight = 0;

    // Resting weight, when the weight rose past the start and end of the onset fit, and the fit sums.
    float base = 0;
    bool baseSet = false;
    uint32_t cross1 = 0, cross2 = 0;
    int fn = 0;
    double fx = 0, fy = 0, fxy = 0, fxx = 0;
    float peakFlow = 0;

    float doseG = 0, ratioSet = 2.0f, targetSet = 36.0f;
    uint32_t doseMs = 0;
    float minSinceTare = 0;
    bool containerTared = false;
    bool autoOn = true;
    // Start on the pump's vibration through the counter: off unless asked for, level in g rms.
    bool vibOn = false, vibStarted = false;
    float vibLevel = 0.03f;
    uint32_t vibSince = 0;

    // What sits on the platform, counting what tares took off; empty means nothing is on it.
    float taredG = 0;
    bool empty = true;
    bool autoTareOn = true, zeroTrackOn = true;
    float dosingCupG = 0;     // learned from the first dose weighed the usual way
    bool dosing = false;      // that cup is on: the beans going in become the dose
    float settleW = 0;
    uint32_t settleMs = 0;
    float autoTaredG = 0;     // the last tare was automatic and took this much off
    uint32_t holdAutoTareUntil = 0, emptyMs = 0;
    volatile float calGrams = 0;

    bool cueOn = false;
    uint32_t cueMs = 0;
    float cueWeight = 0, cueFlow = 0, lag = 1.2f;
    bool stoppedAfterCue = false;

    float finalG = 0;
    bool finalized = false, finishedFlag = false;

    void start(bool pump, uint32_t at, bool byHand);
    void stop(uint32_t at);
    void reset();
    void tare();
    void trackOnset(float w, float q, uint32_t ms);
    void watchPlatform(float& w, float q, uint32_t ms);
    void calibrate(float knownGrams);
    uint32_t onset() const;
    void finalize();
    void save();
};
