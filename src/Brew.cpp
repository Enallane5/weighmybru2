#include "Brew.h"
#include "Scale.h"
#include "FlowRate.h"
#include "SmbComms.h"
#include <Preferences.h>

static const float FLOW_QUIET = 0.06f;       // g/s, below this the shot has stopped running
static const uint32_t QUIET_MS = 1500;       // how long it must stay quiet before the shot ends
static const float STEP = 2.0f;              // g between readings: a cup or a hand, not a pour
static const float RISE1 = 0.2f, RISE2 = 1.5f;  // g above the resting weight: where the onset fit starts and ends

Brew::Brew(Scale& scale, FlowRate& flow, SmbComms& smb) : scale(scale), flow(flow), smb(smb) {}

void Brew::begin() {
    Preferences p;
    if (p.begin("brew", true)) {
        doseG = p.getFloat("dose", 0);
        ratioSet = p.getFloat("ratio", 2.0f);
        targetSet = p.getFloat("target", 36.0f);
        lag = p.getFloat("lag", 1.2f);
        autoOn = p.getBool("auto", true);
        autoTareOn = p.getBool("autotare", true);
        zeroTrackOn = p.getBool("zerotrack", true);
        dosingCupG = p.getFloat("dosecup", 0);
        vibOn = p.getBool("vib", false);
        vibLevel = p.getFloat("viblevel", 0.03f);
        p.end();
    }
    scale.setShakeLevel(vibLevel);
}

void Brew::save() {
    Preferences p;
    if (!p.begin("brew", false)) return;
    p.putFloat("dose", doseG);
    p.putFloat("ratio", ratioSet);
    p.putFloat("target", targetSet);
    p.putFloat("lag", lag);
    p.putBool("auto", autoOn);
    p.putBool("autotare", autoTareOn);
    p.putBool("zerotrack", zeroTrackOn);
    p.putFloat("dosecup", dosingCupG);
    p.putBool("vib", vibOn);
    p.putFloat("viblevel", vibLevel);
    p.end();
}

void Brew::loop() {
    uint8_t r = pending.exchange(0);
    if (!r) return;
    uint32_t now = millis();
    if (r & REQ_TARE) tare();
    if (r & REQ_CALIBRATE) calibrate(calGrams);
    if (r & REQ_RESET) reset();
    if (r & (REQ_START | REQ_START_PUMP)) {
        if (st != RUNNING) start(r & REQ_START_PUMP, now, true);
    }
    if (r & REQ_STOP) {
        if (st == RUNNING) stop(now);
        else smb.sendRelayOff();
    }
    if (r & REQ_BUTTON) {
        uint32_t at = buttonMs && now - buttonMs < 2000 ? buttonMs : now;
        if (st == IDLE) start(true, at, true);
        else if (st == RUNNING) stop(at);
        else reset();
    }
}

void Brew::trackOnset(float w, float q, uint32_t ms) {
    float prevW = lastWeight;
    if (!baseSet || fabsf(w - prevW) > STEP) stepMs = ms;
    // A cup or a hand rings the platform for a few hundred ms.
    if (!baseSet || ms - stepMs < 1000) {
        base = w;
        baseSet = true;
        cross1 = cross2 = 0;
        return;
    }
    if (!cross1) {
        if (q < 0.1f && w < base + RISE1) base += (w - base) * 0.3f;
        if (w < base) base = w;
        if (w < base + RISE1) return;
        cross1 = ms;
        fn = 0;
        fx = fy = fxy = fxx = 0;
    }
    if (!cross2) {
        if (w < base + RISE1) {
            cross1 = 0;
            return;
        }
        double x = (ms - cross1) / 1000.0, y = sqrt(w - base);
        fn++;
        fx += x;
        fy += y;
        fxy += x * y;
        fxx += x * x;
        if (w >= base + RISE2) cross2 = ms;
    }
    // A small step that never turned into flow, like a few beans: take it as the new rest.
    if (q < 0.1f && ms - cross1 > 2500) {
        base = w;
        cross1 = cross2 = 0;
    }
}

// Early flow rises roughly with the square of time, so the square root of the
// weight added rises in a straight line; where that line meets zero is the first drop.
uint32_t Brew::onset() const {
    double d = fn * fxx - fx * fx;
    if (fn < 3 || d <= 0) return cross1;
    double slope = (fn * fxy - fx * fy) / d;
    if (slope <= 0) return cross1;
    double x0 = (fx - fy / slope) / fn;   // seconds after cross1, negative
    int32_t back = (int32_t)(-x0 * 1000);
    back = constrain(back, 0, 4000);
    return cross1 - min(cross1, (uint32_t)back);
}

static const float ZERO_TRACK_GPS = 0.02f;   // slower than the slowest drips, faster than load-cell creep

// Between shots: follow drift near zero, tare a cup set down on an empty platform,
// and take the beans as the dose when the learned dosing cup is on.
void Brew::watchPlatform(float& w, float q, uint32_t ms) {
    if (st == RUNNING || pending.load() & REQ_TARE) return;
    if (zeroTrackOn && st == IDLE && !cross1 && !dosing && fabsf(w) < 0.3f && fabsf(q) < 0.03f && ms - tareMs > 2000) {
        float most = ZERO_TRACK_GPS * (ms - lastMs) / 1000.0f;
        float g = constrain(w, -most, most);
        scale.nudgeZero(g);
        w -= g;
        base -= g;
        settleW -= g;
        taredG += g;
    }
    float load = w + taredG;
    if (load < 2.0f) {
        empty = true;
        dosing = false;
        emptyMs = ms;
    } else if (empty && ms - emptyMs > 3000) {
        empty = false;  // filled slowly, so it is being weighed, not set down
    }
    if (fabsf(w - settleW) > 0.3f) {
        settleW = w;
        settleMs = ms;
    }
    if (ms - settleMs < 800 || fabsf(q) > 0.1f) return;
    if (empty && taredG > 0 && autoTareOn) {
        tare();  // the tared cup came off: back to plain zero
    } else if (empty && load >= 10.0f && autoTareOn && settleMs - emptyMs < 1500 && (int32_t)(ms - holdAutoTareUntil) >= 0) {
        bool cup = dosingCupG > 0 && fabsf(load - dosingCupG) < 1.0f;
        tare();
        autoTaredG = w;
        dosing = cup;
    } else if (dosing && w >= 3.0f && w <= 40.0f && ms - settleMs >= 1500) {
        setDose(w);
        dosing = false;
    }
}

void Brew::onReading(float w, float q, uint32_t ms) {
    watchPlatform(w, q, ms);
    minSinceTare = min(minSinceTare, w);

    switch (st) {
    case IDLE:
        trackOnset(w, q, ms);
        // A tared cup sitting still, and the platform shaking past the level for 2 s.
        if (vibOn && !dosing && !empty && fabsf(w) < 0.5f && ms - tareMs > 2000 && ms - settleMs > 1000) {
            float j = scale.shake();
            if (j > vibLevel && !vibSince) vibSince = ms;
            else if (j < 0.7f * vibLevel) vibSince = 0;
            if (vibSince && ms - vibSince >= 2000) {
                start(false, vibSince, true);
                vibStarted = true;
                break;
            }
        } else {
            vibSince = 0;
        }
        if (autoOn && !dosing && cross2 && q >= 0.4f && ms - tareMs > 1500) {
            start(false, onset(), false);
            dropMs = startMs;
        }
        break;

    case RUNNING: {
        if (!dropMs) {
            trackOnset(w, q, ms);
            if (cross2) dropMs = max(onset(), startMs);
            if (!dropMs && vibStarted && ms - startMs > 20000) {
                reset();  // shaken by something other than the pump
                break;
            }
        }
        peakFlow = max(peakFlow, q);
        float goal = target();
        if (dropMs && !cueOn && goal > 0 && q > 0.3f && w + q * lag >= goal) {
            cueOn = true;
            cueMs = ms;
            cueWeight = w;
            cueFlow = q;
        }
        if (cueOn && !stoppedAfterCue && q < cueFlow * 0.5f && ms - cueMs < 4000) stoppedAfterCue = true;
        if (dropMs && peakFlow >= 0.5f) {
            if (q < FLOW_QUIET) {
                if (!quietSince) quietSince = ms;
                if (ms - quietSince >= QUIET_MS) {
                    stop(quietSince - min(quietSince, scale.latencyMs()));
                    finalize();
                }
            } else {
                quietSince = 0;
            }
        }
        break;
    }

    case DONE:
        if (w < finalG - 5.0f) {
            // Cup lifted.
            finalize();
            reset();
            break;
        }
        if (!finalized) {
            finalG = w;
            if (q < FLOW_QUIET) {
                if (!quietSince) quietSince = ms;
                if (ms - quietSince >= QUIET_MS) finalize();
            } else {
                quietSince = 0;
            }
            if (ms - endMs > 15000) finalize();
        }
        break;
    }
    lastMs = ms;
    lastWeight = w;
}

void Brew::start(bool pump, uint32_t at, bool byHand) {
    st = RUNNING;
    manual = byHand;
    startMs = at;
    endMs = dropMs = quietSince = 0;
    peakFlow = 0;
    cueOn = stoppedAfterCue = false;
    finalized = false;
    finalG = 0;
    cross1 = cross2 = 0;
    baseSet = false;
    vibStarted = false;
    vibSince = 0;
    if (pump) smb.sendRelayOn();
}

void Brew::stop(uint32_t at) {
    st = DONE;
    endMs = at;
    finalG = lastWeight;
    quietSince = 0;
    smb.sendRelayOff();
}

void Brew::finalize() {
    if (finalized || st != DONE) return;
    finalized = true;
    finishedFlag = dropMs != 0;
    // Learn how much more lands after the cue: the barista's reaction plus the drip.
    if (cueOn && stoppedAfterCue && cueFlow > 0.3f) {
        float seen = (finalG - cueWeight) / cueFlow;
        if (seen > 0.2f && seen < 5.0f) {
            lag = constrain(lag + (seen - lag) * 0.5f, 0.3f, 4.0f);
            save();
        }
    }
}

bool Brew::justFinished() {
    bool f = finishedFlag;
    finishedFlag = false;
    return f;
}

void Brew::reset() {
    if (st == RUNNING) smb.sendRelayOff();
    if (st == DONE) finalize();
    st = IDLE;
    manual = vibStarted = false;
    vibSince = 0;
    cueOn = false;
    startMs = endMs = dropMs = quietSince = 0;
    cross1 = cross2 = 0;
    baseSet = false;
}

void Brew::tare() {
    float w = lastWeight;
    // Beans in a dosing cup: a container was tared, 3-40 g went in, and nothing was lifted since.
    if (st == IDLE && containerTared && w >= 3.0f && w <= 40.0f && minSinceTare >= -1.0f &&
        fabsf(flow.getFlowRate()) < 0.2f) {
        setDose(w);
        if (taredG >= 5.0f && taredG <= 300.0f && fabsf(taredG - dosingCupG) > 0.3f) {
            dosingCupG = taredG;
            save();
        }
    }
    taredG += w;
    if (taredG < 2.0f) taredG = 0;
    empty = taredG < 2.0f;
    containerTared = taredG > 3.0f;
    autoTaredG = 0;
    dosing = false;
    settleW = 0;
    settleMs = millis();
    scale.tare();
    tareMs = millis();
    minSinceTare = 0;
    if (st == DONE) reset();
    baseSet = false;
    cross1 = cross2 = 0;
}

void Brew::beforeSleep() {
    smb.sendRelayOff();
    if (st == RUNNING) stop(millis());
}

uint32_t Brew::elapsedMs() const {
    if (st == IDLE) return 0;
    uint32_t end = st == RUNNING ? millis() : endMs;
    return end > startMs ? end - startMs : 0;
}

float Brew::averageFlow() const {
    if (!dropMs) return 0;
    uint32_t end = st == RUNNING ? lastMs : endMs;
    if (end <= dropMs + 1000) return 0;
    return yield() * 1000.0f / (end - dropMs);
}

float Brew::firstDropSeconds() const {
    if (!manual || !dropMs) return NAN;
    return (dropMs - startMs) / 1000.0f;
}

void Brew::setDose(float g) {
    doseG = g > 0 ? g : 0;
    doseMs = millis() | 1;
    save();
}

void Brew::setRatio(float r) {
    if (r >= 0.5f && r <= 20.0f) { ratioSet = r; save(); }
}

void Brew::setTarget(float g) {
    if (g > 0 && g <= 2000.0f) { targetSet = g; save(); }
}

void Brew::setAutoStart(bool on) {
    autoOn = on;
    save();
}

void Brew::setPumpStart(bool on) {
    vibOn = on;
    save();
}

void Brew::setPumpLevel(float g) {
    vibLevel = constrain(g, 0.002f, 1.0f);
    scale.setShakeLevel(vibLevel);
    save();
}

void Brew::setAutoTare(bool on) {
    autoTareOn = on;
    save();
}

void Brew::setZeroTracking(bool on) {
    zeroTrackOn = on;
    save();
}

// A test weight set down on the empty scale may have been tared away: put it back first.
void Brew::calibrate(float knownGrams) {
    if (autoTaredG > 0 && fabsf(lastWeight) < 1.0f) {
        scale.nudgeZero(-autoTaredG);
        taredG -= autoTaredG;
        autoTaredG = 0;
        empty = false;
    }
    scale.calibrate(knownGrams);
}

void Brew::holdAutoTare(uint32_t ms) {
    holdAutoTareUntil = millis() + ms;
    if (ms) empty = false;
}

void Brew::forgetDosingCup() {
    dosingCupG = 0;
    dosing = false;
    save();
}

void Brew::resetLearning() {
    lag = 1.2f;
    save();
}
