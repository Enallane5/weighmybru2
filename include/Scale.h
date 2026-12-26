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

    // Tare and calibration run over the next readings instead of blocking.
    // Both may be requested from any task; the work happens in update().
    void tare();
    void nudgeZero(float grams);  // move the zero by a hair, for drift
    void tare(uint8_t) { tare(); }
    bool isTaring() const { return tareLeft > 0 || tarePending; }
    void calibrate(float knownGrams);
    bool isCalibrating() const { return calLeft > 0 || calPending > 0; }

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
    float prevG[2] = {NAN, NAN};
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

    volatile bool tarePending = false;
    int tareLeft = 0;
    double tareSum = 0;
    long tareMin = 0, tareMax = 0;
    volatile float calPending = 0;
    float calGrams = 0;
    int calLeft = 0;
    double calSum = 0;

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
