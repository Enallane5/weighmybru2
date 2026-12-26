#pragma once
#include "Arduino.h"
#include <map>
#include <vector>

class Preferences {
public:
    using Blob = std::vector<uint8_t>;
    static std::map<std::string, std::map<std::string, Blob>>& store();
    bool begin(const char* ns, bool readOnly = false) { _ns = ns; _ro = readOnly; _open = true; return true; }
    void end() { _open = false; }
    bool isKey(const char* k) { auto& m = store()[_ns]; return m.count(k) > 0; }
    bool remove(const char* k) { return store()[_ns].erase(k) > 0; }
    bool clear() { store()[_ns].clear(); return true; }
    template <typename T> size_t putT(const char* k, T v) { if (_ro) return 0; Blob b(sizeof(T)); memcpy(b.data(), &v, sizeof(T)); store()[_ns][k] = b; return sizeof(T); }
    template <typename T> T getT(const char* k, T d) { auto& m = store()[_ns]; auto i = m.find(k); if (i == m.end() || i->second.size() != sizeof(T)) return d; T v; memcpy(&v, i->second.data(), sizeof(T)); return v; }
    size_t putFloat(const char* k, float v) { return putT(k, v); }
    float getFloat(const char* k, float d = 0) { return getT(k, d); }
    size_t putInt(const char* k, int32_t v) { return putT(k, v); }
    int32_t getInt(const char* k, int32_t d = 0) { return getT(k, d); }
    size_t putUInt(const char* k, uint32_t v) { return putT(k, v); }
    uint32_t getUInt(const char* k, uint32_t d = 0) { return getT(k, d); }
    size_t putULong(const char* k, uint32_t v) { return putT(k, v); }
    uint32_t getULong(const char* k, uint32_t d = 0) { return getT(k, d); }
    size_t putShort(const char* k, int16_t v) { return putT(k, v); }
    int16_t getShort(const char* k, int16_t d = 0) { return getT(k, d); }
    size_t putUShort(const char* k, uint16_t v) { return putT(k, v); }
    uint16_t getUShort(const char* k, uint16_t d = 0) { return getT(k, d); }
    size_t putUChar(const char* k, uint8_t v) { return putT(k, v); }
    uint8_t getUChar(const char* k, uint8_t d = 0) { return getT(k, d); }
    size_t putBool(const char* k, bool v) { return putT<uint8_t>(k, v); }
    bool getBool(const char* k, bool d = false) { return getT<uint8_t>(k, d) != 0; }
    size_t putString(const char* k, const String& v) { if (_ro) return 0; store()[_ns][k] = Blob(v.s.begin(), v.s.end()); return v.length(); }
    String getString(const char* k, const String& d = String()) { auto& m = store()[_ns]; auto i = m.find(k); return i == m.end() ? d : String(std::string(i->second.begin(), i->second.end())); }
    size_t putBytes(const char* k, const void* p, size_t n) { if (_ro) return 0; store()[_ns][k] = Blob((const uint8_t*)p, (const uint8_t*)p + n); return n; }
    size_t getBytes(const char* k, void* p, size_t n) { auto& m = store()[_ns]; auto i = m.find(k); if (i == m.end()) return 0; size_t c = std::min(n, i->second.size()); memcpy(p, i->second.data(), c); return c; }
    size_t getBytesLength(const char* k) { auto& m = store()[_ns]; auto i = m.find(k); return i == m.end() ? 0 : i->second.size(); }
private:
    std::string _ns; bool _ro = false, _open = false;
};
