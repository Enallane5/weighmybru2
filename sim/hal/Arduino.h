// Host-side stand-in for the Arduino core. Time is virtual and advances the world model.
#pragma once
#include <cstdint>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdarg>
#include <cmath>
#include <string>
#include <algorithm>
#include <functional>

using std::min;
using std::max;
using std::abs;
using std::isnan;

typedef uint8_t byte;
typedef bool boolean;

#define HIGH 1
#define LOW 0
#define INPUT 0x01
#define OUTPUT 0x03
#define INPUT_PULLUP 0x05
#define INPUT_PULLDOWN 0x09
#define PROGMEM
#define F(s) (s)
#define PI 3.14159265358979f
#define pgm_read_byte(a) (*(const uint8_t*)(a))
#define pgm_read_word(a) (*(const uint16_t*)(a))
#define pgm_read_dword(a) (*(const uint32_t*)(a))
#define pgm_read_pointer(a) (*(void* const*)(a))
#define ADC_11db 3
#define IRAM_ATTR
class __FlashStringHelper;

template <typename T, typename L, typename H>
inline T constrain(T x, L lo, H hi) { return x < lo ? lo : (x > hi ? hi : x); }

unsigned long millis();
unsigned long micros();
void delay(unsigned long ms);
void delayMicroseconds(unsigned int us);
void yield();
void pinMode(uint8_t pin, uint8_t mode);
int digitalRead(uint8_t pin);
void digitalWrite(uint8_t pin, uint8_t val);
int analogRead(uint8_t pin);
uint32_t analogReadMilliVolts(uint8_t pin);
void analogSetAttenuation(int);
void analogSetPinAttenuation(uint8_t, int);
void analogReadResolution(int);
bool setCpuFrequencyMhz(uint32_t);
uint32_t getCpuFrequencyMhz();
long random(long max);
long random(long min, long max);

class String {
public:
    std::string s;
    String() {}
    String(const char* c) : s(c ? c : "") {}
    String(const std::string& x) : s(x) {}
    String(char c) : s(1, c) {}
    String(int v) : s(std::to_string(v)) {}
    String(unsigned int v) : s(std::to_string(v)) {}
    String(long v) : s(std::to_string(v)) {}
    String(unsigned long v) : s(std::to_string(v)) {}
    String(long long v) : s(std::to_string(v)) {}
    String(unsigned long long v) : s(std::to_string(v)) {}
    String(float v, int d = 2) { fmt(v, d); }
    String(double v, int d = 2) { fmt(v, d); }
    void fmt(double v, int d) { char b[48]; snprintf(b, sizeof b, "%.*f", d, v); s = b; }
    const char* c_str() const { return s.c_str(); }
    unsigned int length() const { return (unsigned)s.size(); }
    float toFloat() const { return (float)atof(s.c_str()); }
    long toInt() const { return atol(s.c_str()); }
    bool startsWith(const String& p) const { return s.rfind(p.s, 0) == 0; }
    bool endsWith(const String& p) const { return s.size() >= p.s.size() && s.compare(s.size() - p.s.size(), p.s.size(), p.s) == 0; }
    void replace(const String& a, const String& b) {
        for (size_t i = 0; !a.s.empty() && (i = s.find(a.s, i)) != std::string::npos; i += b.s.size()) s.replace(i, a.s.size(), b.s);
    }
    int indexOf(const String& p) const { auto i = s.find(p.s); return i == std::string::npos ? -1 : (int)i; }
    String substring(unsigned a, unsigned b = 0xFFFFFFFF) const { return String(s.substr(a, b == 0xFFFFFFFF ? std::string::npos : b - a)); }
    char operator[](unsigned i) const { return s[i]; }
    char charAt(unsigned i) const { return s[i]; }
    void trim() { s.erase(0, s.find_first_not_of(" \t\r\n")); s.erase(s.find_last_not_of(" \t\r\n") + 1); }
    void toLowerCase() { for (auto& c : s) c = (char)tolower(c); }
    bool isEmpty() const { return s.empty(); }
    void reserve(size_t n) { s.reserve(n); }
    String& operator+=(const String& o) { s += o.s; return *this; }
    String& operator+=(const char* o) { s += o; return *this; }
    String& operator+=(char c) { s += c; return *this; }
    bool operator==(const String& o) const { return s == o.s; }
    bool operator==(const char* o) const { return s == o; }
    bool operator!=(const String& o) const { return s != o.s; }
    bool operator!=(const char* o) const { return s != o; }
    bool operator<(const String& o) const { return s < o.s; }
    bool equals(const String& o) const { return s == o.s; }
};
inline String operator+(const String& a, const String& b) { return String(a.s + b.s); }
inline String operator+(const String& a, const char* b) { return String(a.s + b); }
inline String operator+(const char* a, const String& b) { return String(std::string(a) + b.s); }
inline String operator+(const String& a, char b) { return String(a.s + b); }

class Print {
public:
    virtual ~Print() {}
    virtual size_t write(uint8_t c) = 0;
    virtual size_t write(const uint8_t* b, size_t n) { size_t k = 0; while (n--) k += write(*b++); return k; }
    size_t write(const char* s) { return write((const uint8_t*)s, strlen(s)); }
    size_t print(const char* s) { return write(s); }
    size_t print(const String& s) { return write(s.c_str()); }
    size_t print(char c) { return write((uint8_t)c); }
    size_t print(int v) { return print(String(v)); }
    size_t print(unsigned v) { return print(String(v)); }
    size_t print(long v) { return print(String(v)); }
    size_t print(unsigned long v) { return print(String(v)); }
    size_t print(double v, int d = 2) { return print(String(v, d)); }
    template <typename T> size_t println(T v) { size_t n = print(v); return n + write("\n"); }
    size_t println(double v, int d) { return print(v, d) + write("\n"); }
    size_t println() { return write("\n"); }
    size_t printf(const char* f, ...) {
        char b[512]; va_list a; va_start(a, f); int n = vsnprintf(b, sizeof b, f, a); va_end(a);
        return write((const uint8_t*)b, n < (int)sizeof b ? n : sizeof b - 1);
    }
    virtual void flush() {}
};

class HardwareSerial : public Print {
public:
    bool quiet = true;
    void begin(unsigned long) {}
    size_t write(uint8_t c) override { if (!quiet) fputc(c, stderr); return 1; }
    using Print::write;
    int available() { return 0; }
    int read() { return -1; }
    operator bool() const { return true; }
};
extern HardwareSerial Serial;

struct EspClass {
    uint32_t getFreeHeap() { return 200000; }
    uint32_t getFreePsram() { return 2000000; }
    uint32_t getSketchSize() { return 1200000; }
    uint32_t getFreeSketchSpace() { return 1900000; }
    uint32_t getFlashChipSize() { return 4 * 1024 * 1024; }
    uint32_t getCpuFreqMHz() { return 80; }
    uint8_t getChipRevision() { return 0; }
    const char* getChipModel() { return "ESP32-S3 (sim)"; }
    const char* getSdkVersion() { return "sim"; }
    void restart();
};
extern EspClass ESP;

inline size_t strlcpy(char* d, const char* src, size_t n) {
    size_t len = strlen(src);
    if (n) { size_t k = len < n - 1 ? len : n - 1; memcpy(d, src, k); d[k] = 0; }
    return len;
}
