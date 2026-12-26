# Simulator

The firmware in `src/` compiled for a PC against a model of the scale, the machine and the person using it.

    python sim/simtest.py               all tests at 10 and 80 readings a second
    python sim/simtest.py --holdout     on seeds nothing was tuned on
    python sim/metrics_check.py         shot measurements against the true pour
    node sim/metrics_test.js            shot measurements on hand-built shots
    node sim/dialin_test.js             shot comparison, grinder model, taste advice, scale checks
    node sim/physics_test.js            pump curve, resistance index, stream impact, shake detector
    python sim/vib_check.py             the vibration start tuned on some recordings, judged on others
    python sim/replay.py trace.bin      a recording from a real scale, through the firmware
    python sim/live.py                  the virtual bench in a browser

## Real and replaced

Compiled as they are: every file in `src/` except `BluetoothScale.cpp`, and the Adafruit GFX drawing code.
The live bench serves the pages in `data/` as they are.

Replaced (`sim/hal`, `sim/stubs`):

- HX711, load cell and platform: a model with noise, the HX711's settling, platform ringing, pump vibration and drift, or a recorded trace
- Touch pads, battery, deep sleep: driven by the tests
- SSD1306 and I2C: frames are captured and timed; the I2C bus never fails
- WiFi, ESP-NOW, mDNS: a state model with no radio; ESP-NOW start-up can be made to fail, packets are never lost
- ESPAsyncWebServer: requests are handed to the real handlers in turn, on one thread
- LittleFS: files in a folder on the PC; it always reports 560 KB free of 960 KB, and has none of the flash's timing or wear
- Preferences, OTA (`Update`, rollback): in-memory stand-ins
- FreeRTOS critical sections (`Guard.h`): a `std::mutex`
- NimBLE: not built; `BluetoothScale` is a stub

## What a pass does not show

Everything runs on one thread, so a pass says nothing about races between the web task and the main loop.
The espresso model is simple: a pass shows the firmware handles the shots it is shown, not that
its readings of a real puck are right. Those need the hardware checks.

## Hardware checks

On the assembled scale, before trusting what the simulator showed:

- Calibrate, then read known weights up and down on Checks: error, repeatability, hysteresis
- Noise and drift recording on Checks, with the machine off and with the pump running nearby
- Settling: put a weight on halfway through a recording and read the settle time
- Pads: tap and hold timings (400 ms status, 1.2 s sleep, 5 s WiFi) feel right through the case
- Sleep: the HX711 stays powered down (no current draw) and wakes on the pad
- Shots: first drop, auto start, stop cue and drip on real pours; record a few with Sensor recording and replay them here
- Sensor recording at 80 readings a second: no lost readings
- Vibration start: tune on Checks with the Gaggia on the counter; check on fresh recordings before turning it on
- Free flow and the pump curve: a few runs to see how far the real pump is from the Ulka E5 nominal curve
- Falling-stream estimate against a timed water pour
- Saving: companion data and shots survive a power cut during a save; a WiFi update rolls back if the new firmware does not start
- Grinder model: the suggestions against real Encore ESP shots once there are three settings tried
