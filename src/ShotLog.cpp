#include "ShotLog.h"
#include "Version.h"
#include <LittleFS.h>
#include <new>

static const uint32_t MAGIC = 0x53424D57;  // "WMBS"
static const char* DIR = "/shots";
static const char* TMP = "/shots/tmp";
static const char* NOTES = "/notes";
static const size_t SPARE = 16 * 1024;     // left free for settings and notes

static_assert(sizeof(ShotLog::HeaderV1) == 32, "the first layout is on people's scales");
static_assert(sizeof(Brew::Event) == 12, "events are part of the file layout");
static_assert(sizeof(ShotLog::Header) == 128 + 12 * Brew::MAX_EVENTS, "file layout changed");

uint32_t ShotLog::crc32(uint32_t crc, const void* data, size_t len) {
    const uint8_t* p = (const uint8_t*)data;
    crc = ~crc;
    while (len--) {
        crc ^= *p++;
        for (int k = 0; k < 8; k++) crc = crc >> 1 ^ (0xEDB88320u & (0u - (crc & 1)));
    }
    return ~crc;
}

String ShotLog::path(uint32_t id) {
    char p[24];
    snprintf(p, sizeof p, "%s/%05lu.bin", DIR, (unsigned long)id);
    return p;
}

String ShotLog::notePath(uint32_t id) {
    char p[24];
    snprintf(p, sizeof p, "%s/%05lu.txt", NOTES, (unsigned long)id);
    return p;
}

void ShotLog::begin() {
    if (!LittleFS.begin(false)) return;
    if (!LittleFS.exists(DIR)) LittleFS.mkdir(DIR);
    if (!LittleFS.exists(NOTES)) LittleFS.mkdir(NOTES);
    if (LittleFS.exists(TMP)) LittleFS.remove(TMP);   // a save cut off by a power loss
    for (Entry& c : cache) c.id = 0;
    noteBits = 0;
    scan();
    File dir = LittleFS.open(NOTES);
    if (dir && dir.isDirectory())
        for (File f = dir.openNextFile(); f; f = dir.openNextFile())
            if (uint32_t id = strtoul(f.name(), nullptr, 10)) setNoteBit(id, true);
}

void ShotLog::setNoteBit(uint32_t id, bool on) {
    uint64_t bit = 1ULL << (id % 64);
    noteBits = on ? noteBits | bit : noteBits & ~bit;
}

bool ShotLog::requestNote(uint32_t id, const String& text) {
    if (pendingNoteId || id < firstId || id >= nextId) return false;
    strlcpy(pendingNote, text.c_str(), sizeof pendingNote);
    pendingNoteId = id;
    return true;
}

void ShotLog::writeNote(uint32_t id, const char* text) {
    if (!*text) {
        if (!hasNote(id) || !LittleFS.remove(notePath(id))) return;
        // The bit is shared by every 64th shot; keep it if another of them still has a note.
        bool other = false;
        uint32_t a = id % 64;
        while (a < firstId) a += 64;
        for (; a < nextId && !other; a += 64) other = a != id && LittleFS.exists(notePath(a));
        setNoteBit(id, other);
        return;
    }
    File f = LittleFS.open(notePath(id), FILE_WRITE);
    if (!f) return;
    f.print(text);
    f.close();
    setNoteBit(id, true);
}

String ShotLog::readNote(uint32_t id) const {
    if (!hasNote(id)) return "";
    File f = LittleFS.open(notePath(id), FILE_READ);
    return f ? f.readString() : "";
}

void ShotLog::scan() {
    files = 0;
    firstId = UINT32_MAX;
    uint32_t last = 0;
    File dir = LittleFS.open(DIR);
    if (dir && dir.isDirectory()) {
        for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
            char* end;
            uint32_t id = strtoul(f.name(), &end, 10);
            if (!id || strcmp(end, ".bin")) continue;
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

static int16_t q16(float v) {
    return isfinite(v) ? (int16_t)constrain(lroundf(v), -32000L, 32000L) : ShotLog::MISSING;
}

void ShotLog::sample(uint32_t elapsedMs, float weight, float flow) {
    if (!n) nextSampleMs = 0;
    if (elapsedMs < nextSampleMs) return;
    while (elapsedMs >= nextSampleMs && n < MAX_SAMPLES) {
        bool now = elapsedMs < nextSampleMs + PERIOD_MS;
        w10[n] = now ? q16(weight * 10) : MISSING;
        f100[n] = now ? q16(flow * 100) : MISSING;
        n++;
        nextSampleMs += PERIOD_MS;
    }
}

static int16_t hundredths(float s) { return isfinite(s) ? (int16_t)constrain(lroundf(s * 100), -32000L, 32000L) : INT16_MIN; }

void ShotLog::finish(const Brew& brew) {
    if (!n) return;
    const Brew::Summary& s = brew.summary();
    Header h = {};
    h.magic = MAGIC;
    h.version = 2;
    h.headerBytes = sizeof h;
    h.samples = n;
    h.periodMs = PERIOD_MS;
    h.time = clockSet ? clockOffset + millis() / 1000 : 0;
    h.durationMs = s.durationMs;
    h.flags = s.flags;
    h.pumpOnSrc = s.pumpOnSrc;
    h.pumpOffSrc = s.pumpOffSrc;
    h.dropMs = s.dropMs;
    h.pumpOnMs = s.pumpOnMs;
    h.pumpOffMs = s.pumpOffMs;
    h.cueMs = s.cueMs;
    h.flowEndMs = s.flowEndMs;
    h.settledMs = s.settledMs;
    h.yield = s.yield;
    h.cueW = s.cueW;
    h.cueQ = s.cueQ;
    h.pumpOffW = s.pumpOffW;
    h.peak = s.peak;
    h.avgFlow = s.avgFlow;
    h.dropErr = s.dropErr;
    h.firstDrop = s.firstDrop;
    h.dose = s.ctx.dose;
    h.target = s.ctx.target;
    h.ratio = s.ctx.ratio;
    h.lead = s.ctx.lead;
    h.grind10 = s.ctx.grind10;
    h.recipe = s.ctx.recipe;
    h.machine = s.ctx.machine;
    h.sps = s.ctx.sps;
    h.nEvents = min<int>(s.nEvents, Brew::MAX_EVENTS);
    memcpy(h.ev, s.ev, h.nEvents * sizeof(Brew::Event));
    h.calFactor = brew.status().calFactor;
    strlcpy(h.firmware, WEIGHMYBRU_VERSION_STRING, sizeof h.firmware);
    size_t part = n * sizeof(int16_t);
    h.crc = crc32(crc32(crc32(0, &h, sizeof h), w10, part), f100, part);
    n = 0;

    while (files >= MAX_SHOTS) dropOldest();
    while (files && LittleFS.totalBytes() - LittleFS.usedBytes() < sizeof h + 2 * part + SPARE) dropOldest();
    File f = LittleFS.open(TMP, FILE_WRITE);
    if (!f) return;
    bool ok = f.write((const uint8_t*)&h, sizeof h) == sizeof h && f.write((const uint8_t*)w10, part) == part &&
              f.write((const uint8_t*)f100, part) == part;
    f.close();
    if (!ok || !LittleFS.rename(TMP, path(nextId))) {
            LittleFS.remove(TMP);
        return;
    }
    writeNote(nextId, "");  // a note left by an earlier shot with the same number
    Entry& e = cache[nextId % MAX_SHOTS];
    e = {};
    e.id = nextId;
    e.version = 2;
    e.time = h.time;
    e.durationMs = h.durationMs;
    e.dropMs = h.dropMs;
    e.pumpOffMs = h.pumpOffMs;
    e.flags = h.flags;
    e.recipe = h.recipe;
    e.machine = h.machine;
    e.dose10 = q16(h.dose * 10);
    e.yield10 = q16(h.yield * 10);
    e.target10 = q16(h.target * 10);
    e.avgFlow100 = q16(h.avgFlow * 100);
    e.grind10 = h.grind10;
    e.firstDrop100 = hundredths(h.firstDrop);
    e.dropErr100 = hundredths(h.dropErr);
    nextId++;
    files++;
}

void ShotLog::dropOldest() {
    while (firstId < nextId) {
        uint32_t id = firstId++;
        if (cache[id % MAX_SHOTS].id == id) cache[id % MAX_SHOTS].id = 0;
        writeNote(id, "");
        if (LittleFS.remove(path(id))) {
            files--;
            return;
        }
    }
    files = 0;
}

bool ShotLog::readV2(File& f, Header& h) const {
    f.seek(0);
    if (f.read((uint8_t*)&h, sizeof h) != sizeof h || h.magic != MAGIC || h.version != 2 ||
        h.headerBytes != sizeof h || h.samples > MAX_SAMPLES || h.nEvents > Brew::MAX_EVENTS ||
        f.size() != sizeof h + 4u * h.samples)
        return false;
    uint32_t want = h.crc;
    h.crc = 0;
    uint32_t crc = crc32(0, &h, sizeof h);
    h.crc = want;
    uint8_t buf[128];
    for (size_t left = 4u * h.samples; left;) {
        size_t k = min(left, sizeof buf);
        if (f.read(buf, k) != k) return false;
        crc = crc32(crc, buf, k);
        left -= k;
    }
    return crc == want;
}

static bool readV1(File& f, ShotLog::HeaderV1& h) {
    f.seek(0);
    return f.read((uint8_t*)&h, sizeof h) == sizeof h && h.magic == MAGIC && h.version == 1 &&
           h.samples <= ShotLog::MAX_SAMPLES && f.size() == sizeof h + 4u * h.samples;
}

static uint16_t versionOf(File& f) {
    uint32_t head[2] = {};
    f.seek(0);
    if (f.read((uint8_t*)head, sizeof head) != sizeof head || head[0] != MAGIC) return 0;
    return head[1] & 0xFFFF;
}

bool ShotLog::readEntry(uint32_t id, Entry& e) const {
    Entry& c = cache[id % MAX_SHOTS];
    if (c.id == id) {
        e = c;
        return true;
    }
    File f = LittleFS.open(path(id), FILE_READ);
    if (!f) return false;
    e = {};
    e.id = id;
    e.version = versionOf(f);
    if (e.version == 1) {
        HeaderV1 h;
        if (!readV1(f, h)) return false;
        e.time = h.time;
        e.durationMs = h.durationMs;
        e.dropMs = e.pumpOffMs = -1;
        e.flags = (h.flags & 1 ? Brew::F_MANUAL : 0) | (h.flags & 2 ? Brew::F_CUE : 0);
        e.dose10 = h.dose10;
        e.yield10 = h.yield10;
        e.target10 = h.target10;
        e.avgFlow100 = h.avgFlow100;
        e.grind10 = -1;
        e.firstDrop100 = h.firstDropMs < 0 ? INT16_MIN : (int16_t)min<int32_t>(h.firstDropMs / 10, 32000);
        e.dropErr100 = INT16_MIN;
    } else if (e.version == 2) {
        Header h;
        if (!readV2(f, h)) return false;
        e.time = h.time;
        e.durationMs = h.durationMs;
        e.dropMs = h.dropMs;
        e.pumpOffMs = h.pumpOffMs;
        e.flags = h.flags;
        e.recipe = h.recipe;
        e.machine = h.machine;
        e.dose10 = q16(h.dose * 10);
        e.yield10 = q16(h.yield * 10);
        e.target10 = q16(h.target * 10);
        e.avgFlow100 = q16(h.avgFlow * 100);
        e.grind10 = h.grind10;
        e.firstDrop100 = hundredths(h.firstDrop);
        e.dropErr100 = hundredths(h.dropErr);
    } else {
        return false;
    }
    c = e;
    return true;
}

bool ShotLog::details(uint32_t id, Header& h) const {
    File f = LittleFS.open(path(id), FILE_READ);
    return f && readV2(f, h);
}

static void appendQuoted(String& out, const String& s, bool json) {
    out += '"';
    for (unsigned i = 0; i < s.length(); i++) {
        char c = s[i];
        if (c == '"') out += json ? "\\\"" : "\"\"";
        else if (json && c == '\\') out += "\\\\";
        else if ((uint8_t)c < 0x20) out += ' ';
        else out += c;
    }
    out += '"';
}

// "null" in JSON or an empty CSV field when the value is unknown.
static const char* num(char* buf, size_t len, int32_t v, float scale, int decimals, bool json) {
    if (v == INT16_MIN) return json ? "null" : "";
    snprintf(buf, len, "%.*f", decimals, v / scale);
    return buf;
}

static void appendShot(String& out, const ShotLog::Entry& e, bool json, const String& note) {
    char line[260], b1[12], b2[12], b3[12];
    const char* fd = num(b1, sizeof b1, e.firstDrop100, 100, 1, json);
    const char* de = num(b2, sizeof b2, e.dropErr100, 100, 2, json);
    const char* gr = num(b3, sizeof b3, e.grind10 >= 0 ? e.grind10 : INT16_MIN, 10, 1, json);
    if (json) {
        snprintf(line, sizeof line,
                 "%s{\"id\":%lu,\"v\":%u,\"time\":%lu,\"seconds\":%.1f,\"first_drop\":%s,\"drop_err\":%s,"
                 "\"dose\":%.1f,\"yield\":%.1f,\"target\":%.1f,\"avg_flow\":%.2f,\"manual\":%s,\"flags\":%u,"
                 "\"grind\":%s,\"recipe\":%u,\"machine\":%u",
                 out.length() > 1 ? "," : "", (unsigned long)e.id, e.version, (unsigned long)e.time,
                 e.durationMs / 1000.0f, fd, de, e.dose10 / 10.0f, e.yield10 / 10.0f, e.target10 / 10.0f,
                 e.avgFlow100 / 100.0f, e.flags & Brew::F_MANUAL ? "true" : "false", e.flags, gr, e.recipe,
                 e.machine);
    } else {
        snprintf(line, sizeof line, "%lu,%lu,%.1f,%s,%.1f,%.1f,%.1f,%.2f,%s,%u,", (unsigned long)e.id,
                 (unsigned long)e.time, e.durationMs / 1000.0f, fd, e.dose10 / 10.0f, e.yield10 / 10.0f,
                 e.target10 / 10.0f, e.avgFlow100 / 100.0f, gr, e.flags);
    }
    out += line;
    if (json && note.length()) {
        out += ",\"note\":";
        appendQuoted(out, note, true);
    } else if (!json && note.length()) {
        appendQuoted(out, note, false);
    }
    out += json ? "}" : "\n";
}

static void appendField(String& out, const char* name, float v, int decimals) {
    char b[40];
    if (isnan(v)) snprintf(b, sizeof b, ",\"%s\":null", name);
    else snprintf(b, sizeof b, ",\"%s\":%.*f", name, decimals, v);
    out += b;
}

static void appendMs(String& out, const char* name, int32_t ms) {
    appendField(out, name, ms < 0 ? NAN : ms / 1000.0f, 2);
}

// Times are seconds after the timer start; events are [type, source, quality, seconds, value].
bool ShotLog::detailsJson(uint32_t id, String& out) const {
    Header h;
    if (!details(id, h)) return false;
    char b[96];
    snprintf(b, sizeof b, "{\"id\":%lu,\"v\":%u,\"time\":%lu,\"flags\":%u,\"pump_on_src\":%u,\"pump_off_src\":%u",
             (unsigned long)id, h.version, (unsigned long)h.time, h.flags, h.pumpOnSrc, h.pumpOffSrc);
    out = b;
    appendField(out, "seconds", h.durationMs / 1000.0f, 2);
    appendField(out, "period", h.periodMs / 1000.0f, 3);
    appendMs(out, "drop", h.dropMs);
    appendMs(out, "pump_on", h.pumpOnMs);
    appendMs(out, "pump_off", h.pumpOffMs);
    appendMs(out, "cue", h.cueMs);
    appendMs(out, "flow_end", h.flowEndMs);
    appendMs(out, "settled", h.settledMs);
    appendField(out, "yield", h.yield, 2);
    appendField(out, "cue_w", h.cueW, 2);
    appendField(out, "cue_flow", h.cueQ, 2);
    appendField(out, "pump_off_w", h.pumpOffW, 2);
    appendField(out, "peak_flow", h.peak, 2);
    appendField(out, "avg_flow", h.avgFlow, 2);
    appendField(out, "first_drop", h.firstDrop, 2);
    appendField(out, "drop_err", h.dropErr, 2);
    appendField(out, "dose", h.dose > 0 ? h.dose : NAN, 1);
    appendField(out, "target", h.target > 0 ? h.target : NAN, 1);
    appendField(out, "ratio", h.ratio, 2);
    appendField(out, "lead", h.lead, 2);
    appendField(out, "grind", h.grind10 >= 0 ? h.grind10 / 10.0f : NAN, 1);
    appendField(out, "cal", h.calFactor, 2);
    snprintf(b, sizeof b, ",\"recipe\":%u,\"machine\":%u,\"sps\":%u,\"firmware\":", h.recipe, h.machine, h.sps);
    out += b;
    char fw[sizeof h.firmware + 1] = {0};
    memcpy(fw, h.firmware, sizeof h.firmware);
    appendQuoted(out, fw, true);
    out += ",\"events\":[";
    for (int i = 0; i < h.nEvents && i < Brew::MAX_EVENTS; i++) {
        const Brew::Event& e = h.ev[i];
        if (isnan(e.value)) snprintf(b, sizeof b, "%s[%u,%u,%u,%.2f,null]", i ? "," : "", e.type, e.source, e.quality, e.ms / 1000.0f);
        else snprintf(b, sizeof b, "%s[%u,%u,%u,%.2f,%.2f]", i ? "," : "", e.type, e.source, e.quality, e.ms / 1000.0f, e.value);
        out += b;
    }
    out += "]}";
    return true;
}

String ShotLog::listJson() const {
    String out = "[";
    Entry e;
    for (uint32_t id = nextId - 1; id >= firstId && id > 0; id--)
        if (readEntry(id, e)) appendShot(out, e, true, readNote(id));
    out += "]";
    return out;
}

String ShotLog::summaryCsv() const {
    String out = "id,unix_time,seconds,first_drop_s,dose_g,yield_g,target_g,avg_flow_gps,grind,flags,note\n";
    Entry e;
    for (uint32_t id = firstId; id < nextId; id++)
        if (readEntry(id, e)) appendShot(out, e, false, readNote(id));
    return out;
}

bool ShotLog::shotCsv(uint32_t id, String& out) const {
    File f = LittleFS.open(path(id), FILE_READ);
    if (!f) return false;
    size_t offset;
    int samples;
    if (versionOf(f) == 1) {
        HeaderV1 h;
        if (!readV1(f, h)) return false;
        offset = sizeof h;
        samples = h.samples;
    } else {
        Header h;
        if (!readV2(f, h)) return false;
        offset = sizeof h;
        samples = h.samples;
    }
    std::unique_ptr<int16_t[]> v(new (std::nothrow) int16_t[2 * samples + 1]);
    if (!v || !f.seek(offset) || f.read((uint8_t*)v.get(), 4u * samples) != 4u * samples) return false;
    out = "seconds,weight_g,flow_gps\n";
    out.reserve(out.length() + samples * 20);
    char line[40];
    for (int i = 0; i < samples; i++) {
        int16_t w = v[i], q = v[samples + i];
        int k = snprintf(line, sizeof line, "%.1f,", i * PERIOD_MS / 1000.0f);
        if (w != MISSING) k += snprintf(line + k, sizeof line - k, "%.1f", w / 10.0f);
        line[k++] = ',';
        line[k] = 0;
        if (q != MISSING) snprintf(line + k, sizeof line - k, "%.2f", q / 100.0f);
        out += line;
        out += '\n';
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
    if (uint32_t id = pendingNoteId) {
        writeNote(id, pendingNote);
        pendingNoteId = 0;
    }
}

void ShotLog::remove(uint32_t id) {
    if (cache[id % MAX_SHOTS].id == id) cache[id % MAX_SHOTS].id = 0;
    writeNote(id, "");
    if (LittleFS.remove(path(id))) scan();
}

void ShotLog::clear() {
    for (uint32_t id = firstId; id < nextId; id++) {
        LittleFS.remove(path(id));
        writeNote(id, "");
    }
    for (Entry& c : cache) c.id = 0;
    scan();
    nextId = 1;
}
