#pragma once
#include <cstdint>
#include <vector>
#include <random>

// Physical model of the scale, the cup and the espresso machine.
// Time is in seconds; masses in grams.
struct ShotProfile {
    double fill = 6.0;      // pump on -> first drops
    double peak = 2.0;      // g/s once flow is established
    double ramp = 1.5;      // s, time constant of the flow ramp
    double slope = 0.012;   // fractional flow increase per second (puck erosion)
    double dripTau = 0.9;   // s, flow decay after the pump stops
};

struct World {
    double t = 0;
    std::mt19937 rng{1};

    // HX711 and load cell
    int sps = 10;
    double calib = 4195.7;          // counts per gram (matches firmware default)
    double rawOffset = 84213;       // counts with an empty platform
    double noise10 = 0.012;         // g rms electronic noise at 10 SPS
    double noise80 = 0.035;         // g rms electronic noise at 80 SPS
    double driftPerMin = 0.0;       // g/min creep
    double vibSigma = 0.10;         // g, low-frequency pump vibration while the pump runs
    double mainsAmp = 0.3;          // g, 50 Hz pump ripple
    bool hx711Present = true;
    // A recorded trace in place of the load cell: raw counts at seconds after replayT0.
    std::vector<std::pair<double, long>> replay;
    size_t replayPos = 0;
    double replayT0 = 0;

    double batteryV = 3.95;
    bool batteryWired = true;       // false: nothing on the battery pin (USB only)
    int batteryPinMode = 0;
    bool radioStarted = false;      // Bluetooth or WiFi has been switched on
    bool wifiStarted = false;
    bool espNowUp = false;
    int espNowInitFails = 0;        // the next n esp_now_init calls fail
    int espNowInits = 0;
    int espNowSendsWifiOff = 0;     // sends tried after WiFi went off, which the real driver refuses
    double smbLoss = 0;             // chance a packet to the relay box is lost
    bool bleConnected = false;

    // things on the platform
    double cup = 0;
    double liquid = 0;
    double extra = 0;               // fingers, bumps, beans in a dosing cup
    double flow = 0;                // g/s currently landing in the cup
    double pourRate = 0;            // g/s of a manual pour (kettle, drips)

    // machine
    bool machineSwitch = false;     // brew switch on the machine
    bool smbPresent = false;        // a StopMyBru box is wired into the pump circuit
    bool relay = false;
    bool pumpOn() const { return machineSwitch && (!smbPresent || relay); }
    ShotProfile shot;
    double pumpStart = -1, pumpStop = -1, firstDrop = -1, flowEnd = -1;
    double flowAtStop = 0;

    // touch pads (pin -> pressed until time)
    double padUntil[16] = {};

    // OLED
    std::vector<uint8_t> frame = std::vector<uint8_t>(512);
    unsigned long framePushes = 0;   // screen updates, whole or partial
    unsigned long oledBytes = 0;     // bytes sent to the screen
    int contrast = 0x8F;
    bool oledOn = true, oledPump = true;
    bool asleep = false;
    bool inverted = false;

    // ESP-NOW log as seen by the relay box
    std::vector<std::pair<double, uint8_t>> smbRx;
    float smbSetpoint = 36.0f;

    double truth() const { return cup + liquid + extra; }
    void reset(unsigned seed);
    void advance(double dt);
    void stepMs();

    // HX711 conversion state
    std::vector<double> win;   // last 400 ms of platform force, 1 kHz
    size_t winPos = 0;
    double nextConv = 0;
    bool ready = false;
    long sample = 0;
    unsigned long conversions = 0, taken = 0;
    double vib = 0, drift = 0;
    double lastStep = 0;
};

extern World W;
