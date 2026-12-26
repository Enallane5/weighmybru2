#include "Brew.h"
#include "Scale.h"
#include "FlowRate.h"
#include "SmbComms.h"
#include <Preferences.h>
#include <algorithm>

static const float FLOW_QUIET = 0.06f;       // g/s, below this the shot has stopped running
static const uint32_t QUIET_MS = 1500;       // how long it must stay quiet before the flow has ended
static const uint32_t SLOW_TAIL_MS = 8000;   // a slow drip this long after the main flow ends the shot too
static const float STEP = 2.0f;              // g between readings: a cup or a hand, not a pour
static const float RISE1 = 0.2f, RISE2 = 1.5f;  // g above the resting weight: where the onset fit starts and ends
static const float CUP_OFF = 5.0f;           // g drop that means the cup came off
static const uint32_t SENSOR_LOST_MS = 2000;

Brew::Brew(Scale& scale, FlowRate& flow, SmbComms& smb) : scale(scale), flow(flow), smb(smb) {}

static float okOr(float v, float lo, float hi, float fallback) { return v >= lo && v <= hi ? v : fallback; }

void Brew::begin() {
    Preferences p;
    if (p.begin("brew", true)) {
        doseG = okOr(p.getFloat("dose", 0), 0, 40, 0);
        ratioSet = okOr(p.getFloat("ratio", 2.0f), 0.5f, 20, 2.0f);
        targetSet = okOr(p.getFloat("target", 36.0f), 1, 2000, 36.0f);
        lag = okOr(p.getFloat("lag", 1.2f), StopLearner::MIN, StopLearner::MAX, 1.2f);
        autoOn = p.getBool("auto", true);
        autoTareOn = p.getBool("autotare", true);
        zeroTrackOn = p.getBool("zerotrack", true);
        dosingCupG = okOr(p.getFloat("dosecup", 0), 5, 300, 0);
        vibOn = p.getBool("vib", false);
        vibLevel = okOr(p.getFloat("viblevel", 0.03f), 0.002f, 1.0f, 0.03f);
        machine = (uint8_t)constrain(p.getUChar("machine", 0), 0, 3);
        grind10 = p.getShort("grind10", -1);
        recipe = p.getUShort("recipe", 0);
        p.end();
    }
    loadLearning();
    scale.setShakeLevel(vibLevel);
    publish();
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
    p.putUChar("machine", machine);
    p.putShort("grind10", grind10);
    p.putUShort("recipe", recipe);
    p.end();
}

static void leadKey(char* k, uint8_t machine) { snprintf(k, 8, "lead%u", machine); }

void Brew::loadLearning() {
    learner.clear();
    Preferences p;
    if (!p.begin("brew", true)) return;
    char k[8];
    leadKey(k, machine);
    StopLearner::Store s;
    size_t len = p.getBytesLength(k);
    if (len && len <= sizeof s && p.getBytes(k, &s, len) == len) learner.load(&s, len);
    p.end();
    // Before this firmware only one value was kept; it still counts for the first machine.
    if (learner.count()) lag = learner.estimate(lag);
}

void Brew::saveLearning() {
    Preferences p;
    if (!p.begin("brew", false)) return;
    char k[8];
    leadKey(k, machine);
    p.putBytes(k, &learner.store(), sizeof(StopLearner::Store));
    p.putFloat("lag", lag);
    p.end();
}

bool Brew::post(Command::Type t, Command::Source s, float value, uint32_t at) {
    Command c;
    c.type = t;
    c.source = s;
    c.value = value;
    c.at = at ? at : millis();
    if (t == Command::WIFI_UP || t == Command::WIFI_DOWN) return system.push(c);
    return queue.push(c);
}

bool Brew::set(Key k, float value, Command::Source s) {
    Command c;
    c.type = Command::SET;
    c.source = s;
    c.key = k;
    c.value = value;
    c.at = millis();
    return queue.push(c);
}

bool Brew::takeSystem(Command& c) { return system.pop(c); }

void Brew::loop() {
    Command c;
    bool any = false;
    // A handful per pass keeps the readings flowing even if a page floods the queue.
    for (int i = 0; i < 8 && queue.pop(c); i++) {
        run(c);
        any = true;
    }
    uint32_t now = millis();
    if (recording() && lastReadingMs && now - lastReadingMs > SENSOR_LOST_MS) {
        event(EV_SENSOR_GAP, SRC_INFERRED, now, now - lastReadingMs, 0);
        abort(F_SENSOR_GAP);
        any = true;
    }
    if (any) publish();
}

void Brew::run(const Command& c) {
    uint32_t now = millis();
    // Times from other tasks can be a little ahead of this loop's clock, or stale.
    uint32_t at = (int32_t)(now - c.at) >= 0 && now - c.at < 2000 ? c.at : now;
    bool autoStarted = running() && !(flags & (F_MANUAL | F_PUMP_START));
    if (c.source == Command::PAD) pressMs = now;
    switch (c.type) {
    case Command::TARE: tare(); break;
    case Command::CALIBRATE: calibrate(c.value); break;
    case Command::RESET: reset(); break;
    case Command::START:
    case Command::START_PUMP:
    case Command::BUTTON:
        // A tap that began before the shot cleared itself was meant to clear it; lifting the
        // finger can dip the platform enough to look like the cup coming off.
        if (ph == READY && c.type == Command::BUTTON && clearedMs && (int32_t)(clearedMs - at) >= 0) break;
        if (ph == READY || (c.type != Command::BUTTON && !running())) {
            if (updating) break;
            if (ph != READY) reset();
            start(c.type != Command::START, at, SRC_TIMER, true);
        } else if (autoStarted && (int32_t)(at - dropMs) <= 0) {
            // Pressed before the drops, but the automatic start was handled first: the press is the start.
            startMs = at;
            pumpOnMs = at;
            pumpOnSrc = SRC_TIMER;
            flags |= F_MANUAL;
            nEvents = 0;
            event(EV_TIMER_START, SRC_TIMER, at);
            event(EV_PUMP_ON, SRC_TIMER, at, 0, 80);
            event(EV_FIRST_DROP, SRC_INFERRED, dropMs, dropErr);
        } else if (autoStarted && now - startMs < 5000) {
            // A late press for a shot already timed from its first drops.
        } else if (c.type == Command::BUTTON && running()) {
            stopTimer(at, SRC_TIMER);
        } else if (c.type == Command::BUTTON && !running()) {
            reset();
        }
        break;
    case Command::STOP:
        if (running()) stopTimer(at, SRC_TIMER);
        else smb.sendRelayOff();
        break;
    case Command::MARK_PUMP_ON:
        if (ph == READY && !updating) {
            start(false, at, SRC_MARK, true);
        } else if (running() && (!dropMs || (int32_t)(at - dropMs) <= 0)) {
            pumpOnMs = at;
            pumpOnSrc = SRC_MARK;
            event(EV_PUMP_ON, SRC_MARK, at);
        }
        break;
    case Command::MARK_PUMP_OFF:
        if (recording()) {
            pumpOffMs = at;
            pumpOffSrc = SRC_MARK;
            pumpOffW = lastWeight;
            event(EV_PUMP_OFF, SRC_MARK, at, lastWeight);
            if (running()) stopTimer(at, SRC_MARK);
        }
        break;
    case Command::RELAY_ON: smb.sendRelayOn(); break;
    case Command::RELAY_OFF: smb.sendRelayOff(); break;
    case Command::ABORT: abort(F_ABORTED); break;
    case Command::SET: apply(c.key, c.value); break;
    default: break;
    }
}

void Brew::apply(uint16_t key, float v) {
    bool keep = true;
    switch (key) {
    case K_DOSE: doseG = v > 0 && v <= 40 ? v : 0; doseMs = millis() | 1; break;
    case K_RATIO: if (v >= 0.5f && v <= 20.0f) ratioSet = v; else keep = false; break;
    case K_TARGET: if (v >= 1 && v <= 2000.0f) targetSet = v; else keep = false; break;
    case K_AUTO_START: autoOn = v != 0; break;
    case K_AUTO_TARE: autoTareOn = v != 0; break;
    case K_ZERO_TRACK: zeroTrackOn = v != 0; break;
    case K_PUMP_START: vibOn = v != 0; break;
    case K_PUMP_LEVEL: vibLevel = constrain(v, 0.002f, 1.0f); scale.setShakeLevel(vibLevel); break;
    case K_HOLD_AUTO_TARE:
        holdAutoTareUntil = millis() + (uint32_t)constrain(v, 0.0f, 120.0f) * 1000;
        if (v > 0) empty = false;
        keep = false;
        break;
    case K_RESET_LEARNING: learner.clear(); lag = 1.2f; saveLearning(); keep = false; break;
    case K_FORGET_DOSING_CUP: dosingCupG = 0; dosing = false; break;
    case K_MACHINE:
        if (v >= 0 && v <= 3 && (uint8_t)v != machine) {
            machine = (uint8_t)v;
            lag = 1.2f;
            loadLearning();
        }
        break;
    case K_GRIND: grind10 = v >= 0 && v < 3000 ? (int16_t)lroundf(v * 10) : -1; break;
    case K_RECIPE: recipe = v >= 0 && v < 65535 ? (uint16_t)v : 0; break;
    case K_SCALE_FACTOR: if (!busy()) scale.set_scale(v); keep = false; break;
    case K_BREW_THRESHOLD: scale.setBrewingThreshold(v); keep = false; break;
    case K_STABILITY_TIMEOUT: scale.setStabilityTimeout((unsigned long)v); keep = false; break;
    case K_MEDIAN_SAMPLES: scale.setMedianSamples((int)v); keep = false; break;
    case K_AVERAGE_SAMPLES: scale.setAverageSamples((int)v); keep = false; break;
    default: keep = false; break;
    }
    if (keep) save();
}

void Brew::event(uint8_t type, uint8_t src, uint32_t ms, float value, uint8_t quality) {
    if (nEvents >= MAX_EVENTS) return;
    ev[nEvents++] = {type, src, quality, 0, (int32_t)(ms - startMs), value};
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
    }
    if (!cross2) {
        if (w < base + RISE1) {
            cross1 = 0;
            return;
        }
        if (w >= base + RISE2 || ms - cross1 > 4000) cross2 = ms;
    }
    // A small step that never turned into flow, like a few beans: take it as the new rest.
    if (q < 0.1f && ms - cross1 > 2500) {
        base = w;
        cross1 = cross2 = 0;
    }
}

// Unfiltered readings averaged over 50 ms, so the onset fit sees the same spacing at any sample rate
// and none of the display filter's delay.
void Brew::bin(float g, uint32_t ms) {
    if (binN && ms - binMs0 >= BIN_MS) {
        bins[binHead] = {binMs0 + (uint32_t)(binT / binN), binW / binN};
        binHead = (binHead + 1) % BINS;
        if (binCount < BINS) binCount++;
        binN = 0;
    }
    if (!binN) {
        binMs0 = ms;
        binT = binW = 0;
    }
    binT += ms - binMs0;
    binW += g;
    binN++;
}

// Where the first drop landed: the readings rest, then rise with one of a few shapes. A stream at once
// rises in a straight line; flow that builds up rises as t^1.5 or t^2, or as a first-order ramp that
// starts like t^2 and straightens out. Every shape and every t0 on a 20 ms grid up to the first rise is
// fitted by least squares and the best is taken; the spread of t0 that fits almost as well is the uncertainty.
static const int SHAPES = 6;
static const float TAU[] = {0, 0, 0, 0.5f, 1.0f, 2.0f};

static float rise(int s, float d, float ex, float e0) {
    if (d <= 0) return 0;
    return s == 0 ? d : s == 1 ? d * sqrtf(d) : s == 2 ? d * d : d - TAU[s] * (1 - ex * e0);
}

// Least-squares misfit of rest-then-rise with shape s starting at t0, the weights centred on their mean.
// ex holds e^(-t/tau) for the ramps. With res, the leftover of each reading is written there.
static float misfit(int s, float t0, const float* t, const float* y, const float* ex, int n, float* res = nullptr) {
    float e0 = s >= 3 ? expf(t0 / TAU[s]) : 0;
    float sx = 0, sxx = 0, sxy = 0, syy = 0;
    for (int i = 0; i < n; i++) {
        float x = rise(s, t[i] - t0, ex[i], e0);
        sx += x; sxx += x * x; sxy += x * y[i]; syy += y[i] * y[i];
    }
    float vx = sxx - sx * sx / n;
    if (vx <= 1e-6f || sxy <= 0) return INFINITY;
    if (res) {
        float a = sxy / vx, c = -a * sx / n;
        for (int i = 0; i < n; i++) res[i] = y[i] - c - a * rise(s, t[i] - t0, ex[i], e0);
    }
    return max(0.0f, syy - sxy * sxy / vx);
}

bool Brew::onset(uint32_t& at, float& err) const {
    at = cross1;
    err = 1.0f;
    uint32_t from = max(stepMs + 1000, cross1 > 3000 ? cross1 - 3000 : 0), to = cross2 ? cross2 : lastMs;
    // The HX711 settles over four conversions, so each reading describes the load two conversions earlier.
    float lag = scale.sampleRate() > 0 ? 2.0f / scale.sampleRate() : 0.2f;
    static float t[BINS], y[BINS], ex[3][BINS];
    int n = 0;
    for (int k = 0; k < binCount; k++) {
        const Bin& b = bins[(binHead + BINS - binCount + k) % BINS];
        if ((int32_t)(b.ms - from) < 0 || (int32_t)(b.ms - to) > 0) continue;
        t[n] = (int32_t)(b.ms - cross1) / 1000.0f - lag;
        y[n] = b.w;
        n++;
    }
    if (n < 8 || t[0] > -0.3f) return false;
    float mean = 0;
    for (int i = 0; i < n; i++) mean += y[i];
    mean /= n;
    for (int i = 0; i < n; i++) y[i] -= mean;
    for (int r = 0; r < 3; r++)
        for (int i = 0; i < n; i++) ex[r][i] = expf(-t[i] / TAU[r + 3]);
    // Up to 3.2 s of rest before the rise, on a 20 ms grid.
    const int STEPS = 165;
    float best = INFINITY;
    int bp = -1, bk = -1;
    for (int s = 0; s < SHAPES; s++)
        for (int k = 0; k < STEPS && t[0] + k * 0.02f <= 0.02f; k++) {
            float e = misfit(s, t[0] + k * 0.02f, t, y, ex[max(0, s - 3)], n);
            if (e < best) { best = e; bp = s; bk = k; }
        }
    if (bp < 0) return false;
    float t0 = t[0] + bk * 0.02f;
    // Neighbouring readings are not independent: the HX711 smooths over four conversions, the pump shakes
    // the platform slowly, and no shape is exact. How much the leftovers follow each other says by how much.
    static float res[BINS];
    misfit(bp, t0, t, y, ex[max(0, bp - 3)], n, res);
    float rr = 0, r1 = 0;
    for (int i = 0; i < n; i++) {
        rr += res[i] * res[i];
        if (i) r1 += res[i] * res[i - 1];
    }
    float rho = rr > 0 ? constrain(r1 / rr, 0.0f, 0.9f) : 0;
    float together = (1 + rho) / (1 - rho);
    float limit = best + 4.0f * together * max(best / (n - 3), 1e-6f);
    float lo = t0, hi = t0;
    for (int s = 0; s < SHAPES; s++)
        for (int k = 0; k < STEPS && t[0] + k * 0.02f <= 0.02f; k++)
            if (misfit(s, t[0] + k * 0.02f, t, y, ex[max(0, s - 3)], n) <= limit) {
                lo = min(lo, t[0] + k * 0.02f);
                hi = max(hi, t[0] + k * 0.02f);
            }
    err = min(2.0f, max(lag / 2, (hi - lo) / 2));
    if (t0 > 0) t0 = 0;
    at = cross1 - (uint32_t)min((float)cross1, -t0 * 1000.0f);
    return true;
}

static const float ZERO_TRACK_GPS = 0.02f;   // slower than the slowest drips, faster than load-cell creep

// Between shots: follow drift near zero, tare a cup set down on an empty platform,
// and take the beans as the dose when the learned dosing cup is on.
void Brew::watchPlatform(float& w, float q, uint32_t ms) {
    if (recording() || scale.isTaring() || scale.isCalibrating()) return;
    // Only an empty platform is followed: anything tared on it may be collecting liquid.
    if (zeroTrackOn && ph == READY && !cross1 && !dosing && taredG < 2.0f && fabsf(trackedG) < 1.5f &&
        fabsf(w) < 0.3f && fabsf(q) < 0.03f && ms - tareMs > 2000) {
        float most = ZERO_TRACK_GPS * (ms - lastMs) / 1000.0f;
        float g = constrain(w, -most, most);
        scale.nudgeZero(g);
        w -= g;
        base -= g;
        settleW -= g;
        trackedG += g;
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
    restW = w;
    if (empty && taredG > 0 && autoTareOn) {
        tare();  // the tared cup came off: back to plain zero
    } else if (empty && load >= 10.0f && autoTareOn && settleMs - emptyMs < 1500 &&
               (int32_t)(ms - holdAutoTareUntil) >= 0) {
        float beans = load - dosingCupG;
        if (dosingCupG > 0 && beans >= 3.0f && beans <= 40.0f) {
            // The dosing cup came back already filled: take off just the cup.
            scale.nudgeZero(dosingCupG);
            w -= dosingCupG;
            taredG += dosingCupG;
            empty = false;
            dosing = true;
            settleMs = ms;
            return;
        }
        bool cup = dosingCupG > 0 && fabsf(load - dosingCupG) < 0.6f;
        tare();
        autoTaredG = w;
        dosing = cup;
    } else if (dosing && w >= 3.0f && w <= 40.0f && ms - settleMs >= 1500) {
        doseG = w;
        doseMs = ms | 1;
        save();
        dosing = false;
    } else if (dosing && w > 40.0f) {
        dosing = false;  // far too much for beans: it is an ordinary cup after all
    }
}

void Brew::onReading(float w, float q, uint32_t ms) {
    bin(scale.rawGrams(), ms);
    watchPlatform(w, q, ms);
    minSinceTare = min(minSinceTare, w);
    if (scale.overloaded() && recording() && !(flags & F_OVERLOAD)) {
        flags |= F_OVERLOAD;
        event(EV_OVERLOAD, SRC_INFERRED, ms, w);
    }
    if (recording() && scale.gaps() != lastGaps) {
        uint32_t gap = scale.lastGapMs();
        event(EV_SENSOR_GAP, SRC_INFERRED, ms, gap, 0);
        if (gap > 500) flags |= F_SENSOR_GAP;
    }
    lastGaps = scale.gaps();

    switch (ph) {
    case READY: {
        trackOnset(w, q, ms);
        // A tared cup sitting still, and the platform shaking past the level for 2 s.
        if (vibOn && !updating && !dosing && !empty && fabsf(w) < 0.5f && ms - tareMs > 2000 && ms - settleMs > 1000 &&
            ms - pressMs > 2000) {
            float j = scale.shake();
            if (j > vibLevel && !vibSince) vibSince = ms;
            else if (j < 0.7f * vibLevel) vibSince = 0;
            if (vibSince && ms - vibSince >= 2000) {
                start(false, vibSince, SRC_INFERRED, false);
                flags |= F_PUMP_START;
                break;
            }
        } else {
            vibSince = 0;
        }
        // Beans tipped into the dosing cup are done within a few seconds; flow into a cup that only
        // weighs the same keeps going, and the start is still taken from the onset fit.
        bool steady = !dosing || (cross1 && ms - cross1 > 6000);
        if (autoOn && !updating && steady && cross2 && q >= 0.4f && ms - tareMs > 1500 && ms - pressMs > 1500) {
            uint32_t at;
            float err;
            onset(at, err);
            start(false, at, SRC_NONE, false);
            dosing = false;
            dropMs = startMs;
            dropErr = err;
            ph = EXTRACTING;
            event(EV_FIRST_DROP, SRC_INFERRED, dropMs, err, (uint8_t)constrain(100 - err * 100, 0.0f, 100.0f));
        }
        break;
    }
    case WAITING:
        trackOnset(w, q, ms);
        if (cross2) {
            uint32_t at;
            float err;
            bool fit = onset(at, err);
            dropMs = max(at, startMs);
            dropErr = err;
            ph = EXTRACTING;
            event(EV_FIRST_DROP, SRC_INFERRED, dropMs, err, fit ? (uint8_t)constrain(100 - err * 100, 0.0f, 100.0f) : 20);
        } else if (ms - startMs > ((flags & F_PUMP_START) ? 20000u : NO_FLOW_MS)) {
            reset();  // shaken by something other than the pump, or a timer left running
            break;
        }
        watchShot(w, q, ms);
        break;
    case EXTRACTING:
        watchShot(w, q, ms);
        break;
    case SETTLING:
        settle(w, q, ms);
        break;
    case COMPLETE:
    case ABORTED:
        if (lifted(w < finalG - CUP_OFF && ms - pressMs > 1200, ms)) {
            reset();
            clearedMs = ms;
        }
        break;
    }
    lastMs = ms;
    lastReadingMs = ms;
    lastWeight = w;
    publish();
}

// During the shot: the cue, cup and hand trouble, and the end of the flow.
void Brew::watchShot(float w, float q, uint32_t ms) {
    if (cupOffSince) {
        if (w > beforeCupOff - 3.0f) {
            cupOffSince = 0;
            event(EV_CUP_BACK, SRC_INFERRED, ms, w);
            flow.clear();
        } else if (ms - cupOffSince > 3000) {
            // Taken away for good: the shot ends where the cup left.
            uint32_t off = cupOffSince;
            cupOffSince = 0;
            if (!dropMs) { reset(); return; }
            endFlow(off);
            finalG = beforeCupOff;
            finalize(false);
            reset();
        }
        return;
    }
    // The highest weight of about the last second, since the reading takes a few samples to fall.
    // A finger pressing a pad, and the dip as it lets go, are not the cup.
    bool finger = ms - pressMs < 1200;
    if (w >= hiW || ms - hiMs > 1000 || finger) {
        hiW = w;
        hiMs = ms;
    }
    // Below where it rested before the shot: a finger on the pad lifting off is not the cup going.
    if (!finger && w < hiW - CUP_OFF && w < startW - 2.0f) {
        cupOffSince = ms;
        beforeCupOff = hiW;
        flags |= F_CUP_REMOVED;
        event(EV_CUP_REMOVED, SRC_INFERRED, ms, lastWeight);
        return;
    }
    if (fabsf(w - lastWeight) > STEP && dropMs) {
        flags |= F_DISTURBED;
        event(EV_DISTURBANCE, SRC_INFERRED, ms, w - lastWeight);
    }
    if (!dropMs) return;
    if (!firstGram && w >= 1.0f) {
        firstGram = true;
        event(EV_FIRST_GRAM, SRC_INFERRED, ms, w);
    }
    peak = max(peak, q);
    float goal = target();
    if (!cueOn && goal > 0 && q > 0.3f && w + q * lag >= goal) {
        cueOn = true;
        flags |= F_CUE;
        cueMs = ms;
        cueW = w;
        cueQ = q;
        event(EV_CUE, SRC_INFERRED, ms, w);
    }
    if (cueOn && !stoppedAfterCue && q < cueQ * 0.5f && ms - cueMs < 4000) {
        stoppedAfterCue = true;
        if (!pumpOffSrc) {
            // Flow halves within a second or so of the pump stopping.
            pumpOffMs = ms - min(ms - cueMs, 700u + scale.latencyMs());
            pumpOffSrc = SRC_INFERRED;
            pumpOffW = cueW + (w - cueW) * 0.5f;
            event(EV_PUMP_OFF, SRC_INFERRED, pumpOffMs, pumpOffW, 50);
        }
    }
    if (ms - startMs > MAX_SHOT_MS) {
        flags |= F_MAX_TIME;
        event(EV_MAX_TIME, SRC_INFERRED, ms, w);
        endFlow(ms);
        return;
    }
    if (peak >= 0.2f) {
        if (q < FLOW_QUIET) {
            if (!quietSince) quietSince = ms;
            if (ms - quietSince >= QUIET_MS) {
                endFlow(quietSince - min(quietSince, scale.latencyMs()));
                return;
            }
        } else {
            quietSince = 0;
        }
        if (q < max(FLOW_QUIET, 0.12f * peak) && q < 0.25f) {
            if (!slowSince) slowSince = ms;
            if (ms - slowSince >= SLOW_TAIL_MS) {
                flags |= F_SLOW_TAIL;
                endFlow(slowSince);
            }
        } else {
            slowSince = 0;
        }
    }
}

// After the flow: keep recording until the weight holds still, then take that as the yield.
void Brew::settle(float w, float q, uint32_t ms) {
    if (ms - pressMs < 1200) return;   // still ringing from the finger that stopped the timer
    float m = NAN;
    if (ringN) {
        float t[RING];
        for (int i = 0; i < ringN; i++) t[i] = ring[i];
        std::sort(t, t + ringN);
        m = t[ringN / 2];
    }
    if (lifted(ringN && w < m - CUP_OFF, ms)) {
        // Lifted before it settled: still good if the last second barely moved.
        bool still = flowEndMs && ringN >= 10 && range(10) <= 0.3f;
        finalG = m;
        finalize(still);
        reset();
        clearedMs = ms;
        return;
    }
    if (lowSince) return;   // keep what it weighed before it looked lifted
    if (ms >= ringNext) {
        ringNext = ms + 100;
        ring[ringHead] = w;
        ringHead = (ringHead + 1) % RING;
        if (ringN < RING) ringN++;
    }
    uint32_t since = flowEndMs ? flowEndMs : endMs;
    // Steady means barely moving over 1.5 s and no drift over the whole 2.4 s; a drop now and then is drift.
    // Stopped by hand while it still ran: the flow end is still to come.
    if (!flowEndMs) {
        if (q >= FLOW_QUIET) quietSince = 0;
        else if (!quietSince) quietSince = ms;
        else if (ms - quietSince >= QUIET_MS) endFlow(quietSince - min(quietSince, scale.latencyMs()));
    }
    if (ringN == RING && flowEndMs && ms - since >= 1000) {
        if (range(15) <= max(0.12f, 5 * scale.jitter()) && fabsf(slope(RING)) < 0.008f) {
            stableG = m;
            finalG = m;
            settledMs = ms;
            finalize(true);
            return;
        }
    }
    if (ms - since > SETTLE_MAX_MS) {
        finalG = isnan(m) ? w : m;
        finalize(false);
    }
}

// Least-squares slope of the last n weights in the settling ring, g/s.
float Brew::slope(int n) const {
    n = min(n, ringN);
    if (n < 3) return NAN;
    float sx = 0, sy = 0, sxx = 0, sxy = 0;
    for (int i = 0; i < n; i++) {
        float x = -0.1f * i, y = ring[(ringHead - 1 - i + RING) % RING];
        sx += x; sy += y; sxx += x * x; sxy += x * y;
    }
    return (n * sxy - sx * sy) / (n * sxx - sx * sx);
}

float Brew::range(int n) const {
    float lo = 1e9f, hi = -1e9f;
    for (int i = 0; i < n && i < ringN; i++) {
        float v = ring[(ringHead - 1 - i + RING) % RING];
        lo = min(lo, v);
        hi = max(hi, v);
    }
    return hi - lo;
}

void Brew::start(bool pump, uint32_t at, uint8_t src, bool byHand) {
    ph = WAITING;
    flags = byHand ? F_MANUAL : 0;
    startW = min(restW, lastWeight);
    hiW = lastWeight;
    hiMs = at;
    startMs = at;
    endMs = dropMs = flowEndMs = settledMs = quietSince = slowSince = cupOffSince = 0;
    pumpOnSrc = src;
    pumpOnMs = src ? at : 0;
    pumpOffSrc = SRC_NONE;
    pumpOffMs = 0;
    dropErr = NAN;
    peak = 0;
    firstGram = false;
    cueOn = stoppedAfterCue = false;
    finalized = false;
    finalG = 0;
    stableG = NAN;
    ringN = ringHead = 0;
    ringNext = 0;
    cross1 = cross2 = 0;
    baseSet = false;
    vibSince = 0;
    nEvents = 0;
    ctx = {doseG, target(), doseG > 0 ? ratioSet : NAN, lag, grind10, recipe, machine,
           (uint8_t)constrain(lroundf(scale.sampleRate()), 0, 255), {0, 0}};
    event(EV_TIMER_START, src, at);
    if (src) event(EV_PUMP_ON, src, at, 0, src == SRC_INFERRED ? 50 : 80);
    if (pump) smb.sendRelayOn();
}

// The barista stopped the timer, which for a manual machine is when the pump went off.
void Brew::stopTimer(uint32_t at, uint8_t src) {
    endMs = at;
    if (pumpOffSrc != SRC_MARK) {
        pumpOffMs = at;
        pumpOffSrc = src;
        pumpOffW = lastWeight;
    }
    event(EV_TIMER_STOP, src, at, lastWeight);
    smb.sendRelayOff();
    ph = SETTLING;
    if (!dropMs) {
        finalG = millis() - pressMs < 1200 ? min(lastWeight, startW) : lastWeight;   // not the finger
        finalize(true);
    }
}

void Brew::endFlow(uint32_t at) {
    flowEndMs = at;
    if (!endMs) endMs = pumpOffSrc && pumpOffSrc != SRC_INFERRED ? pumpOffMs : at;
    event(EV_FLOW_END, SRC_INFERRED, at, lastWeight);
    if (ph != SETTLING) smb.sendRelayOff();
    ph = SETTLING;
}

void Brew::finalize(bool stable) {
    if (finalized) return;
    finalized = true;
    if (!stable) flags |= F_UNSTABLE_YIELD;
    if (!endMs) endMs = lastMs;
    event(EV_SETTLED, SRC_INFERRED, settledMs ? settledMs : lastMs, finalG, stable ? 100 : 30);
    ph = flags & F_ABORTED ? ABORTED : COMPLETE;
    finishedFlag = dropMs != 0;
    learn();
    rec.flags = flags;
    rec.pumpOnSrc = pumpOnSrc;
    rec.pumpOffSrc = pumpOffSrc;
    rec.durationMs = elapsedMs();
    rec.dropMs = dropAtMs();
    rec.pumpOnMs = pumpOnAtMs();
    rec.pumpOffMs = pumpOffAtMs();
    rec.cueMs = cueAtMs();
    rec.flowEndMs = flowEndAtMs();
    rec.settledMs = settledAtMs();
    rec.yield = finalG;
    rec.cueW = cueWeight();
    rec.cueQ = cueFlow();
    rec.pumpOffW = pumpOffWeight();
    rec.peak = peak;
    rec.avgFlow = averageFlow();
    rec.dropErr = dropErr;
    rec.firstDrop = firstDropSeconds();
    rec.ctx = ctx;
    rec.nEvents = nEvents;
    memcpy(rec.ev, ev, sizeof ev);
}

// Learn how much more lands after the cue: the barista's reaction plus the drip.
void Brew::learn() {
    if (!cueOn || !stoppedAfterCue || cueQ <= 0.3f || (flags & SPOILED)) return;
    float seen = (finalG - cueW) / cueQ;
    if (learner.add(seen)) {
        lag = learner.estimate(lag);
        flags |= F_LEARNED;
        saveLearning();
    }
}

bool Brew::justFinished() {
    bool f = finishedFlag;
    finishedFlag = false;
    return f;
}

void Brew::abort(uint16_t why) {
    if (ph == READY) return;
    if (running()) smb.sendRelayOff();
    flags |= why | F_ABORTED;
    if (ph == COMPLETE || ph == ABORTED) return;
    event(EV_ABORT, SRC_INFERRED, lastMs, why);
    if (!dropMs) {
        reset();
        return;
    }
    if (!endMs) endMs = lastMs;
    finalG = lastWeight;
    finalize(false);
}

bool Brew::lifted(bool low, uint32_t ms) {
    if (!low) {
        lowSince = 0;
        return false;
    }
    if (!lowSince) lowSince = ms ? ms : 1;
    if (ms - lowSince < 400) return false;
    lowSince = 0;
    return true;
}

void Brew::reset() {
    lowSince = 0;
    if (running()) smb.sendRelayOff();
    if (ph == SETTLING) {
        float m = lastWeight;
        if (ringN) {
            float t[RING];
            for (int i = 0; i < ringN; i++) t[i] = ring[i];
            std::sort(t, t + ringN);
            m = t[ringN / 2];
        }
        finalG = m;
        finalize(flowEndMs && ringN >= 10 && range(10) <= 0.3f);
    }
    ph = READY;
    vibSince = 0;
    cueOn = false;
    cupOffSince = 0;
    startMs = endMs = dropMs = quietSince = slowSince = 0;
    cross1 = cross2 = 0;
    baseSet = false;
}

// A stream falling about 5 cm lands at about 1 m/s and pushes on the cup with flow x 0.1 s worth of weight.
static const float IMPACT_S = 0.1f;

// What is in the cup right now during a pour: a line through the last second of unfiltered readings,
// which neither lags the flow like the filtered weight nor jumps with the pump's shaking like one reading,
// carried forward by the HX711's settling delay, less the push of the stream landing.
bool Brew::pourNow(float& w) const {
    uint32_t now = millis();
    float sx = 0, sy = 0, sxx = 0, sxy = 0;
    int n = 0;
    for (int k = 0; k < binCount; k++) {
        const Bin& b = bins[(binHead + BINS - 1 - k) % BINS];
        if (now - b.ms > 1000) break;
        float x = -(float)(now - b.ms) / 1000.0f;
        sx += x; sy += b.w; sxx += x * x; sxy += x * b.w;
        n++;
    }
    if (n < 4) return false;
    float vx = sxx - sx * sx / n;
    if (vx <= 1e-6f) return false;
    float slope = (sxy - sx * sy / n) / vx, lag = scale.sampleRate() > 0 ? 2.0f / scale.sampleRate() : 0.2f;
    w = sy / n - slope * sx / n + slope * (lag - IMPACT_S);
    return true;
}

void Brew::tare() {
    float w = lastWeight;
    // Beans in a dosing cup: a container was tared, 3-40 g went in, and nothing was lifted since.
    if (ph == READY && containerTared && w >= 3.0f && w <= 40.0f && minSinceTare >= -1.0f &&
        fabsf(flow.getFlowRate()) < 0.2f) {
        doseG = w;
        doseMs = millis() | 1;
        if (taredG >= 5.0f && taredG <= 300.0f && fabsf(taredG - dosingCupG) > 0.3f) dosingCupG = taredG;
        save();
    }
    bool pouring = recording() && dropMs && pourNow(w);
    if (recording()) {
        if (dropMs) flags |= F_TARE_DURING;
        event(EV_TARE, SRC_NONE, millis(), w);
        // The readings drop by this much at the next sample; that is not the cup coming off.
        lastWeight -= w;
        cueW -= w;
        pumpOffW -= w;
    }
    scale.cancelCalibration();
    taredG += w;
    if (taredG < 2.0f) taredG = 0;
    empty = taredG < 2.0f;
    containerTared = taredG > 3.0f;
    autoTaredG = 0;
    trackedG = 0;
    dosing = false;
    settleW = 0;
    settleMs = millis();
    if (pouring) scale.tareTo(w);
    else scale.tare();
    tareMs = millis();
    minSinceTare = 0;
    if (ph == COMPLETE || ph == ABORTED || ph == SETTLING) reset();
    baseSet = false;
    cross1 = cross2 = 0;
}

void Brew::beforeSleep() {
    smb.linkDown();   // relay off, with time for the packet to leave before the radio stops
    if (recording()) abort(F_ABORTED);
}

bool Brew::busy() const { return recording() || scale.isTaring() || scale.isCalibrating(); }

Brew::State Brew::state() const {
    switch (ph) {
    case READY: return IDLE;
    case WAITING:
    case EXTRACTING: return RUNNING;
    default: return DONE;
    }
}

float Brew::yield() const {
    switch (ph) {
    case READY: return 0;
    case COMPLETE:
    case ABORTED: return finalG;
    default: return lastWeight;
    }
}

uint32_t Brew::elapsedMs() const {
    if (ph == READY) return 0;
    uint32_t end = running() ? millis() : endMs;
    return end > startMs ? end - startMs : 0;
}

float Brew::averageFlow() const {
    if (!dropMs) return 0;
    uint32_t end = running() ? lastMs : (flowEndMs ? flowEndMs : endMs);
    if (end <= dropMs + 1000) return 0;
    return yield() * 1000.0f / (end - dropMs);
}

float Brew::firstDropSeconds() const {
    if (!pumpOnSrc || !dropMs) return NAN;
    return ((int32_t)(dropMs - pumpOnMs)) / 1000.0f;
}

// A test weight set down on the empty scale may have been tared away: put it back first.
void Brew::calibrate(float knownGrams) {
    if (recording()) return;
    if (autoTaredG > 0 && fabsf(lastWeight) < 1.0f) {
        scale.nudgeZero(-autoTaredG);
        taredG -= autoTaredG;
        autoTaredG = 0;
        empty = false;
    }
    scale.calibrate(knownGrams);
}

void Brew::publish() {
    Status s;
    s.seq = ++seq;
    s.state = state();
    s.phase = ph;
    s.flags = flags;
    s.elapsedMs = elapsedMs();
    s.weight = scale.getCurrentWeight();
    s.flow = flow.getFlowRate();
    s.jitter = scale.jitter();
    s.dose = doseG;
    s.target = target();
    s.ratio = ratio();
    s.firstDrop = firstDropSeconds();
    s.avgFlow = averageFlow() > 0 ? averageFlow() : NAN;
    s.yield = yield();
    s.lag = lag;
    s.cue = cueOn;
    s.manual = flags & F_MANUAL;
    s.overload = scale.overloaded();
    s.sensorOk = scale.sensorOk();
    s.autoStart = autoOn;
    s.autoTare = autoTareOn;
    s.zeroTrack = zeroTrackOn;
    s.pumpStart = vibOn;
    s.updating = updating;
    s.ratioSet = ratioSet;
    s.targetSet = targetSet;
    s.dosingCup = dosingCupG;
    s.pumpLevel = vibLevel;
    s.leadSpread = learner.spread();
    s.sps = scale.sampleRate();
    s.leadCount = learner.count();
    s.machine = machine;
    s.calState = scale.calState();
    s.grind10 = grind10;
    s.recipe = recipe;
    s.commandsLost = queue.dropped();
    s.gaps = scale.gaps();
    s.raw = (int32_t)scale.getRawValue();
    s.calFactor = scale.getCalibrationFactor();
    Hold h(statusLock);
    snap = s;
}
