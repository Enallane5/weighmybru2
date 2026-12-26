#pragma once
#include <Arduino.h>
#include "Command.h"
#include "StopLearner.h"

class Scale;
class FlowRate;
class SmbComms;

// Owns the shot: timer, tare, calibration and everything that happens during a brew.
// Other tasks post commands and read status(); only the main loop changes anything here.
class Brew {
public:
    enum State : uint8_t { IDLE, RUNNING, DONE };  // what the web page and apps have always been told
    enum Phase : uint8_t { READY, WAITING, EXTRACTING, SETTLING, COMPLETE, ABORTED };

    enum Flag : uint16_t {
        F_MANUAL = 1,          // started by hand: the start is taken as the pump start
        F_CUE = 2,             // the stop cue was shown
        F_TARE_DURING = 4,     // tared after the drops began, so the yield is unsure
        F_CUP_REMOVED = 8,
        F_DISTURBED = 16,      // a knock or a hand on the platform
        F_OVERLOAD = 32,
        F_SENSOR_GAP = 64,     // readings missing for a while
        F_UNSTABLE_YIELD = 128,
        F_ABORTED = 256,
        F_MAX_TIME = 512,
        F_TRUNCATED = 1024,    // longer than the history keeps
        F_PUMP_START = 2048,   // started from pump vibration
        F_SLOW_TAIL = 4096,    // ended on a slow drip rather than on no flow
        F_LEARNED = 8192,      // used to learn the stop cue
        F_UPDATE = 16384,      // cut short by a firmware update
    };
    static const uint16_t SPOILED = F_TARE_DURING | F_CUP_REMOVED | F_DISTURBED | F_OVERLOAD | F_SENSOR_GAP |
                                    F_UNSTABLE_YIELD | F_ABORTED | F_MAX_TIME | F_UPDATE;

    enum Source : uint8_t { SRC_NONE, SRC_TIMER, SRC_MARK, SRC_INFERRED, SRC_MACHINE };

    enum EventType : uint8_t {
        EV_TIMER_START = 1, EV_PUMP_ON, EV_FIRST_DROP, EV_FIRST_GRAM, EV_CUE, EV_PUMP_OFF, EV_TIMER_STOP,
        EV_FLOW_END, EV_SETTLED, EV_CUP_REMOVED, EV_CUP_BACK, EV_TARE, EV_DISTURBANCE, EV_OVERLOAD,
        EV_ABORT, EV_SENSOR_GAP, EV_MAX_TIME,
    };
    struct Event {
        uint8_t type, source, quality;  // quality 0-100
        uint8_t pad;
        int32_t ms;                     // after the timer start
        float value;                    // weight, gap length or uncertainty, by type
    };
    static const int MAX_EVENTS = 24;

    // What a shot was made with, frozen when it starts.
    struct Context {
        float dose, target, ratio, lead;
        int16_t grind10;     // grinder setting x10, -1 unknown
        uint16_t recipe;     // the browser's recipe id, 0 none
        uint8_t machine;     // 0-3, which learned stop cue was used
        uint8_t sps;         // readings per second
        uint8_t pad[2];
    };

    // The finished shot, kept until the next one finishes so the history can save it after a reset.
    struct Summary {
        uint16_t flags;
        uint8_t pumpOnSrc, pumpOffSrc;
        uint32_t durationMs;
        int32_t dropMs, pumpOnMs, pumpOffMs, cueMs, flowEndMs, settledMs;   // after the timer start, -1 unknown
        float yield, cueW, cueQ, pumpOffW, peak, avgFlow, dropErr, firstDrop;
        Context ctx;
        uint8_t nEvents;
        Event ev[MAX_EVENTS];
    };

    // A copy for other tasks, made by the main loop after each reading.
    struct Status {
        uint32_t seq;
        uint8_t state, phase;
        uint16_t flags;
        uint32_t elapsedMs;
        float weight, flow, jitter, dose, target, ratio, firstDrop, avgFlow, yield, lag;
        bool cue, manual, overload, sensorOk, autoStart, autoTare, zeroTrack, pumpStart, updating;
        float ratioSet, targetSet, dosingCup, pumpLevel, leadSpread, sps;
        uint8_t leadCount, machine, calState;
        int16_t grind10;
        uint16_t recipe;
        uint32_t commandsLost, gaps;
        int32_t raw;
        float calFactor;
    };

    enum Key : uint16_t {
        K_DOSE = 1, K_RATIO, K_TARGET, K_AUTO_START, K_AUTO_TARE, K_ZERO_TRACK, K_PUMP_START, K_PUMP_LEVEL,
        K_HOLD_AUTO_TARE, K_RESET_LEARNING, K_FORGET_DOSING_CUP, K_MACHINE, K_GRIND, K_RECIPE,
        K_SCALE_FACTOR, K_BREW_THRESHOLD, K_STABILITY_TIMEOUT, K_MEDIAN_SAMPLES, K_AVERAGE_SAMPLES,
    };

    Brew(Scale& scale, FlowRate& flow, SmbComms& smb);
    void begin();

    // From any task. False only when the queue was full and the command was not kept.
    bool post(Command::Type t, Command::Source s, float value = 0, uint32_t at = 0);
    bool set(Key k, float value, Command::Source s = Command::WEB);
    Status status() const {
        Hold h(statusLock);
        return snap;
    }
    // A command for someone else, e.g. WiFi on or off; the main loop collects these.
    bool takeSystem(Command& c);

    // Main loop only from here on.
    void loop();
    void onReading(float weight, float flow, uint32_t ms);
    void beforeSleep();
    void abort(uint16_t why);   // F_ flag saying why
    // From the web task; the next reading publishes it.
    void setUpdating(bool on) { updating = on; }
    bool isUpdating() const { return updating; }
    bool busy() const;          // a shot, a tare or a calibration is under way

    State state() const;
    Phase phase() const { return ph; }
    bool running() const { return ph == WAITING || ph == EXTRACTING; }
    bool recording() const { return ph == WAITING || ph == EXTRACTING || ph == SETTLING; }
    uint32_t elapsedMs() const;
    float seconds() const { return elapsedMs() / 1000.0f; }
    float averageFlow() const;
    float firstDropSeconds() const;     // NAN unless the pump start is known and drops were seen
    bool manualStart() const { return flags & F_MANUAL; }
    bool justFinished();                // true once per shot, when it is final
    uint16_t shotFlags() const { return flags; }
    const Context& context() const { return ctx; }
    const Summary& summary() const { return rec; }
    const Event* events(int& n) const { n = nEvents; return ev; }
    uint32_t startTime() const { return startMs; }

    float dose() const { return doseG; }
    uint32_t doseSetAt() const { return doseMs; }
    float target() const { return doseG > 0 ? doseG * ratioSet : targetSet; }
    float yield() const;
    float ratio() const { return doseG > 0 && ph != READY ? yield() / doseG : NAN; }
    bool cue() const { return cueOn; }
    float lagSeconds() const { return lag; }
    float cueWeight() const { return cueOn ? cueW : NAN; }
    float cueFlow() const { return cueOn ? cueQ : NAN; }
    int32_t cueAtMs() const { return cueOn ? (int32_t)(cueMs - startMs) : -1; }
    int32_t pumpOnAtMs() const { return pumpOnSrc ? (int32_t)(pumpOnMs - startMs) : -1; }
    uint8_t pumpOnSource() const { return pumpOnSrc; }
    int32_t pumpOffAtMs() const { return pumpOffSrc ? (int32_t)(pumpOffMs - startMs) : -1; }
    uint8_t pumpOffSource() const { return pumpOffSrc; }
    float pumpOffWeight() const { return pumpOffSrc ? pumpOffW : NAN; }
    int32_t dropAtMs() const { return dropMs ? (int32_t)(dropMs - startMs) : -1; }
    int32_t flowEndAtMs() const { return flowEndMs ? (int32_t)(flowEndMs - startMs) : -1; }
    int32_t settledAtMs() const { return settledMs ? (int32_t)(settledMs - startMs) : -1; }
    float peakFlow() const { return peak; }
    float dropUncertainty() const { return dropErr; }

    float ratioSetting() const { return ratioSet; }
    float targetSetting() const { return targetSet; }
    bool autoStart() const { return autoOn; }
    bool autoTare() const { return autoTareOn; }
    bool zeroTracking() const { return zeroTrackOn; }
    bool pumpStart() const { return vibOn; }
    float pumpLevel() const { return vibLevel; }
    float dosingCup() const { return dosingCupG; }

    static const uint32_t MAX_SHOT_MS = 180000;   // after this the shot is ended whatever the flow
    static const uint32_t NO_FLOW_MS = 90000;     // a started timer with no drops gives up after this
    static const uint32_t SETTLE_MAX_MS = 30000;  // longest wait for a steady final weight

private:
    Scale& scale;
    FlowRate& flow;
    SmbComms& smb;
    CommandQueue queue, system;
    mutable Guard statusLock;
    Status snap = {};
    uint32_t seq = 0;

    Phase ph = READY;
    uint16_t flags = 0;
    volatile bool updating = false;

    uint32_t startMs = 0, endMs = 0, dropMs = 0, pumpOnMs = 0, pumpOffMs = 0, flowEndMs = 0, settledMs = 0;
    uint8_t pumpOnSrc = SRC_NONE, pumpOffSrc = SRC_NONE;
    float pumpOffW = 0, dropErr = NAN;
    uint32_t lastMs = 0, quietSince = 0, slowSince = 0, tareMs = 0, stepMs = 0, lastReadingMs = 0;
    uint32_t pressMs = 0;   // a finger on a pad presses on the platform too
    uint32_t clearedMs = 0; // when a finished shot was cleared by the cup coming off
    uint32_t lowSince = 0;  // the cup looks lifted; a finger leaving a pad dips it for a moment only
    bool lifted(bool low, uint32_t ms);
    float lastWeight = 0, peak = 0;
    bool firstGram = false;
    uint32_t cupOffSince = 0, lastGaps = 0;
    float beforeCupOff = 0, restW = 0, startW = 0, hiW = 0;
    uint32_t hiMs = 0;

    // The onset fit: resting weight, when the weight rose past the start and end of the fit, and the readings in it.
    float base = 0;
    bool baseSet = false;
    uint32_t cross1 = 0, cross2 = 0;
    struct Bin { uint32_t ms; float w; };
    static const int BINS = 160, BIN_MS = 50;
    Bin bins[BINS];
    int binHead = 0, binCount = 0, binN = 0;
    uint32_t binMs0 = 0;
    float binT = 0, binW = 0;
    void bin(float g, uint32_t ms);
    bool pourNow(float& w) const;

    float doseG = 0, ratioSet = 2.0f, targetSet = 36.0f;
    uint32_t doseMs = 0;
    float minSinceTare = 0;
    bool containerTared = false;
    bool autoOn = true;
    // Start on the pump's vibration through the counter: off unless asked for, level in g rms.
    bool vibOn = false;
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
    float trackedG = 0;       // zero tracking since the last tare
    uint32_t holdAutoTareUntil = 0, emptyMs = 0;

    bool cueOn = false, stoppedAfterCue = false;
    uint32_t cueMs = 0;
    float cueW = 0, cueQ = 0, lag = 1.2f;
    StopLearner learner;
    uint8_t machine = 0;
    int16_t grind10 = -1;
    uint16_t recipe = 0;
    Context ctx = {};

    // Weight every 100 ms while settling, to find a steady final yield.
    static const int RING = 24;
    float ring[RING];
    int ringN = 0, ringHead = 0;
    uint32_t ringNext = 0;
    float finalG = 0, stableG = NAN;
    bool finalized = false, finishedFlag = false;

    Event ev[MAX_EVENTS];
    int nEvents = 0;
    Summary rec = {};

    void run(const Command& c);
    void apply(uint16_t key, float v);
    void start(bool pump, uint32_t at, uint8_t src, bool byHand);
    void stopTimer(uint32_t at, uint8_t src);
    void endFlow(uint32_t at);
    void reset();
    void tare();
    void trackOnset(float w, float q, uint32_t ms);
    void watchPlatform(float& w, float q, uint32_t ms);
    void watchShot(float w, float q, uint32_t ms);
    void settle(float w, float q, uint32_t ms);
    void calibrate(float knownGrams);
    bool onset(uint32_t& at, float& err) const;
    void finalize(bool stable);
    float range(int n) const;
    float slope(int n) const;
    void learn();
    void event(uint8_t type, uint8_t src, uint32_t ms, float value = 0, uint8_t quality = 100);
    void publish();
    void save();
    void saveLearning();
    void loadLearning();
};
