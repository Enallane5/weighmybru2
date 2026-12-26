#pragma once
// The trace file the firmware writes (include/Trace.h), read without the firmware's headers so the
// layout is checked from outside as well.
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

struct TraceFile {
    struct Header {
        uint32_t magic;
        uint16_t version, headerBytes;
        uint32_t time, samples, gaps, lost;
        float sps, calFactor;
        int32_t offset;
        float brewingThreshold;
        uint16_t stabilityMs;
        uint8_t medianSamples, averageSamples;
        float dose, target;
        int16_t grind10;
        uint16_t recipe;
        uint8_t machine, nEvents;
        uint16_t shotFlags;
        int32_t shotStartMs;
        char firmware[16];
    };
    struct Sample {
        uint32_t ms;
        int32_t raw;
        int16_t w100, q100;
        uint16_t jitter1000;
        uint8_t phase, flags;
    };
    struct Event {
        uint8_t type, source, quality, pad;
        int32_t ms;
        float value;
    };
    static_assert(sizeof(Header) == 80, "trace header");
    static_assert(sizeof(Sample) == 16, "trace sample");
    static_assert(sizeof(Event) == 12, "trace event");
    Header h{};
    std::vector<Sample> samples;
    std::vector<Event> events;

    // A recording cut short by a reset has no counts in its header: take what the file holds.
    bool read(const std::string& path) {
        FILE* f = fopen(path.c_str(), "rb");
        if (!f) return false;
        bool ok = fread(&h, sizeof h, 1, f) == 1 && h.magic == 0x54424D57 && h.version == 1 && h.headerBytes == sizeof h;
        if (ok) {
            fseek(f, 0, SEEK_END);
            long body = ftell(f) - (long)sizeof h;
            size_t n = h.samples ? h.samples : body / sizeof(Sample);
            fseek(f, sizeof h, SEEK_SET);
            samples.resize(n);
            ok = fread(samples.data(), sizeof(Sample), n, f) == n;
            events.resize(h.samples ? h.nEvents : 0);
            ok = ok && fread(events.data(), sizeof(Event), events.size(), f) == events.size();
        }
        fclose(f);
        return ok;
    }
};
