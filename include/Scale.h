#ifndef SCALE_H
#define SCALE_H

#include <HX711.h>
#include <Preferences.h>

class Scale {
public:
    Scale(uint8_t dataPin, uint8_t clockPin, float calibrationFactor);
    bool begin();  // Returns true if successful, false if HX711 fails

    // Reads the HX711 if it has a new sample. Call as often as possible from the main loop.
    bool update();
    float getWeight();
    float getCurrentWeight() const { return currentWeight; }
    uint32_t sampleTime() const { return lastSampleMs; }
    float sampleRate() const { return intervalMs > 0 ? 1000.0f / intervalMs : 0; }
    bool fastRate() const { return intervalMs > 0 && intervalMs < 40; }
    float jitter() const { return sqrtf(jitterSq); }  // g rms of the unfiltered readings, about the last half second
    float shake() const { return sqrtf(shakeSq); }    // the same with each reading capped at twice the shake level
    void setShakeLevel(float g) { shakeLevel = g; }
    // How far the readings trail the platform: the HX711's own filter plus ours.
    uint32_t latencyMs() const {
        int n = currentFilterState == BREWING ? scaled(medianSamples) : scaled(averageSamples);
        return (uint32_t)(intervalMs * (2.0f + (n - 1) * 0.5f));
    }

    float rawGrams() const { return lastGrams; }  // the latest reading before any filtering
    long rawCounts() const { return lastRaw; }    // the same straight from the HX711
    long zeroCounts() const { return (long)offset; }
    uint32_t gaps() const { return gapCount; }     // readings that came late enough to have missed some
    uint32_t lastGapMs() const { return lastGap; }
    bool sensorOk() const { return isConnected && lastSampleMs && millis() - lastSampleMs < 1000; }

    // Tare and calibration run over the next readings instead of blocking. Main loop only.
    enum CalState : uint8_t { CAL_NONE, CAL_RUNNING, CAL_DONE, CAL_UNSTEADY, CAL_BAD_WEIGHT, CAL_CANCELLED, CAL_NO_SENSOR };
    void tare();
    void nudgeZero(float grams);  // move the zero by a hair, for drift
    void tare(uint8_t) { tare(); }
    void tareTo(float grams);  // zero on this reading instead of the latest one, e.g. a line through a pour
    bool isTaring() const { return tareLeft > 0 || tarePending; }
    void calibrate(float knownGrams);
    bool isCalibrating() const { return calLeft > 0 || calPending > 0; }
    void cancelCalibration();
    uint8_t calState() const { return cal; }

    void set_scale(float factor);
    long getRawValue();
    void saveCalibration();
    void loadCalibration();
    float getCalibrationFactor() const { return calibrationFactor; }
    bool isHX711Connected() const { return isConnected; }

    void setBrewingThreshold(float threshold);
    void setStabilityTimeout(unsigned long timeout);
    void setMedianSamples(int samples);
    void setAverageSamples(int samples);
    float getBrewingThreshold() const { return brewingThreshold; }
    unsigned long getStabilityTimeout() const { return stabilityTimeout; }
    int getMedianSamples() const { return medianSamples; }
    int getAverageSamples() const { return averageSamples; }
    String getFilterState() const;
    bool overloaded() const;
    void saveFilterSettings();
    void loadFilterSettings();

    void setFlowRatePtr(class FlowRate* flowRatePtr);

private:
    HX711 hx711;
    Preferences preferences;
    uint8_t dataPin;
    uint8_t clockPin;
    float calibrationFactor = 0.0f;
    float currentWeight = 0.0f;
    bool isConnected = false;
    class FlowRate* flowRatePtr = nullptr;

    double offset = 0, zeroRaw = 0;  // zeroRaw: the empty platform at power-on
    long lastRaw = 0;
    uint32_t lastSampleMs = 0;
    float intervalMs = 0;
    float prevG[2] = {NAN, NAN}, prevB[2] = {NAN, NAN}, blockSum = 0;
    int blockN = 0;
    float jitterSq = 0, shakeSq = 0, shakeLevel = 0.03f;

    static const int MAX_SAMPLES = 16;
    float readings[MAX_SAMPLES];
    int readingIndex = 0;
    bool samplesInitialized = false;

    enum FilterState { STABLE, BREWING, TRANSITIONING };
    FilterState currentFilterState = STABLE;
    unsigned long lastBrewingActivity = 0;

    float brewingThreshold = 0.15f;
    unsigned long stabilityTimeout = 2000;
    int medianSamples = 3;
    int averageSamples = 2;

    float lastGrams = 0;
    uint32_t gapCount = 0, lastGap = 0;

    bool tarePending = false;
    float tareGiven = NAN;
    int tareLeft = 0, tareN = 0;
    double tareSum = 0;
    long tareMin = 0, tareMax = 0;
    float calPending = 0;
    float calGrams = 0;
    int calLeft = 0, calN = 0;
    double calSum = 0;
    long calMin = 0, calMax = 0;
    uint8_t cal = CAL_NONE;

    float toGrams(long raw) const { return (float)((raw - offset) / calibrationFactor); }
    void filter(float grams, uint32_t now);
    void startTare();
    void stepTare(long raw);
    void stepCalibration(long raw);
    void shiftReadings(float grams);
    int scaled(int samples) const;
    float medianFilter(int samples);
    float averageFilter(int samples);
    void initializeSamples(float initialValue);
};

#endif
