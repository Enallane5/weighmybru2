#pragma once
// Keeps what an update would write, so tests can check it.
#include "Arduino.h"
#include <vector>
#define UPDATE_SIZE_UNKNOWN 0xFFFFFFFF
#define U_FLASH 0
#define U_SPIFFS 100

class UpdateClass {
public:
    bool begin(size_t = UPDATE_SIZE_UNKNOWN, int cmd = U_FLASH) {
        target = cmd;
        data.clear();
        running = true;
        finished = false;
        return true;
    }
    size_t write(uint8_t* d, size_t n) {
        if (!running) return 0;
        data.insert(data.end(), d, d + n);
        return n;
    }
    bool end(bool = false) {
        finished = running && !data.empty();
        running = false;
        return finished;
    }
    void abort() { running = false; }
    bool isFinished() const { return finished; }
    bool hasError() const { return false; }
    const char* errorString() const { return "update failed"; }

    int target = U_FLASH;
    bool running = false, finished = false;
    std::vector<uint8_t> data;
};
extern UpdateClass Update;
