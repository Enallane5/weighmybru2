#pragma once
#include <Arduino.h>
#include <memory>

class Brew;

// The last MAX_SHOTS shots, one small file each in /shots, oldest deleted first.
// Each keeps weight and flow every 200 ms for up to two minutes (about 2.4 KB).
class ShotLog {
public:
    static const int MAX_SHOTS = 50;
    static const int PERIOD_MS = 200;
    static const int MAX_SAMPLES = 600;

    struct Header {
        uint32_t magic;
        uint16_t version, samples;
        uint32_t time;          // unix seconds, 0 if the clock was never set
        uint32_t durationMs;
        int32_t firstDropMs;    // -1 unless started by hand and drops were seen
        int16_t dose10, yield10, target10, avgFlow100;
        uint8_t flags;          // 1: started by hand, 2: stop cue shown
        uint8_t reserved[3];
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

    // Called from web handlers; the main loop does the work so files are only changed from one place.
    void requestRemove(uint32_t id) { pendingRemove = id; }
    bool requestNote(uint32_t id, const String& text);
    void requestClear() { pendingClear = true; }
    void loop();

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

    // Headers already read, so the history list doesn't open every file each time.
    struct Cached {
        uint32_t id;
        Header h;
    };
    mutable Cached cache[MAX_SHOTS] = {};

    static String path(uint32_t id);
    static String notePath(uint32_t id);
    void remove(uint32_t id);
    void clear();
    bool readHeader(uint32_t id, Header& h) const;
    void scan();
};
