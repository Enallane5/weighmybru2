#pragma once
#include <Arduino.h>
#include <FS.h>
#include "Brew.h"

// The last MAX_SHOTS shots, one small file each in /shots, oldest deleted first.
// Each keeps weight and flow every 200 ms for up to two minutes, with what the shot was made with
// and what happened in it. A file is written beside the others and renamed into place, so a power
// cut leaves either the whole shot or none of it.
class ShotLog {
public:
    static const int MAX_SHOTS = 50;
    static const int PERIOD_MS = 200;
    static const int MAX_SAMPLES = 600;
    static const int16_t MISSING = INT16_MIN;   // no reading in that 200 ms

    // The first layout, still read so older shots stay in the history.
    struct HeaderV1 {
        uint32_t magic;
        uint16_t version, samples;
        uint32_t time;
        uint32_t durationMs;
        int32_t firstDropMs;
        int16_t dose10, yield10, target10, avgFlow100;
        uint8_t flags;          // 1: started by hand, 2: stop cue shown
        uint8_t reserved[3];
    };

    struct Header {
        uint32_t magic;
        uint16_t version, headerBytes;
        uint16_t samples, periodMs;
        uint32_t time;          // unix seconds, 0 if the clock was never set
        uint32_t durationMs;
        uint32_t crc;           // of the whole file with this field zero
        uint16_t flags;         // Brew::Flag
        uint8_t pumpOnSrc, pumpOffSrc;
        int32_t dropMs, pumpOnMs, pumpOffMs, cueMs, flowEndMs, settledMs;   // after the timer start, -1 unknown
        float yield, cueW, cueQ, pumpOffW, peak, avgFlow, dropErr, firstDrop;
        float dose, target, ratio, lead;
        int16_t grind10;
        uint16_t recipe;
        uint8_t machine, sps, nEvents, reserved;
        float calFactor;
        char firmware[16];
        Brew::Event ev[Brew::MAX_EVENTS];
    };

    // What the history list shows of a shot, kept in memory once read.
    struct Entry {
        uint32_t id, time, durationMs;
        int32_t dropMs, pumpOffMs;
        uint16_t flags, recipe;
        int16_t dose10, yield10, target10, avgFlow100, grind10, firstDrop100, dropErr100;
        uint8_t version, machine;
    };

    void begin();
    void sample(uint32_t elapsedMs, float weight, float flow);
    void finish(const Brew& brew);
    void discard() { n = 0; }
    int count() const { return files; }
    uint32_t lastId() const { return nextId - 1; }
    void setClock(uint32_t unixNow);

    String listJson() const;
    String summaryCsv() const;
    bool shotCsv(uint32_t id, String& out) const;
    // Everything a version 2 file holds besides the samples; false for missing, damaged or older files.
    bool details(uint32_t id, Header& h) const;
    bool detailsJson(uint32_t id, String& out) const;
    uint32_t unixNow() const { return clockSet ? clockOffset + millis() / 1000 : 0; }

    // Called from web handlers; the main loop does the work so files are only changed from one place.
    void requestRemove(uint32_t id) { pendingRemove = id; }
    bool requestNote(uint32_t id, const String& text);
    void requestClear() { pendingClear = true; }
    void loop();

    static uint32_t crc32(uint32_t crc, const void* data, size_t len);

private:
    int16_t w10[MAX_SAMPLES], f100[MAX_SAMPLES];
    int n = 0;
    uint32_t nextSampleMs = 0;
    int files = 0;
    uint32_t firstId = 1, nextId = 1;
    int32_t clockOffset = 0;
    bool clockSet = false;

    volatile uint32_t pendingRemove = 0;
    volatile bool pendingClear = false;

    // A note is a small text file beside the shot; which shots have one is kept here.
    static const int NOTE_MAX = 120;
    uint64_t noteBits = 0;
    volatile uint32_t pendingNoteId = 0;
    char pendingNote[NOTE_MAX + 1] = {};
    bool hasNote(uint32_t id) const { return noteBits >> (id % 64) & 1; }
    void setNoteBit(uint32_t id, bool on);
    void writeNote(uint32_t id, const char* text);
    String readNote(uint32_t id) const;

    mutable Entry cache[MAX_SHOTS] = {};

    static String path(uint32_t id);
    static String notePath(uint32_t id);
    void remove(uint32_t id);
    void dropOldest();
    void clear();
    bool readEntry(uint32_t id, Entry& e) const;
    bool readV2(File& f, Header& h) const;
    void scan();
};
