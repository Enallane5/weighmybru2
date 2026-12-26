// Runs the firmware's own web handlers for sim/live.py: requests come in on stdin,
// replies and event-stream messages go out on stdout as JSON lines.
#include <ESPAsyncWebServer.h>
#include <iostream>
#include <memory>
#include <sstream>

bool sim_web_live = false;
static AsyncWebServer* theServer;

AsyncWebServer::AsyncWebServer(uint16_t) { theServer = this; }

static void jsonString(std::ostream& o, const std::string& s) {
    o << '"';
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') o << '\\' << c;
        else if (c == '\n') o << "\\n";
        else if (c == '\r') o << "\\r";
        else if (c == '\t') o << "\\t";
        else if (c < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); o << b; }
        else o << c;
    }
    o << '"';
}

static void emit(const char* event, const char* message) {
    if (!sim_web_live) return;
    std::ostringstream o;
    o << "{\"sse\":";
    jsonString(o, event ? event : "message");
    o << ",\"data\":";
    jsonString(o, message);
    o << "}\n";
    std::cout << o.str() << std::flush;
}

bool AsyncEventSourceClient::send(const char* m, const char* e, uint32_t, uint32_t) { emit(e, m); return true; }
int AsyncEventSource::send(const char* m, const char* e, uint32_t, uint32_t) { if (clients) emit(e, m); return clients ? 1 : 0; }

void sim_events_clients(size_t n) {
    if (!theServer) return;
    static AsyncEventSourceClient client;
    for (auto* s : theServer->sources) {
        bool joined = n > s->clients;
        s->clients = n;
        if (joined && s->connectCb) s->connectCb(&client);
    }
}

static std::string decode(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '+') o += ' ';
        else if (s[i] == '%' && i + 2 < s.size()) { o += (char)std::stoi(s.substr(i + 1, 2), nullptr, 16); i += 2; }
        else o += s[i];
    }
    return o;
}

static void parse(const std::string& qs, bool post, std::vector<AsyncWebParameter>& out) {
    std::istringstream in(qs);
    std::string kv;
    while (std::getline(in, kv, '&')) {
        if (kv.empty()) continue;
        size_t eq = kv.find('=');
        std::string k = decode(kv.substr(0, eq)), v = eq == std::string::npos ? "" : decode(kv.substr(eq + 1));
        out.emplace_back(String(k.c_str()), String(v.c_str()), post);
    }
}

bool sim_http(const std::string& method, const std::string& path, const std::string& query, const std::string& body,
              AsyncWebServerResponse& out) {
    if (!theServer) return false;
    AsyncWebServerRequest req;
    req.path = String(path.c_str());
    req.verb = method == "POST" ? HTTP_POST : method == "DELETE" ? HTTP_DELETE : method == "PUT" ? HTTP_PUT : HTTP_GET;
    parse(query, false, req.params);
    if (req.verb != HTTP_GET) parse(body, true, req.params);
    for (auto& r : theServer->routes) {
        std::string uri = r.uri.c_str();
        if (!(r.method & req.verb)) continue;
        if (path == uri || path.rfind(uri + "/", 0) == 0) {
            r.fn(&req);
            out = req.reply;
            return req.answered;
        }
    }
    if (path.rfind("/api/", 0) != 0) return false;  // a page or file: live.py serves it from data/
    if (theServer->notFound) theServer->notFound(&req);
    out = req.reply;
    return req.answered;
}

bool sim_http_upload(const std::string& path, const std::string& query, const std::vector<uint8_t>& file,
                     AsyncWebServerResponse& out, size_t stopAt) {
    if (!theServer) return false;
    static std::vector<std::unique_ptr<AsyncWebServerRequest>> open;   // requests left hanging
    for (auto& r : theServer->routes) {
        if (std::string(r.uri.c_str()) != path || !r.upload) continue;
        auto req = std::make_unique<AsyncWebServerRequest>();
        req->path = String(path.c_str());
        req->verb = HTTP_POST;
        req->length = file.size();
        parse(query, false, req->params);
        std::vector<uint8_t> buf(file);
        const size_t piece = 1436;
        for (size_t i = 0; i < buf.size() && i < stopAt; i += piece) {
            size_t n = std::min(piece, buf.size() - i);
            r.upload(req.get(), "file.bin", i, buf.data() + i, n, i + n == buf.size());
        }
        if (stopAt < buf.size()) {
            open.push_back(std::move(req));
            return true;
        }
        r.fn(req.get());
        out = req->reply;
        return req->answered;
    }
    return false;
}

void sim_http_line(const std::string& line) {
    std::istringstream in(line);
    std::string cmd, id, method, path, query, body;
    in >> cmd >> id >> method >> path >> query >> body;
    if (query == "-") query.clear();
    if (body == "-") body.clear();
    AsyncWebServerResponse r;
    bool handled = sim_http(method, path, query, body, r);
    std::ostringstream o;
    o << "{\"http\":" << id << ",\"handled\":" << (handled ? 1 : 0) << ",\"code\":" << r.code << ",\"file\":" << (r.file ? 1 : 0)
      << ",\"type\":";
    jsonString(o, r.type.c_str());
    o << ",\"headers\":{";
    for (size_t i = 0; i < r.headers.size(); i++) {
        if (i) o << ',';
        jsonString(o, r.headers[i].first.c_str());
        o << ':';
        jsonString(o, r.headers[i].second.c_str());
    }
    o << "},\"body\":";
    jsonString(o, r.body.c_str());
    o << "}\n";
    std::cout << o.str() << std::flush;
}
