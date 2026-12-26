#include "Trace.h"
#include "Version.h"
#include <LittleFS.h>
#include <new>

static const uint32_t MAGIC = 0x54424D57;  // "WMBT"
const char* Trace::PATH = "/trace.bin";

static_assert(sizeof(Trace::Sample) == 16, "trace layout");
static_assert(sizeof(Trace::Header) == 80, "trace layout");

bool Trace::request(uint16_t secs, bool now) {
    if (state != OFF || wanted) return false;
    wantSeconds = constrain(secs, 10, MAX_SECONDS);
    wantNow = now;
    stopWanted = false;
    wanted = true;
    return true;
}

void Trace::arm(const Brew& brew) {
    wanted = false;
    seconds = wantSeconds;
    float sps = max(10.0f, brew.status().sps);
    size_t need = (size_t)(seconds * sps * sizeof(Sample)) + 32 * 1024;
    LittleFS.remove(PATH);
    if (LittleFS.totalBytes() - LittleFS.usedBytes() < need) { error = "Not enough room on the scale"; return; }
    ring.reset(new (std::nothrow) Sample[RING]);
    if (!ring) { error = "Not enough memory"; return; }
    head = count = 0;
    written = lost = 0;
    sawShot = false;
    shotStartMs = -1;
    nEv = 0;
    shotFlags = 0;
    error = "";
    fromNow = wantNow && !brew.recording();
    state = ARMED;
}

void Trace::cancel() {
    if (state == RECORDING) close(h.gaps);
    state = OFF;
    ring.reset();
}

void Trace::add(uint32_t ms, long raw, float w, float q, float jitter, uint8_t phase, bool shot) {
    if (state == OFF) return;
    if (state == RECORDING && count == RING) { lost++; return; }
    Sample& s = ring[(head + count) % RING];
    s.ms = ms;
    s.raw = (int32_t)raw;
    s.w100 = (int16_t)constrain(lroundf(w * 100), -32767, 32767);
    s.q100 = (int16_t)constrain(lroundf(q * 100), -32767, 32767);
    s.jitter1000 = (uint16_t)constrain(lroundf(jitter * 1000), 0, 65535);
    s.phase = phase;
    s.flags = shot ? 1 : 0;
    if (count < RING) count++;
    else head = (head + 1) % RING;   // still waiting: keep only the last two seconds
}

void Trace::start(const Brew& brew, const Setup& setup) {
    file = LittleFS.open(PATH, FILE_WRITE);
    if (!file) {
        error = "Could not write the trace";
        state = OFF;
        ring.reset();
        return;
    }
    // Before the shot, only the last second or two: the rest of a long wait is of no use.
    int keep = (int)min((float)count, setup.sps * 2);
    head = (head + count - keep) % RING;
    count = keep;
    firstMs = count ? ring[head].ms : millis();
    h = Header{};
    h.magic = MAGIC;
    h.version = 1;
    h.headerBytes = sizeof h;
    h.time = setup.unixNow;
    h.sps = setup.sps;
    h.calFactor = setup.calFactor;
    h.offset = (int32_t)setup.offset;
    h.brewingThreshold = setup.brewingThreshold;
    h.stabilityMs = setup.stabilityMs;
    h.medianSamples = setup.medianSamples;
    h.averageSamples = setup.averageSamples;
    const Brew::Context& c = brew.context();
    h.dose = c.dose;
    h.target = c.target;
    h.grind10 = c.grind10;
    h.recipe = c.recipe;
    h.machine = c.machine;
    h.shotStartMs = -1;
    strlcpy(h.firmware, WEIGHMYBRU_VERSION_STRING, sizeof h.firmware);
    gaps0 = setup.gaps;
    file.write((const uint8_t*)&h, sizeof h);
    state = RECORDING;
}

bool Trace::flush(int n) {
    while (n > 0) {
        int run = min(n, RING - head);
        for (int i = 0; i < run; i++) ring[head + i].ms -= firstMs;
        size_t bytes = run * sizeof(Sample);
        if (file.write((const uint8_t*)&ring[head], bytes) != bytes) return false;
        written += run;
        head = (head + run) % RING;
        count -= run;
        n -= run;
    }
    return true;
}

void Trace::close(uint32_t gaps) {
    bool ok = flush(count);
    h.samples = written;
    h.lost = lost;
    h.gaps = gaps - gaps0;
    h.shotStartMs = shotStartMs;
    h.shotFlags = shotFlags;
    h.nEvents = nEv;
    ok = ok && file.write((const uint8_t*)ev, nEv * sizeof(Brew::Event)) == nEv * sizeof(Brew::Event);
    ok = ok && file.seek(0) && file.write((const uint8_t*)&h, sizeof h) == sizeof h;
    file.close();
    if (!ok) {
        LittleFS.remove(PATH);
        error = "The trace could not be saved";
    }
    state = OFF;
    ring.reset();
}

void Trace::loop(const Brew& brew, const Setup& setup) {
    if (stopWanted) {
        stopWanted = false;
        wanted = false;
        cancel();
        return;
    }
    if (wanted && state == OFF) arm(brew);
    if (state == ARMED && (fromNow || brew.recording())) start(brew, setup);
    if (state != RECORDING) return;
    uint32_t now = millis();
    if (brew.recording()) {
        if (!sawShot) {
            sawShot = true;
            shotStartMs = (int32_t)(now - brew.elapsedMs() - firstMs);
        }
        int n;
        const Brew::Event* e = brew.events(n);
        nEv = (uint8_t)min(n, (int)Brew::MAX_EVENTS);
        memcpy(ev, e, nEv * sizeof(Brew::Event));
        shotFlags = brew.status().flags;
        endedMs = 0;
    } else if (sawShot && !endedMs) {
        endedMs = now ? now : 1;
    }
    if (count >= CHUNK && !flush(CHUNK)) {
        close(setup.gaps);
        error = "The trace could not be saved";
        return;
    }
    bool full = now - firstMs >= seconds * 1000u;
    bool after = endedMs && now - endedMs > 2000;   // a little of the cup coming off
    if (full || after) close(setup.gaps);
}

String Trace::statusJson() const {
    const char* s = state == RECORDING ? "recording" : state == ARMED || wanted ? "armed" : "off";
    File f = state == OFF ? LittleFS.open(PATH, FILE_READ) : File();
    size_t size = f ? f.size() : 0;
    char b[220];
    snprintf(b, sizeof b, "{\"state\":\"%s\",\"seconds\":%u,\"samples\":%lu,\"lost\":%lu,\"file\":%u,\"error\":\"%s\",\"ms\":%lu,\"first\":%lu}", s,
             seconds, (unsigned long)(written + (state == RECORDING ? count : 0)), (unsigned long)lost, (unsigned)size,
             error, (unsigned long)millis(), (unsigned long)firstMs);
    return b;
}
