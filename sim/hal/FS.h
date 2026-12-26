#pragma once
#include "Arduino.h"
#include <cstdio>
#include <memory>
#define FILE_READ "r"
#define FILE_WRITE "w"
#define FILE_APPEND "a"
namespace fs {
std::string sim_fs_root();
class File : public Print {
public:
    File() {}
    File(FILE* f, std::string path, bool dir) : _f(f, [](FILE* p) { if (p) fclose(p); }), _path(path), _dir(dir) {}
    operator bool() const { return _f != nullptr || _dir; }
    size_t write(uint8_t c) override { return _f && fputc(c, _f.get()) != EOF; }
    size_t write(const uint8_t* b, size_t n) override { return _f ? fwrite(b, 1, n, _f.get()) : 0; }
    size_t read(uint8_t* b, size_t n) { return _f ? fread(b, 1, n, _f.get()) : 0; }
    int read() { return _f ? fgetc(_f.get()) : -1; }
    String readString() { String s; for (int c; (c = read()) >= 0;) s += (char)c; return s; }
    int available() { if (!_f) return 0; long p = ftell(_f.get()); fseek(_f.get(), 0, SEEK_END); long e = ftell(_f.get()); fseek(_f.get(), p, SEEK_SET); return (int)(e - p); }
    size_t size() { if (!_f) return 0; long p = ftell(_f.get()); fseek(_f.get(), 0, SEEK_END); long e = ftell(_f.get()); fseek(_f.get(), p, SEEK_SET); return (size_t)e; }
    bool seek(uint32_t p) { return _f && fseek(_f.get(), p, SEEK_SET) == 0; }
    void close() { _f.reset(); }
    bool isDirectory() const { return _dir; }
    const char* name() const { auto i = _path.find_last_of('/'); return _path.c_str() + (i == std::string::npos ? 0 : i + 1); }
    const char* path() const { return _path.c_str(); }
    File openNextFile();
private:
    std::shared_ptr<FILE> _f; std::string _path; bool _dir = false; size_t _iter = 0;
};
class FS {
public:
    bool begin(bool = false) { return true; }
    void end() {}
    File open(const char* path, const char* mode = FILE_READ, bool create = false);
    File open(const String& p, const char* m = FILE_READ) { return open(p.c_str(), m); }
    bool exists(const char* path);
    bool exists(const String& p) { return exists(p.c_str()); }
    bool remove(const char* path);
    bool remove(const String& p) { return remove(p.c_str()); }
    bool mkdir(const char* path);
    bool rename(const char* from, const char* to);
    bool rename(const String& a, const String& b) { return rename(a.c_str(), b.c_str()); }
    size_t totalBytes() { return 960 * 1024; }
    size_t usedBytes() { return 400 * 1024; }
};
}
using fs::File;
