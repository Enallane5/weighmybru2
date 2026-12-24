#include "Brew.h"
#include "Scale.h"
#include "FlowRate.h"
#include "SmbComms.h"

Brew::Brew(Scale& scale, FlowRate& flow, SmbComms& smb) : scale(scale), flow(flow), smb(smb) {}

void Brew::begin() {}

void Brew::loop() {
    uint8_t r = pending.exchange(0);
    if (!r) return;
    uint32_t now = millis();
    if (r & REQ_TARE) tare();
    if (r & REQ_RESET) reset();
    if (r & (REQ_START | REQ_START_PUMP)) {
        if (st != RUNNING) start(r & REQ_START_PUMP, now);
    }
    if (r & REQ_STOP) {
        if (st == RUNNING) stop(now);
        else smb.sendRelayOff();
    }
    if (r & REQ_BUTTON) {
        if (st == IDLE) start(true, now);
        else if (st == RUNNING) stop(now);
        else reset();
    }
}

void Brew::onReading(float weight, float q, uint32_t ms) {
    if (st != RUNNING) return;
    if (!flowMs && q > 0.3f) { flowMs = ms; flowWeight = weight; }
    lastMs = ms;
    lastWeight = weight;
}

float Brew::averageFlow() const {
    if (!flowMs || lastMs - flowMs < 1000) return 0;
    return (lastWeight - flowWeight) * 1000.0f / (lastMs - flowMs);
}

void Brew::start(bool pump, uint32_t at) {
    st = RUNNING;
    startMs = at;
    endMs = 0;
    flowMs = 0;
    if (pump) smb.sendRelayOn();
}

void Brew::stop(uint32_t at) {
    st = DONE;
    endMs = at;
    smb.sendRelayOff();
}

void Brew::reset() {
    if (st == RUNNING) smb.sendRelayOff();
    st = IDLE;
    startMs = endMs = 0;
}

void Brew::tare() {
    scale.tare();
    if (st != RUNNING) reset();
}

void Brew::beforeSleep() {
    smb.sendRelayOff();
    if (st == RUNNING) stop(millis());
}

uint32_t Brew::elapsedMs() const {
    if (st == IDLE) return 0;
    return (st == RUNNING ? millis() : endMs) - startMs;
}
