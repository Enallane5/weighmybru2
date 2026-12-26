#pragma once
// Just enough of ESPAsyncWebServer for the firmware's WebServer.cpp to run in the
// simulator. Requests arrive from sim/live.py and are answered synchronously.
#include "Arduino.h"
#include "FS.h"
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

enum WebRequestMethod { HTTP_GET = 1, HTTP_POST = 2, HTTP_DELETE = 4, HTTP_PUT = 8, HTTP_ANY = 255 };

class AsyncWebParameter {
public:
    AsyncWebParameter(const String& n, const String& v, bool post) : _name(n), _value(v), _post(post) {}
    const String& name() const { return _name; }
    const String& value() const { return _value; }
    bool isPost() const { return _post; }
private:
    String _name, _value;
    bool _post;
};

class AsyncWebServerResponse {
public:
    int code = 500;
    String type, body;
    bool file = false;
    std::vector<std::pair<String, String>> headers;
    void addHeader(const String& k, const String& v) { headers.push_back({k, v}); }
};

class AsyncWebServerRequest {
public:
    String path;
    int verb = HTTP_GET;
    std::vector<AsyncWebParameter> params;
    AsyncWebServerResponse reply, pending;
    bool answered = false;
    size_t length = 0;

    const String& url() const { return path; }
    size_t contentLength() const { return length; }
    int method() const { return verb; }
    bool hasParam(const String& n, bool post = false, bool = false) const { return getParam(n, post) != nullptr; }
    const AsyncWebParameter* getParam(const String& n, bool post = false, bool = false) const {
        for (auto& p : params)
            if (p.name() == n && p.isPost() == post) return &p;
        return nullptr;
    }
    void send(int code, const String& type = String(), const String& body = String()) {
        reply.code = code;
        reply.type = type;
        reply.body = body;
        answered = true;
    }
    void send(fs::FS&, const String& file, const String& type = String(), bool = false) {
        reply.code = 200;
        reply.type = type;
        reply.body = file;
        reply.file = true;
        answered = true;
    }
    void redirect(const char* to) {
        reply = AsyncWebServerResponse();
        reply.code = 302;
        reply.addHeader("Location", to);
        answered = true;
    }
    AsyncWebServerResponse* beginResponse(int code, const String& type, const String& body) {
        pending = AsyncWebServerResponse();
        pending.code = code;
        pending.type = type;
        pending.body = body;
        return &pending;
    }
    void send(AsyncWebServerResponse* r) {
        reply = *r;
        answered = true;
    }
};

typedef std::function<void(AsyncWebServerRequest*)> ArRequestHandlerFunction;
typedef std::function<void(AsyncWebServerRequest*, const String&, size_t, uint8_t*, size_t, bool)> ArUploadHandlerFunction;

class AsyncWebHandler {
public:
    virtual ~AsyncWebHandler() {}
};

class AsyncStaticWebHandler {
public:
    AsyncStaticWebHandler& setDefaultFile(const char*) { return *this; }
    AsyncStaticWebHandler& setCacheControl(const char*) { return *this; }
};

class AsyncEventSourceClient {
public:
    bool send(const char* message, const char* event = nullptr, uint32_t id = 0, uint32_t reconnect = 0);
    bool send(const String& m, const char* e, uint32_t id = 0, uint32_t r = 0) { return send(m.c_str(), e, id, r); }
};

typedef std::function<void(AsyncEventSourceClient*)> ArEventHandlerFunction;

class AsyncEventSource : public AsyncWebHandler {
public:
    explicit AsyncEventSource(const char*) {}
    void onConnect(ArEventHandlerFunction cb) { connectCb = cb; }
    int send(const char* message, const char* event = nullptr, uint32_t id = 0, uint32_t reconnect = 0);
    int send(const String& m, const char* e, uint32_t id = 0, uint32_t r = 0) { return send(m.c_str(), e, id, r); }
    size_t count() const { return clients; }
    size_t avgPacketsWaiting() const { return 0; }
    void close() {}

    size_t clients = 0;
    ArEventHandlerFunction connectCb;
};

class AsyncWebServer {
public:
    explicit AsyncWebServer(uint16_t);
    struct Route {
        String uri;
        int method;
        ArRequestHandlerFunction fn;
        ArUploadHandlerFunction upload;
    };
    std::vector<Route> routes;
    ArRequestHandlerFunction notFound;
    std::vector<AsyncEventSource*> sources;
    AsyncStaticWebHandler statics;

    void on(const char* uri, int method, ArRequestHandlerFunction fn) { routes.push_back({uri, method, fn, nullptr}); }
    void on(const char* uri, int method, ArRequestHandlerFunction fn, ArUploadHandlerFunction up) { routes.push_back({uri, method, fn, up}); }
    AsyncStaticWebHandler& serveStatic(const char*, fs::FS&, const char*, const char* = nullptr) { return statics; }
    void onNotFound(ArRequestHandlerFunction fn) { notFound = fn; }
    void addHandler(AsyncEventSource* s) { sources.push_back(s); }
    void addHandler(AsyncWebHandler*) {}
    void begin() {}
    void end() {}
};

// Simulator side.
bool sim_http(const std::string& method, const std::string& path, const std::string& query, const std::string& body,
              AsyncWebServerResponse& out);
void sim_events_clients(size_t n);
// A file posted to path, delivered to the upload handler in TCP-sized pieces.
// stopAt: send only that many bytes and leave the request open, as a browser that went away.
bool sim_http_upload(const std::string& path, const std::string& query, const std::vector<uint8_t>& file,
                     AsyncWebServerResponse& out, size_t stopAt = SIZE_MAX);
