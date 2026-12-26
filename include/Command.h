#pragma once
#include <stdint.h>
#include "Guard.h"

// A request from a pad, the web page, a Bluetooth app or the firmware itself. The main loop runs them in order.
struct Command {
    enum Type : uint8_t {
        NONE, TARE, START, START_PUMP, STOP, RESET, BUTTON, CALIBRATE, SET,
        MARK_PUMP_ON, MARK_PUMP_OFF, RELAY_ON, RELAY_OFF, ABORT, WIFI_UP, WIFI_DOWN,
    };
    enum Source : uint8_t { PAD, WEB, BLE, SYSTEM, AUTO };
    Type type = NONE;
    Source source = SYSTEM;
    uint16_t key = 0;
    uint32_t at = 0;    // millis() when it was asked for
    float value = 0;

    // Nothing may push these out of a full queue.
    bool critical() const {
        return type == STOP || type == RESET || type == RELAY_OFF || type == ABORT || type == MARK_PUMP_OFF ||
               type == WIFI_DOWN;
    }
};

class CommandQueue {
public:
    static const int N = 16;

    // False when the queue was full and this command was not kept.
    bool push(const Command& c) {
        Hold h(g);
        if (count < N) {
            q[(head + count++) % N] = c;
            return true;
        }
        if (!c.critical()) {
            lost++;
            return false;
        }
        for (int i = 0; i < count; i++) {
            if (!q[(head + i) % N].critical()) {
                for (int k = i; k < count - 1; k++) q[(head + k) % N] = q[(head + k + 1) % N];
                q[(head + count - 1) % N] = c;
                lost++;
                return true;
            }
        }
        for (int i = 0; i < count; i++)
            if (q[(head + i) % N].type == c.type) {
                merged++;
                return true;  // the same safety command is already waiting
            }
        q[(head + N - 1) % N] = c;
        lost++;
        return true;
    }

    bool pop(Command& c) {
        Hold h(g);
        if (!count) return false;
        c = q[head];
        head = (head + 1) % N;
        count--;
        return true;
    }

    uint32_t dropped() {
        Hold h(g);
        return lost;
    }
    uint32_t merges() {
        Hold h(g);
        return merged;
    }

private:
    Command q[N];
    int head = 0, count = 0;
    uint32_t lost = 0, merged = 0;
    Guard g;
};
