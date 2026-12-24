#include "ShotLog.h"
#include "Brew.h"
#include <LittleFS.h>

static const uint32_t MAGIC = 0x53424D57;  // "WMBS"
static const char* DIR = "/shots";

String ShotLog::path(uint32_t id) {
    char p[24];
    snprintf(p, sizeof p, "%s/%05lu.bin", DIR, (unsigned long)id);
    return p;
}

void ShotLog::begin() {
    if (!LittleFS.begin(false)) return;
    if (!LittleFS.exists(DIR)) LittleFS.mkdir(DIR);
    scan();
}

void ShotLog::scan() {
    files = 0;
    firstId = UINT32_MAX;
    uint32_t last = 0;
    File dir = LittleFS.open(DIR);
    if (dir && dir.isDirectory()) {
        for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
            uint32_t id = strtoul(f.name(), nullptr, 10);
            if (!id) continue;
            files++;
            firstId = min(firstId, id);
            last = max(last, id);
        }
    }
    if (!files) firstId = 1;
    nextId = last + 1;
}

void ShotLog::setClock(uint32_t unixNow) {
    clockOffset = (int32_t)(unixNow - millis() / 1000);
    clockSet = true;
}

void ShotLog::sample(uint32_t elapsedMs, float weight, float flow) {
    if (elapsedMs < nextSampleMs && n) return;
    if (!n) nextSampleMs = 0;
    while (elapsedMs >= nextSampleMs && n < MAX_SAMPLES) {
        bool now = elapsedMs < nextSampleMs + PERIOD_MS;
        w10[n] = now ? (int16_t)constrain(lroundf(weight * 10), -32000, 32000) : 0;
        f100[n] = now ? (int16_t)constrain(lroundf(flow * 100), -32000, 32000) : 0;
        n++;
        nextSampleMs += PERIOD_MS;
    }
}

void ShotLog::finish(const Brew& brew) {
    if (!n) return;
    Header h = {};
    h.magic = MAGIC;
    h.version = 1;
    h.samples = n;
    h.time = clockSet ? clockOffset + millis() / 1000 : 0;
    h.durationMs = brew.elapsedMs();
    float drop = brew.firstDropSeconds();
    h.firstDropMs = isnan(drop) ? -1 : (int32_t)(drop * 1000);
    h.dose10 = (int16_t)lroundf(brew.dose() * 10);
    h.yield10 = (int16_t)lroundf(brew.yield() * 10);
    h.target10 = (int16_t)lroundf(brew.target() * 10);
    h.avgFlow100 = (int16_t)lroundf(brew.averageFlow() * 100);
    h.flags = (brew.manualStart() ? 1 : 0) | (brew.cue() ? 2 : 0);

    File f = LittleFS.open(path(nextId), FILE_WRITE);
    n = 0;
    if (!f) return;
    f.write((const uint8_t*)&h, sizeof h);
    f.write((const uint8_t*)w10, h.samples * sizeof(int16_t));
    f.write((const uint8_t*)f100, h.samples * sizeof(int16_t));
    f.close();
    nextId++;
    files++;
    while (files > MAX_SHOTS && firstId < nextId) {
        if (LittleFS.remove(path(firstId))) files--;
        firstId++;
    }
}

bool ShotLog::readHeader(uint32_t id, Header& h) const {
    File f = LittleFS.open(path(id), FILE_READ);
    return f && f.read((uint8_t*)&h, sizeof h) == sizeof h && h.magic == MAGIC;
}

static void appendShot(String& out, uint32_t id, const ShotLog::Header& h, bool json) {
    char line[160];
    if (json) {
        snprintf(line, sizeof line,
                 "%s{\"id\":%lu,\"time\":%lu,\"seconds\":%.1f,\"first_drop\":%s,\"dose\":%.1f,\"yield\":%.1f,"
                 "\"target\":%.1f,\"avg_flow\":%.2f,\"manual\":%s}",
                 out.length() > 1 ? "," : "", (unsigned long)id, (unsigned long)h.time, h.durationMs / 1000.0f,
                 h.firstDropMs < 0 ? "null" : String(h.firstDropMs / 1000.0f, 1).c_str(), h.dose10 / 10.0f,
                 h.yield10 / 10.0f, h.target10 / 10.0f, h.avgFlow100 / 100.0f, h.flags & 1 ? "true" : "false");
    } else {
        snprintf(line, sizeof line, "%lu,%lu,%.1f,%s,%.1f,%.1f,%.1f,%.2f\n", (unsigned long)id,
                 (unsigned long)h.time, h.durationMs / 1000.0f,
                 h.firstDropMs < 0 ? "" : String(h.firstDropMs / 1000.0f, 1).c_str(), h.dose10 / 10.0f,
                 h.yield10 / 10.0f, h.target10 / 10.0f, h.avgFlow100 / 100.0f);
    }
    out += line;
}

String ShotLog::listJson() const {
    String out = "[";
    Header h;
    for (uint32_t id = nextId - 1; id >= firstId && id > 0; id--)
        if (readHeader(id, h)) appendShot(out, id, h, true);
    out += "]";
    return out;
}

String ShotLog::summaryCsv() const {
    String out = "id,unix_time,seconds,first_drop_s,dose_g,yield_g,target_g,avg_flow_gps\n";
    Header h;
    for (uint32_t id = firstId; id < nextId; id++)
        if (readHeader(id, h)) appendShot(out, id, h, false);
    return out;
}

bool ShotLog::shotCsv(uint32_t id, String& out) const {
    File f = LittleFS.open(path(id), FILE_READ);
    Header h;
    if (!f || f.read((uint8_t*)&h, sizeof h) != sizeof h || h.magic != MAGIC) return false;
    out = "seconds,weight_g,flow_gps\n";
    out.reserve(out.length() + h.samples * 20);
    f.seek(sizeof h + h.samples * sizeof(int16_t));
    int16_t q;
    std::unique_ptr<int16_t[]> flows(new int16_t[h.samples]);
    for (int i = 0; i < h.samples && f.read((uint8_t*)&q, 2) == 2; i++) flows[i] = q;
    f.seek(sizeof h);
    char line[40];
    for (int i = 0; i < h.samples; i++) {
        int16_t w;
        if (f.read((uint8_t*)&w, 2) != 2) break;
        snprintf(line, sizeof line, "%.1f,%.1f,%.2f\n", i * PERIOD_MS / 1000.0f, w / 10.0f, flows[i] / 100.0f);
        out += line;
    }
    return true;
}

void ShotLog::loop() {
    if (pendingClear) {
        pendingClear = false;
        pendingRemove = 0;
        clear();
    }
    if (uint32_t id = pendingRemove) {
        pendingRemove = 0;
        remove(id);
    }
}

void ShotLog::remove(uint32_t id) {
    if (LittleFS.remove(path(id))) scan();
}

void ShotLog::clear() {
    for (uint32_t id = firstId; id < nextId; id++) LittleFS.remove(path(id));
    scan();
    nextId = 1;
}
