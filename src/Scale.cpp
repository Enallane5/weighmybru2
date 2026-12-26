#include "Scale.h"
#include "FlowRate.h"
#include <climits>

Scale::Scale(uint8_t dataPin, uint8_t clockPin, float calibrationFactor)
    : dataPin(dataPin), clockPin(clockPin), calibrationFactor(calibrationFactor) {
    for (int i = 0; i < MAX_SAMPLES; i++) readings[i] = 0.0f;
}

bool Scale::begin() {
    preferences.begin("scale", false);
    float saved = preferences.getFloat("calib", calibrationFactor);
    if (isfinite(saved) && fabsf(saved) > 1.0f) calibrationFactor = saved;
    loadFilterSettings();

    // Pick a brewing threshold from the calibration factor unless the user has set one.
    if (!preferences.isKey("brew_thresh")) {
        float f = fabsf(calibrationFactor);
        if (f < 1000) brewingThreshold = 0.25f;       // 3 kg, 1 mV/V cells
        else if (f < 2500) brewingThreshold = 0.15f;
        else brewingThreshold = 0.1f;                                // 500 g, 2 mV/V cells
        saveFilterSettings();
    }
    preferences.end();

    hx711.begin(dataPin, clockPin);
    unsigned long start = millis();
    while (millis() - start < 3000) {
        if (hx711.is_ready() && hx711.read() != 0) {  // reads 0 when nothing is connected
            isConnected = true;
            break;
        }
        delay(10);
    }
    if (!isConnected) {
        Serial.printf("HX711 not responding on DT=%d SCK=%d\n", dataPin, clockPin);
        return false;
    }

    double sum = 0;
    uint32_t t0 = millis();
    for (int i = 0; i < 10; i++) sum += hx711.read();
    offset = zeroRaw = sum / 10;
    intervalMs = (millis() - t0) / 10.0f;
    Serial.printf("HX711 ready, %.0f samples/s\n", sampleRate());
    return true;
}

bool Scale::update() {
    if (!isConnected) return false;
    if (tarePending) startTare();
    if (calPending > 0 && !tareLeft) {
        calGrams = calPending;
        calPending = 0;
        calSum = 0;
        calMin = LONG_MAX;
        calMax = LONG_MIN;
        calN = calLeft = fastRate() ? 40 : 10;
        cal = CAL_RUNNING;
    }
    if (!hx711.is_ready()) return false;

    long raw = hx711.read();
    uint32_t now = millis();
    if (lastSampleMs) {
        float dt = now - lastSampleMs;
        if (intervalMs > 0 && dt > max(2.5f * intervalMs, 60.0f)) {
            gapCount++;
            lastGap = (uint32_t)dt;
            prevG[0] = prevG[1] = prevB[0] = prevB[1] = NAN;   // readings either side of a gap are not neighbours
            blockSum = 0;
            blockN = 0;
        }
        if (dt < 500) intervalMs += (dt - intervalMs) * 0.1f;
    }
    lastSampleMs = now;
    lastRaw = raw;

    if (tareLeft > 0) stepTare(raw);
    if (calLeft > 0) stepCalibration(raw);
    float g = toGrams(raw);
    lastGrams = g;
    // Second difference: steady flow cancels, and white noise of rms s gives 6 s^2.
    float d2 = g - 2 * prevG[0] + prevG[1];
    if (fabsf(d2) < 2.0f) {
        float a = min(1.0f, 2 * intervalMs / 1000.0f), e = d2 * d2 / 6;
        jitterSq += (e - jitterSq) * a;
    }
    prevG[1] = prevG[0];
    prevG[0] = g;
    // The pump shakes the platform a few times a second, which neighbouring readings at 80 a second barely
    // see, so the shake works on means of about 100 ms of readings; at 10 a second that is every reading.
    int per = intervalMs > 0 ? max(1, (int)lroundf(100.0f / intervalMs)) : 1;
    blockSum += g;
    if (++blockN >= per) {
        float b = blockSum / blockN, d = b - 2 * prevB[0] + prevB[1];
        if (fabsf(d) < 2.0f) {
            float a = min(1.0f, 2 * blockN * intervalMs / 1000.0f), e = d * d / 6;
            // Capped so a knock fades within a second instead of reading as a running pump.
            shakeSq += (min(e, 4 * shakeLevel * shakeLevel) - shakeSq) * a;
        }
        prevB[1] = prevB[0];
        prevB[0] = b;
        blockSum = 0;
        blockN = 0;
    }
    filter(g, now);
    return true;
}

float Scale::getWeight() {
    update();
    return currentWeight;
}

void Scale::tare() {
    if (isConnected) tarePending = true;
}

void Scale::tareTo(float grams) {
    if (!isConnected) return;
    tareGiven = grams;
    tarePending = true;
}

// The load cell is rated 500 g, and a pinned HX711 means far past it.
bool Scale::overloaded() const {
    return isConnected && (labs(lastRaw) >= 8300000 || fabs((lastRaw - zeroRaw) / calibrationFactor) > 500.0);
}

void Scale::nudgeZero(float grams) {
    offset += (double)grams * calibrationFactor;
    shiftReadings(-grams);
}

void Scale::calibrate(float knownGrams) {
    if (!isConnected) cal = CAL_NO_SENSOR;
    else if (!(knownGrams >= 1.0f && knownGrams <= 2000.0f)) cal = CAL_BAD_WEIGHT;
    else calPending = knownGrams;
}

void Scale::cancelCalibration() {
    if (calLeft > 0 || calPending > 0) cal = CAL_CANCELLED;
    calLeft = 0;
    calPending = 0;
}

// Zero on the current reading straight away, then refine over ~0.5 s if nothing is moving.
void Scale::startTare() {
    tarePending = false;
    // Given a better zero than the shown weight, zero on it but move the shown weight down by what it
    // showed, so a tare mid-pour starts from 0 and climbs instead of dipping below it while the filter catches up.
    float w = isfinite(tareGiven) ? tareGiven : currentWeight;
    tareGiven = NAN;
    offset += (double)w * calibrationFactor;
    shiftReadings(-currentWeight);
    tareN = tareLeft = fastRate() ? 32 : 5;
    tareSum = 0;
    tareMin = LONG_MAX;
    tareMax = LONG_MIN;
}

void Scale::stepTare(long raw) {
    tareSum += raw;
    tareMin = min(tareMin, raw);
    tareMax = max(tareMax, raw);
    if (--tareLeft > 0) return;
    if ((tareMax - tareMin) / fabsf(calibrationFactor) < 0.08f) {
        double refined = tareSum / tareN;
        float correction = (float)((refined - offset) / calibrationFactor);
        offset = refined;
        shiftReadings(-correction);
    }
}

// The weight must hold still while it is read and give a factor a real load cell could have.
void Scale::stepCalibration(long raw) {
    calSum += raw;
    calMin = min(calMin, raw);
    calMax = max(calMax, raw);
    if (--calLeft > 0) return;
    double counts = calSum / calN - offset;
    float factor = (float)(counts / calGrams);
    if (!isfinite(factor) || fabsf(factor) < 50.0f || fabsf(factor) > 1e6f) {
        cal = CAL_BAD_WEIGHT;
        return;
    }
    if ((calMax - calMin) / fabsf(factor) > 0.2f + 0.002f * calGrams) {
        cal = CAL_UNSTEADY;
        return;
    }
    set_scale(factor);
    initializeSamples(toGrams(raw));
    currentWeight = toGrams(raw);
    cal = CAL_DONE;
    Serial.printf("Calibrated: factor %.3f\n", factor);
}

void Scale::shiftReadings(float grams) {
    for (int i = 0; i < MAX_SAMPLES; i++) readings[i] += grams;
    prevG[0] += grams;
    prevG[1] += grams;
    prevB[0] += grams;
    prevB[1] += grams;
    blockSum += grams * blockN;
    currentWeight += grams;
    if (flowRatePtr) flowRatePtr->shift(grams);
}

int Scale::scaled(int samples) const {
    int n = fastRate() ? samples * 4 : samples;
    return constrain(n, 1, MAX_SAMPLES);
}

void Scale::filter(float grams, uint32_t now) {
    if (!samplesInitialized) {
        initializeSamples(grams);
        currentWeight = grams;
        currentFilterState = STABLE;
        return;
    }
    readings[readingIndex] = grams;
    readingIndex = (readingIndex + 1) % MAX_SAMPLES;

    float change = fabsf(grams - currentWeight);
    bool active = change > brewingThreshold;
    switch (currentFilterState) {
    case STABLE:
        if (active) { currentFilterState = BREWING; lastBrewingActivity = now; }
        break;
    case BREWING:
        if (active) lastBrewingActivity = now;
        else if (now - lastBrewingActivity > stabilityTimeout) currentFilterState = TRANSITIONING;
        break;
    case TRANSITIONING:
        if (active) { currentFilterState = BREWING; lastBrewingActivity = now; }
        else if (now - lastBrewingActivity > stabilityTimeout * 2) currentFilterState = STABLE;
        break;
    }

    float filtered = currentFilterState == BREWING ? medianFilter(scaled(medianSamples))
                                                   : averageFilter(scaled(averageSamples));

    // A cup going on or off should show straight away, not after the filter catches up.
    if (change > 5.0f) {
        filtered = grams;
        initializeSamples(grams);
        if (currentFilterState == STABLE) { currentFilterState = BREWING; lastBrewingActivity = now; }
    }
    currentWeight = filtered;
}

void Scale::set_scale(float factor) {
    if (calibrationFactor != factor && factor != 0) {
        calibrationFactor = factor;
        saveCalibration();
    }
}

long Scale::getRawValue() {
    return isConnected ? (long)(lastRaw - offset) : 0;
}

void Scale::saveCalibration() {
    preferences.begin("scale", false);
    preferences.putFloat("calib", calibrationFactor);
    preferences.end();
}

void Scale::loadCalibration() {
    preferences.begin("scale", true);
    float saved = preferences.getFloat("calib", calibrationFactor);
    if (isfinite(saved) && fabsf(saved) > 1.0f) calibrationFactor = saved;
    preferences.end();
}

void Scale::initializeSamples(float initialValue) {
    for (int i = 0; i < MAX_SAMPLES; i++) readings[i] = initialValue;
    samplesInitialized = true;
}

float Scale::medianFilter(int samples) {
    float temp[MAX_SAMPLES];
    for (int i = 0; i < samples; i++) temp[i] = readings[(readingIndex - 1 - i + MAX_SAMPLES) % MAX_SAMPLES];
    for (int i = 1; i < samples; i++) {
        float v = temp[i];
        int j = i - 1;
        while (j >= 0 && temp[j] > v) { temp[j + 1] = temp[j]; j--; }
        temp[j + 1] = v;
    }
    return samples % 2 ? temp[samples / 2] : 0.5f * (temp[samples / 2 - 1] + temp[samples / 2]);
}

float Scale::averageFilter(int samples) {
    float sum = 0;
    for (int i = 0; i < samples; i++) sum += readings[(readingIndex - 1 - i + MAX_SAMPLES) % MAX_SAMPLES];
    return sum / samples;
}

void Scale::setBrewingThreshold(float threshold) {
    if (threshold >= 0.05f && threshold <= 1.0f) { brewingThreshold = threshold; saveFilterSettings(); }
}

void Scale::setStabilityTimeout(unsigned long timeout) {
    if (timeout >= 500 && timeout <= 10000) { stabilityTimeout = timeout; saveFilterSettings(); }
}

void Scale::setMedianSamples(int samples) {
    if (samples >= 1 && samples <= 10) { medianSamples = samples; saveFilterSettings(); }
}

void Scale::setAverageSamples(int samples) {
    if (samples >= 1 && samples <= 10) { averageSamples = samples; saveFilterSettings(); }
}

void Scale::saveFilterSettings() {
    preferences.begin("scale", false);
    preferences.putFloat("brew_thresh", brewingThreshold);
    preferences.putULong("stab_timeout", stabilityTimeout);
    preferences.putInt("median_samples", medianSamples);
    preferences.putInt("avg_samples", averageSamples);
    preferences.end();
}

void Scale::loadFilterSettings() {
    float t = preferences.getFloat("brew_thresh", 0.15f);
    unsigned long st = preferences.getULong("stab_timeout", 2000);
    int m = preferences.getInt("median_samples", 3), a = preferences.getInt("avg_samples", 2);
    brewingThreshold = t >= 0.05f && t <= 1.0f ? t : 0.15f;
    stabilityTimeout = st >= 500 && st <= 10000 ? st : 2000;
    medianSamples = m >= 1 && m <= 10 ? m : 3;
    averageSamples = a >= 1 && a <= 10 ? a : 2;
}

void Scale::setFlowRatePtr(FlowRate* p) {
    flowRatePtr = p;
}

String Scale::getFilterState() const {
    switch (currentFilterState) {
    case STABLE: return "STABLE";
    case BREWING: return "BREWING";
    case TRANSITIONING: return "TRANSITIONING";
    }
    return "UNKNOWN";
}
