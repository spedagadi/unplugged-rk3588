#include "http_api.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cctype>
#include <chrono>
#include <fcntl.h>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "config_store.h"
#include "router.h"
#include "schema_dump.h"
#include "wifi.h"
#include "netcheck.h"
#include "display_modes.h"

namespace {

double now_ms() {
    using namespace std::chrono;
    return (double)duration_cast<microseconds>(
               steady_clock::now().time_since_epoch())
               .count() /
           1000.0;
}

// Run a fixed command and collect its stdout. Only used with literal command
// strings (timezone listing, the validated set-timezone wrapper), never with
// client input pasted in.
std::string run_cmd(const char *cmd, int *status) {
    if (status) *status = -1;
    FILE *p = popen(cmd, "r");
    if (!p) return std::string();
    std::string out;
    char buf[1024];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, p)) > 0) {
        if (out.size() > (1u << 20)) break;
        out.append(buf, n);
    }
    const int rc = pclose(p);
    if (status) *status = WIFEXITED(rc) ? WEXITSTATUS(rc) : -1;
    return out;
}

// --- network sources ------------------------------------------------------
// One line per source:  type|name|query-string
//
// Type is the integration (smb now; nfs, plex later). The fields a type needs
// travel as the same percent-encoded query string the page already sends, so
// adding an integration is a manifest entry plus a branch in the root helper —
// not a new table, parser or storage format. '|' and newlines are refused in
// the raw query, which is what keeps a line a line.
struct Source {
    std::string type, name, params;   // params: raw query (percent-encoded)
    int ro = 1;
};

struct SourceType {
    const char *id;
    bool enabled;
};

// The types the box can actually apply today. The page reads the full manifest
// (labels, fields, what is planned) from /source_types.json, so the form grows
// without a rebuild; this list is the yes/no for the apply path.
bool source_type_enabled(const std::string &t) {
    static const SourceType types[] = {
        {"smb", true},
        {"nfs", true},
        {"plex", true},
    };
    for (const auto &x : types)
        if (t == x.id) return x.enabled;
    return false;
}

std::string sources_path() {
    const char *home = getenv("HOME");
    return std::string(home && *home ? home : "/home/pi") +
           "/.unplugged/sources.conf";
}

std::vector<Source> read_sources() {
    std::vector<Source> v;
    FILE *f = fopen(sources_path().c_str(), "r");
    if (!f) return v;
    char line[4096];
    while (fgets(line, sizeof line, f)) {
        std::string s(line);
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
        if (s.empty()) continue;
        const size_t b1 = s.find('|');
        if (b1 == std::string::npos) continue;
        const size_t b2 = s.find('|', b1 + 1);
        if (b2 == std::string::npos) continue;
        Source x;
        x.type = s.substr(0, b1);
        x.name = s.substr(b1 + 1, b2 - b1 - 1);
        x.params = s.substr(b2 + 1);
        if (x.type.empty() || x.name.empty()) continue;
        v.push_back(x);
    }
    fclose(f);
    return v;
}

bool write_sources(const std::vector<Source> &v) {
    const std::string path = sources_path();
    const std::string tmp = path + ".tmp";
    const int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return false;
    FILE *f = fdopen(fd, "w");
    if (!f) { close(fd); return false; }
    for (const auto &s : v)
        fprintf(f, "%s|%s|%s\n", s.type.c_str(), s.name.c_str(),
                s.params.c_str());
    fclose(f);
    return rename(tmp.c_str(), path.c_str()) == 0;
}

// Is /mnt/<name> actually mounted? mountinfo is the authority; the space
// escaping in it does not matter because share names are sanitised.
bool is_mounted(const std::string &mp) {
    FILE *f = fopen("/proc/self/mountinfo", "r");
    if (!f) return false;
    char line[4096];
    bool found = false;
    const std::string needle = " " + mp + " ";
    while (!found && fgets(line, sizeof line, f)) {
        if (strstr(line, needle.c_str())) found = true;
    }
    fclose(f);
    return found;
}

bool share_field_ok(const std::string &v, size_t max) {
    if (v.size() > max) return false;
    for (char c : v)
        if (c == '|' || c == '\n' || c == '\r' || c == '\0') return false;
    return true;
}

bool share_name_ok(const std::string &v) {
    if (v.empty() || v.size() > 24) return false;
    for (char c : v)
        if (!isalnum((unsigned char)c) && c != '-' && c != '_') return false;
    return true;
}

std::string board_name_path() {
    const char *home = getenv("HOME");
    return std::string(home && *home ? home : "/home/pi") +
           "/.unplugged/board.name";
}

// Store the user's name for this board. Empty clears it (back to the
// hostname). Printable ASCII only, because this string is drawn on the TV and
// written into a file — not because the UI could not do better.
bool write_board_name(const std::string &in, std::string *err) {
    std::string v;
    for (char c : in) {
        const unsigned char u = (unsigned char)c;
        if (u >= 0x20 && u < 0x7F) v += c;
    }
    // Trim.
    const size_t a = v.find_first_not_of(' ');
    const size_t b = v.find_last_not_of(' ');
    v = (a == std::string::npos) ? std::string() : v.substr(a, b - a + 1);
    if (v.size() > 40) {
        if (err) *err = "name is longer than 40 characters";
        return false;
    }
    const std::string path = board_name_path();
    if (v.empty()) {
        unlink(path.c_str());
        return true;
    }
    const std::string tmp = path + ".tmp";
    FILE *f = fopen(tmp.c_str(), "w");
    if (!f) {
        if (err) *err = "cannot write the name";
        return false;
    }
    fprintf(f, "%s\n", v.c_str());
    fclose(f);
    if (rename(tmp.c_str(), path.c_str()) != 0) {
        if (err) *err = "cannot save the name";
        return false;
    }
    return true;
}

std::string read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return std::string();
    std::string out;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
    fclose(f);
    return out;
}

// Run a command and capture its stdout (the restore script answers in JSON).
std::string run_output(const char *cmd) {
    FILE *p = popen(cmd, "r");
    if (!p) return std::string();
    std::string out;
    char buf[512];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, p)) > 0) out.append(buf, n);
    pclose(p);
    return out;
}

// URL-encoded value -> number ("-1.2", "50", "on").
double parse_value(const char *s) {
    if (!s || !*s) return 0.0;
    if (!strcmp(s, "on") || !strcmp(s, "true")) return 1.0;
    if (!strcmp(s, "off") || !strcmp(s, "false")) return 0.0;
    return atof(s);
}

// Pull one parameter out of "a=1&b=2" (values are not URL-decoded beyond '+'
// and %XX, which is all a slider posts).
std::string param(const std::string &q, const char *name) {
    const size_t n = strlen(name);
    size_t p = 0;
    while (p < q.size()) {
        size_t e = q.find('&', p);
        if (e == std::string::npos) e = q.size();
        if (q.compare(p, n, name) == 0 && p + n < q.size() && q[p + n] == '=') {
            std::string v = q.substr(p + n + 1, e - p - n - 1);
            // %XX -> char, '+' -> space
            std::string out;
            for (size_t i = 0; i < v.size(); i++) {
                if (v[i] == '+') out += ' ';
                else if (v[i] == '%' && i + 2 < v.size()) {
                    char h[3] = {v[i + 1], v[i + 2], 0};
                    out += (char)strtol(h, nullptr, 16);
                    i += 2;
                } else out += v[i];
            }
            return out;
        }
        p = e + 1;
    }
    return std::string();
}

// Every mutation is written to ~/.unplugged/audit.log: one line per request
// with the time, what was asked, what the router answered and what it stored.
// A support question ("why did the picture change?") and the settings audit
// both need this to be a file, not scrollback.
void audit_line(const char *what, const char *key, const char *requested,
                int result, double applied) {
    static std::mutex mu;
    std::lock_guard<std::mutex> lk(mu);
    char path[256];
    const char *env = getenv("SH_AUDIT_LOG");
    if (env && *env) snprintf(path, sizeof path, "%s", env);
    else {
        const char *home = getenv("HOME");
        snprintf(path, sizeof path, "%s/.unplugged/audit.log",
                 home && *home ? home : "/home/pi");
    }
    FILE *f = fopen(path, "a");
    if (!f) return;
    time_t now = time(nullptr);
    struct tm tm;
    localtime_r(&now, &tm);
    char when[32];
    strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", &tm);
    fprintf(f, "%s  %-6s %-18s req=%-10s result=%2d applied=%g\n", when, what,
            key ? key : "", requested && *requested ? requested : "-", result,
            applied);
    fclose(f);
}

// Static files served out of the page directory (the wordmark, later the
// page's own CSS/JS). Anything with a path separator is refused, so a URL can
// never reach outside www/.
const char *ctype_for(const char *path) {
    const char *dot = strrchr(path, '.');
    if (!dot) return "application/octet-stream";
    if (!strcasecmp(dot, ".html") || !strcasecmp(dot, ".htm"))
        return "text/html; charset=utf-8";
    if (!strcasecmp(dot, ".json")) return "application/json";
    if (!strcasecmp(dot, ".png")) return "image/png";
    if (!strcasecmp(dot, ".jpg")) return "image/jpeg";
    if (!strcasecmp(dot, ".svg")) return "image/svg+xml";
    if (!strcasecmp(dot, ".css")) return "text/css; charset=utf-8";
    if (!strcasecmp(dot, ".js")) return "application/javascript; charset=utf-8";
    if (!strcasecmp(dot, ".ico")) return "image/x-icon";
    if (!strcasecmp(dot, ".woff2")) return "font/woff2";
    return "application/octet-stream";
}

bool safe_asset_path(const std::string &url) {
    if (url.size() < 2 || url[0] != '/') return false;
    if (url.find("..") != std::string::npos) return false;
    for (char c : url)
        if (c == '\\' || (unsigned char)c < 0x20) return false;
    return true;
}

// A Plex source has no mount, so "connected" is a short TCP connect to the
// server, cached for a few seconds so a page refresh cannot turn into a flood.
// The probe itself lives in netcheck.h: the play guard asks the same question,
// and the two must never disagree about whether a title can be played.
bool plex_reachable(const std::string &server) {
    static std::mutex mu;
    static std::map<std::string, std::pair<bool, double>> cache;
    std::lock_guard<std::mutex> lk(mu);
    const double now = now_ms();
    const auto it = cache.find(server);
    if (it != cache.end() && now - it->second.second < 5000.0)
        return it->second.first;
    const bool ok = uq::tcp_reachable(server, 400);
    cache[server] = {ok, now};
    return ok;
}

void jnum(std::string &o, double v) {
    char b[64];
    if (v == (long long)v) snprintf(b, sizeof b, "%lld", (long long)v);
    else snprintf(b, sizeof b, "%.6g", v);
    o += b;
}

void jstr(std::string &o, const char *s) {
    o += '"';
    for (const char *p = s ? s : ""; *p; p++) {
        if (*p == '"' || *p == '\\') { o += '\\'; o += *p; }
        else if ((unsigned char)*p < 0x20) { o += ' '; }
        else o += *p;
    }
    o += '"';
}

// A PLEX LINKING STATE FILE, WITH THE TOKEN REMOVED. The page polls this; the
// token is the one thing it must never receive. The file is written by
// plex_link.py, so the fields are known and flat: blanking the value of every
// "token" key is enough and keeps the JSON valid.
std::string state_without_token(std::string s) {
    size_t p = 0;
    while ((p = s.find("\"token\"", p)) != std::string::npos) {
        const size_t colon = s.find(':', p);
        if (colon == std::string::npos) break;
        const size_t v = s.find('"', colon + 1);
        if (v == std::string::npos) break;
        const size_t e = s.find('"', v + 1);
        if (e == std::string::npos) break;
        s.erase(v + 1, e - v - 1);
        p = e;
    }
    return s;
}

}  // namespace

bool HttpApi::start(Router *router, cfg::Presets *presets, int port,
                    const char *wwwDir) {
    if (!router) return false;
    presets_ = presets;
    // A phone browser opens several connections up front and may abort them.
    // Without these two, an idle preconnect blocks the accept loop (the page
    // "never opens") and a write to an aborted socket kills the shell.
    signal(SIGPIPE, SIG_IGN);
    router_ = router;
    snprintf(www_, sizeof www_, "%s", wwwDir ? wwwDir : "./www");
    factsMu_ = new std::mutex();
    listenFd_ = socket(AF_INET, SOCK_STREAM, 0);
    if (listenFd_ < 0) return false;
    int one = 1;
    setsockopt(listenFd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons((uint16_t)port);
    if (bind(listenFd_, (sockaddr *)&a, sizeof a) < 0) {
        perror("http: bind");
        close(listenFd_);
        listenFd_ = -1;
        return false;
    }
    if (listen(listenFd_, 8) < 0) {
        close(listenFd_);
        listenFd_ = -1;
        return false;
    }
    run_ = true;
    thread_ = new std::thread([this] { loop(); });
    fprintf(stderr, "http: control surface on port %d, page at %s\n", port,
            www_);
    return true;
}

void HttpApi::stop() {
    run_ = false;
    if (listenFd_ >= 0) {
        shutdown(listenFd_, SHUT_RDWR);
        close(listenFd_);
        listenFd_ = -1;
    }
    if (thread_) {
        ((std::thread *)thread_)->join();
        delete (std::thread *)thread_;
        thread_ = nullptr;
    }
    // The per-connection threads use the router and the facts mutex: let them
    // finish (bounded — each has a receive timeout) before tearing those down.
    for (int i = 0; i < 400 && live_.load() > 0; i++)
        usleep(5000);
    if (factsMu_) {
        delete (std::mutex *)factsMu_;
        factsMu_ = nullptr;
    }
}

void HttpApi::note_action(const char *text) {
    std::lock_guard<std::mutex> lk(actionMu_);
    snprintf(actionText_, sizeof actionText_, "%s", text ? text : "");
    actionAt_ = now_ms();
    actionValid_ = actionText_[0] != 0;
}

bool HttpApi::lastAction(char *out, size_t n, double *ageMs) const {
    std::lock_guard<std::mutex> lk(actionMu_);
    if (!actionValid_ || !out || n == 0) return false;
    snprintf(out, n, "%s", actionText_);
    if (ageMs) *ageMs = now_ms() - actionAt_;
    return true;
}

void HttpApi::setFacts(const Facts &f) {
    if (!factsMu_) return;
    std::lock_guard<std::mutex> lk(*(std::mutex *)factsMu_);
    facts_ = f;
}

void HttpApi::loop() {
    while (run_) {
        int fd = accept(listenFd_, nullptr, nullptr);
        if (fd < 0) {
            if (!run_) break;
            continue;
        }
        // A browser opens several connections at once and leaves some idle.
        // One thread each (capped) keeps an idle socket from delaying the page.
        if (live_.load() >= 16) {
            close(fd);
            continue;
        }
        live_++;
        std::thread([this, fd] {
            handle(fd);
            close(fd);
            live_--;
        }).detach();
    }
}

void HttpApi::send(int fd, const char *status, const char *ctype,
                   const char *body, size_t len) {
    char head[256];
    int n = snprintf(head, sizeof head,
                     "HTTP/1.1 %s\r\nContent-Type: %s\r\n"
                     "Content-Length: %zu\r\nCache-Control: no-store\r\n"
                     "Connection: close\r\n\r\n",
                     status, ctype, len);
    if (write(fd, head, (size_t)n) < 0) return;
    if (len) {
        size_t off = 0;
        while (off < len) {
            ssize_t w = write(fd, body + off, len - off);
            if (w <= 0) break;
            off += (size_t)w;
        }
    }
}

void HttpApi::handle(int fd) {
    // Never let a silent client hold the accept loop: browsers open connections
    // they have not sent a request on yet.
    timeval tv{};
    tv.tv_sec = 3;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    // Read the whole request: headers can arrive separately from the body (a
    // POST body in its own segment is the normal case, and a single read()
    // silently lost it -> "missing key").
    std::string req;
    char buf[4096];
    size_t hdrEnd = std::string::npos;
    long contentLen = 0;
    for (;;) {
        const ssize_t n = read(fd, buf, sizeof buf);
        if (n <= 0) break;
        req.append(buf, (size_t)n);
        if (hdrEnd == std::string::npos) {
            hdrEnd = req.find("\r\n\r\n");
            if (hdrEnd != std::string::npos) {
                // Content-Length, if any.
                const char *cl = strcasestr(req.c_str(), "content-length:");
                if (cl && (size_t)(cl - req.c_str()) < hdrEnd)
                    contentLen = atol(cl + 15);
            }
        }
        if (hdrEnd != std::string::npos) {
            const size_t have = req.size() - (hdrEnd + 4);
            if ((long)have >= contentLen) break;
            // A SETTINGS archive is small; a signed update bundle is ~10 MB.
            // The larger cap applies only to the update upload route.
            const size_t up = req.find("/update_upload");
            const size_t cap = (up != std::string::npos && up < hdrEnd)
                                   ? (64u << 20) : (1u << 20);
            if (req.size() > cap) break;
        }
        if (req.size() > (1u << 20) &&
            req.find("/update_upload") == std::string::npos)
            break;                            // a settings archive must fit
    }
    if (req.empty()) return;
    // "METHOD /path?query HTTP/1.1"
    char method[16] = {0}, path[1024] = {0};
    if (sscanf(req.c_str(), "%15s %1023s", method, path) != 2) return;
    std::string url(path);
    std::string query;
    const size_t q = url.find('?');
    if (q != std::string::npos) {
        query = url.substr(q + 1);
        url = url.substr(0, q);
    }
    // The request body, kept as BINARY: /restore uploads a settings archive, and
    // appending that to the query string would corrupt it.
    std::string body;
    if (hdrEnd != std::string::npos && req.size() > hdrEnd + 4)
        body = req.substr(hdrEnd + 4);
    // A POST carries its parameters in the body; take them from there too —
    // except for an upload, whose body IS the payload.
    if (!body.empty() && url != "/restore" && url != "/update_upload") {
        if (!query.empty()) query += '&';
        query += body;
    }

    if (url == "/" || url == "/index.html") {
        std::string page = read_file((std::string(www_) + "/index.html").c_str());
        if (page.empty())
            page = "<html><body>Unplugged: no page at " + std::string(www_) +
                   "/index.html</body></html>";
        send(fd, "200 OK", "text/html; charset=utf-8", page.data(),
             page.size());
        return;
    }
    if (url == "/schema") {
        char *mem = nullptr;
        size_t len = 0;
        FILE *ms = open_memstream(&mem, &len);
        if (!ms) return;
        schema_dump_json(ms, 7, false);
        fclose(ms);
        send(fd, "200 OK", "application/json", mem, len);
        free(mem);
        return;
    }
    // Per-operation time distributions (JSON), both halves of the SAME active
    // player: the renderer's VO stages and the demux/decode stages measured on
    // mpv's own threads. Served as {"renderer": {...}, "player": {...}}.
    if (url == "/profile") {
        auto slurp = [](const char *env, const char *def) {
            const char *p = getenv(env);
            if (!p || !*p) p = def;
            FILE *f = fopen(p, "rb");
            if (!f) return std::string();
            fseek(f, 0, SEEK_END);
            const long n = ftell(f);
            fseek(f, 0, SEEK_SET);
            std::string s(n > 0 ? (size_t)n : 0, '\0');
            if (n > 0) {
                const size_t rd = fread(&s[0], 1, (size_t)n, f);
                s.resize(rd);
            }
            fclose(f);
            return s;
        };
        const std::string ren =
            slurp("ZION_PROFILE_OUT", "/dev/shm/zion_profile.json");
        const std::string ply = slurp("ZION_PIPE_STATS",
                                      "/tmp/mpv_pipe_profile.json");
        if (ren.empty() && ply.empty()) {
            const char *e =
                "{\"error\":\"no profile yet — start playback with "
                "ZION_PROFILE=1 (or =2 for per-stage GPU times)\"}";
            send(fd, "404 Not Found", "application/json", e, strlen(e));
            return;
        }
        std::string o = "{\"renderer\":";
        o += ren.empty() ? "null" : ren;
        o += ",\"player\":";
        o += ply.empty() ? "null" : ply;
        o += "}";
        send(fd, "200 OK", "application/json", o.data(), o.size());
        return;
    }
    if (url == "/state") {
        std::string o = "{\"keys\":{";
        bool first = true;
        std::string unwired;
        for (const auto &kv : router_->snapshot()) {
            if (!first) o += ',';
            first = false;
            jstr(o, kv.key);
            o += ':';
            jnum(o, kv.value);
            // Keys that live in the PLAYER CHILD (the VO's control file) are wired even
// though this process's renderer does not consume them; without this the page
// renders their rows inert and they cannot be clicked.
            auto live_row = [](const char *k) {
                return !strcmp(k, "__capFrame") ||
                       !strcmp(k, "postfx.deband") ||
                       !strcmp(k, "postfx.mc") ||
                       !strcmp(k, "hdr.toneMap") ||
                       !strcmp(k, "zion.enabled") ||
                       !strcmp(k, "zion.toneMode") ||
                       !strcmp(k, "zion.mmrLut") ||
                       !strcmp(k, "out.dither10") ||
                       // user trims + chroma tuner + grade LUT
                       !strcmp(k, "hdr.exposureTrim") ||
                       !strcmp(k, "hdr.shadowLift") ||
                       !strcmp(k, "hdr.punch") ||
                       !strcmp(k, "hdr.hiDesat") ||
                       !strcmp(k, "zion.chromaMode") ||
                       !strcmp(k, "zion.chN") ||
                       !strcmp(k, "zion.chF") ||
                       !strcmp(k, "zion.chromaKnee") ||
                       !strcmp(k, "zion.skin") ||
                       !strcmp(k, "zion.gradeLut") ||
                       !strcmp(k, "hdr.hdrPass") ||
                       !strcmp(k, "zion.debugCopyShaders");
            };
            if (!Router::is_wired(kv.key) && !live_row(kv.key)) {
                if (!unwired.empty()) unwired += ',';
                jstr(unwired, kv.key);
            }
        }
        o += "},\"unwired\":[";
        o += unwired;
        // POLICY LOCKS: rows the RUNNING CONTENT owns (e.g. deband under a
        // Dolby Vision P7 title). The page renders the policy's value and the
        // reason on the row and disables the control; the request would be
        // refused with ROUTER_LOCKED anyway.
        o += "],\"locks\":{";
        {
            bool lfirst = true;
            for (const auto &l : router_->policy_locks()) {
                if (!lfirst) o += ',';
                lfirst = false;
                jstr(o, l.key.c_str());
                o += ":{\"reason\":";
                jstr(o, l.reason.c_str());
                o += ",\"value\":";
                jnum(o, router_->get(l.key.c_str()));
                o += '}';
            }
        }
        o += "},\"facts\":{";
        Facts f;
        {
            std::lock_guard<std::mutex> lk(*(std::mutex *)factsMu_);
            f = facts_;
        }
        o += "\"mode\":";
        jstr(o, f.mode);
        o += ",\"fps\":";
        jnum(o, f.fps);
        o += ",\"signal\":";
        jstr(o, f.signal);
        o += ",\"pipeline\":";
        jstr(o, f.pipeline);
        o += ",\"pipe\":[";
        for (int i = 0; i < 10; i++) {
            if (i) o += ',';
            jnum(o, f.pipe[i]);
        }
        o += "],\"nlsOn\":";
        jnum(o, f.nlsOn);
        o += ",\"ratio\":[";
        jnum(o, f.nlsRatio[0]);
        o += ',';
        jnum(o, f.nlsRatio[1]);
        o += "],\"grade\":[";
        jnum(o, f.grade[0]);
        o += ',';
        jnum(o, f.grade[1]);
        o += ',';
        jnum(o, f.grade[2]);
        o += ',';
        jnum(o, f.grade[3]);
        o += "],\"gradeOn\":";
        jnum(o, f.gradeOn);
        o += ",\"input\":";
        jstr(o, f.input);
        o += ",\"inputFps\":";
        jnum(o, f.inputFps);
        o += ",\"performanceProfile\":";
        jstr(o, f.performanceProfile.c_str());
        const auto signal = [&](const char *name, const uq::SignalInfo &s) {
            o += ",\""; o += name; o += "\":{";
            o += "\"width\":"; jnum(o, s.width);
            o += ",\"height\":"; jnum(o, s.height);
            o += ",\"bitDepth\":"; jnum(o, s.bitDepth);
            o += ",\"frameRate\":"; jnum(o, s.frameRate);
            o += ",\"refreshRate\":"; jnum(o, s.refreshRate);
            const auto text = [&](const char *key, const std::string &value) {
                o += ",\""; o += key; o += "\":";
                jstr(o, value.c_str());
            };
            text("transport", s.transport); text("container", s.container);
            text("codec", s.codec); text("hdr", s.hdr);
            text("primaries", s.primaries); text("matrix", s.matrix);
            text("transfer", s.transfer); text("pixelFormat", s.pixelFormat);
            text("chroma", s.chroma); text("range", s.range);
            text("note", s.note);
            o += '}';
        };
        signal("sourceSignal", f.sourceSignal);
        signal("rendererSignal", f.rendererSignal);
        o += ",\"output\":[";
        jnum(o, f.outW);
        o += ',';
        jnum(o, f.outH);
        o += "],\"hz\":";
        jnum(o, f.hz);
        o += ",\"frames\":";
        jnum(o, (double)f.frames);
        o += ",\"drops\":";
        jnum(o, (double)f.drops);
        o += ",\"dropsEstimated\":";
        jnum(o, f.dropsEstimated ? 1 : 0);
        o += ",\"captureDmaErrors\":";
        jnum(o, (double)f.captureDmaErrors);
        o += ",\"displayRepeats\":";
        jnum(o, (double)f.displayRepeats);
        o += ",\"displayFlipErrors\":";
        jnum(o, (double)f.displayFlipErrors);
        o += ",\"displayTimeouts\":";
        jnum(o, (double)f.displayTimeouts);
        o += ",\"active\":[";
        for (int i = 0; i < 4; i++) {
            if (i) o += ',';
            jnum(o, f.active[i]);
        }
        o += "],\"barsArmed\":";
        jnum(o, f.barsArmed);
        o += ",\"hw\":{\"gpuTemp\":";
        jnum(o, f.gpuTempC);
        o += ",\"cpuTemp\":";
        jnum(o, f.cpuTempC);
        o += ",\"gpuPct\":";
        jnum(o, f.gpuPct);
        o += ",\"cpuPct\":";
        jnum(o, f.cpuPct);
        o += ",\"gpuMs\":";
        jnum(o, f.gpuMs);
        o += ",\"gpuWorkMs\":";
        jnum(o, f.gpuWorkMs);
        o += ",\"gpuMHz\":";
        jnum(o, (double)(f.gpuHz / 1000000));
        o += ",\"cpuMHz\":";
        jnum(o, (double)(f.cpuHz / 1000));
        o += "},\"uptime\":";
        jnum(o, (double)f.uptimeSec);
        o += ",\"url\":";
        jstr(o, f.url);
        o += ",\"ip\":";
        jstr(o, f.ip);
        o += ",\"host\":";
        jstr(o, f.host);
        o += ",\"previous\":";
        jstr(o, f.previous ? f.previous : "");
        o += ",\"name\":";
        jstr(o, f.name ? f.name : "");
        o += ",\"tz\":";
        jstr(o, f.tz ? f.tz : "");
        o += ",\"localTime\":";
        jstr(o, f.localTime ? f.localTime : "");
        o += ",\"localDate\":";
        jstr(o, f.localDate ? f.localDate : "");
        o += ",\"ntp\":";
        jnum(o, f.ntpSynced);
        // Wi-Fi is an object, present on every board (present may be false):
        // the page should not have to guess which board it is on.
        o += ",\"wifi\":{\"present\":";
        jnum(o, f.wifiPresent);
        o += ",\"state\":";
        jstr(o, f.wifiState ? f.wifiState : "");
        o += ",\"ssid\":";
        jstr(o, f.wifiSsid ? f.wifiSsid : "");
        o += ",\"ip\":";
        jstr(o, f.wifiIp ? f.wifiIp : "");
        o += ",\"sec\":";
        jstr(o, f.wifiSec ? f.wifiSec : "");
        o += ",\"signal\":";
        jnum(o, f.wifiSignal);
        o += ",\"pending\":";
        jstr(o, f.wifiPending ? f.wifiPending : "");
        o += '}';
        // The two versions: the application, and the image's build signature.
        o += ",\"app\":";
        jstr(o, f.app);
        o += ",\"fw\":";
        jstr(o, f.fw);
        o += ",\"fwShort\":";
        jstr(o, f.fwShort);
        o += ",\"file\":";
        jstr(o, f.file);
        // Playback: the rows' option lists come from here, not from the
        // manifest — they are properties of the file that is playing.
        o += ",\"tracks\":{\"audio\":[";
        for (int i = 0; i < f.audioCount && i < 16; i++) {
            if (i) o += ',';
            o += "{\"id\":";
            jnum(o, f.audio[i].id);
            o += ",\"label\":";
            jstr(o, f.audio[i].label);
            o += ",\"sel\":";
            jnum(o, f.audio[i].selected);
            o += '}';
        }
        o += "],\"sub\":[";
        for (int i = 0; i < f.subCount && i < 16; i++) {
            if (i) o += ',';
            o += "{\"id\":";
            jnum(o, f.subs[i].id);
            o += ",\"label\":";
            jstr(o, f.subs[i].label);
            o += ",\"sel\":";
            jnum(o, f.subs[i].selected);
            o += '}';
        }
        o += "]},\"audioDelay\":";
        jnum(o, f.audioDelay);
        o += ",\"audioMode\":";
        jnum(o, f.audioMode);
        // What is going OUT to the sink, not what the file contains: "PCM", or
        // the bitstream type ("Dolby Atmos", "DTS-HD MA") when Bitstream is the
        // user's choice and the output accepted it.
        o += ",\"audio\":";
        jstr(o, f.audioOut ? f.audioOut : "");
        o += ",\"update\":";
        jstr(o, f.update ? f.update : "");
        o += ",\"note\":";
        jstr(o, f.note.c_str());
        o += ",\"paused\":";
        jnum(o, f.paused);
        o += ",\"timePos\":";
        jnum(o, f.timePos);
        o += ",\"duration\":";
        jnum(o, f.duration);
        o += ",\"chapter\":";
        jnum(o, f.chapter);
        o += ",\"chapterCount\":";
        jnum(o, f.chapterCount);
        o += ",\"chapterTitle\":";
        jstr(o, f.chapterTitle);
        o += "}}";
        send(fd, "200 OK", "application/json", o.data(), o.size());
        return;
    }
    if (url == "/presets") {
        std::string o = "{\"active\":";
        jstr(o, presets_ ? presets_->active().c_str() : "");
        o += ",\"locked\":";
        o += (presets_ && presets_->locked()) ? "true" : "false";
        o += ",\"dirty\":";
        o += (presets_ && presets_->dirty()) ? "true" : "false";
        o += ",\"dir\":";
        jstr(o, presets_ ? presets_->dir().c_str() : "");
        o += ",\"names\":[";
        bool first = true;
        if (presets_)
            for (const auto &n : presets_->names()) {
                if (!first) o += ',';
                first = false;
                jstr(o, n.c_str());
            }
        o += "]}";
        send(fd, "200 OK", "application/json", o.data(), o.size());
        return;
    }
    if (url == "/preset") {
        const std::string act = param(query, "action");
        const std::string name = param(query, "name");
        const std::string to = param(query, "to");
        bool ok = false;
        if (presets_) {
            if (act == "apply") ok = presets_->apply(name.c_str());
            else if (act == "save") ok = presets_->save_as(name.c_str());
            else if (act == "delete") ok = presets_->remove(name.c_str());
            else if (act == "rename")
                ok = presets_->rename(name.c_str(), to.c_str());
        }
        fprintf(stderr, "http: preset %s %s%s -> %d\n", act.c_str(),
                name.c_str(), to.empty() ? "" : (" as " + to).c_str(),
                ok ? 1 : 0);
        {
            const std::string what = "preset-" + act;
            audit_line(what.c_str(), name.c_str(), to.c_str(), ok ? 1 : 0,
                       presets_ ? 1 : 0);
            char note[128];
            if (act == "apply")
                snprintf(note, sizeof note, "Preset: %s",
                         name.empty() ? "Default" : name.c_str());
            else
                snprintf(note, sizeof note, "Preset %s: %s", act.c_str(),
                         name.c_str());
            note_action(ok ? note : "Preset change refused");
        }
        std::string o = "{\"ok\":";
        o += ok ? "true" : "false";
        o += ",\"active\":";
        jstr(o, presets_ ? presets_->active().c_str() : "");
        o += ",\"locked\":";
        o += (presets_ && presets_->locked()) ? "true" : "false";
        o += '}';
        send(fd, "200 OK", "application/json", o.data(), o.size());
        return;
    }
    if (url == "/audit") {
        // The tail of the audit log, for support and for the settings audit.
        char path[256];
        const char *env = getenv("SH_AUDIT_LOG");
        if (env && *env) snprintf(path, sizeof path, "%s", env);
        else {
            const char *home = getenv("HOME");
            snprintf(path, sizeof path, "%s/.unplugged/audit.log",
                     home && *home ? home : "/home/pi");
        }
        std::string body = read_file(path);
        // Keep roughly the last 200 lines.
        int newlines = 0;
        for (size_t i = body.size(); i-- > 0;)
            if (body[i] == '\n' && ++newlines > 200) {
                body.erase(0, i + 1);
                break;
            }
        send(fd, "200 OK", "text/plain; charset=utf-8", body.data(),
             body.size());
        return;
    }
    if (url == "/action") {
        const std::string key = param(query, "key");
        const std::string val = param(query, "value");
        if (key.empty()) {
            const char *e = "{\"error\":\"missing key\"}";
            send(fd, "400 Bad Request", "application/json", e, strlen(e));
            return;
        }
        // Actions are not values: they run and report OK when they have a meaning
// here (a row can be `available` yet still be an action the board does not
// implement, which its capability gate already refuses above).
        int res = 0;
        std::string extra;
        if (key == "zion.reset") {
            if (router_->locked()) res = ROUTER_LOCKED;
            else if (presets_) presets_->reset_prefix("zion.");
        } else if (key == "__capFrame") {
            res = cmdHook_ && cmdHook_(cmdCtx_, "snapshot", 0, &extra)
                ? ROUTER_OK : ROUTER_FAILED;
        } else {
            res = router_->set(key.c_str(), parse_value(val.c_str()));
        }
        std::string o = "{\"result\":";
        jnum(o, res);
        o += ",\"key\":";
        jstr(o, key.c_str());
        o += ",\"value\":";
        jnum(o, router_->get(key.c_str()));
        if (!extra.empty()) o += ',' + extra;
        o += '}';
        fprintf(stderr, "http: set %s=%s -> %d\n", key.c_str(),
                val.empty() ? "(none)" : val.c_str(), res);
        audit_line("set", key.c_str(), val.c_str(), res,
                   router_->get(key.c_str()));
        {
            // The TV's acknowledgement: what changed, with its name.
            char note[128];
            const char *label = Router::label(key.c_str());
            if (res == ROUTER_OK) {
                const double applied = router_->get(key.c_str());
                const bool isBool = !strcmp(Router::kind(key.c_str()), "bool");
                if (isBool)
                    snprintf(note, sizeof note, "%s %s", label,
                             applied > 0.5 ? "on" : "off");
                else
                    snprintf(note, sizeof note, "%s = %g", label, applied);
            } else if (res == ROUTER_LOCKED) {
                snprintf(note, sizeof note, "%s: locked by Default preset", label);
            } else if (res == ROUTER_GATED) {
                snprintf(note, sizeof note, "%s: not available on this device",
                         label);
            } else {
                snprintf(note, sizeof note, "%s: not wired yet", label);
            }
            note_action(note);
        }
        send(fd, "200 OK", "application/json", o.data(), o.size());
        return;
    }
    // Transport and one-shot commands: pause, seek, chapters, snapshot. These are
    // not settings (they do not live in a preset), so they have their own hook
    // into the shell, which owns the player's IPC socket.
    if (url == "/control") {
        const std::string action = param(query, "action");
        const double value = atof(param(query, "value").c_str());
        std::string extra;
        bool ok = false;
        if (cmdHook_ && !action.empty())
            ok = cmdHook_(cmdCtx_, action.c_str(), value, &extra);
        fprintf(stderr, "http: control %s %g -> %d\n", action.c_str(), value,
                ok ? 1 : 0);
        std::string o = "{\"ok\":";
        o += ok ? "true" : "false";
        if (!extra.empty()) {
            o += ',';
            o += extra;
        }
        o += '}';
        send(fd, "200 OK", "application/json", o.data(), o.size());
        return;
    }
    // NAME AND TIME ZONE. Both are user state that lives in one place: the name
    // in ~/.unplugged/board.name, the zone in systemd's own database (through
    // a root-owned validating wrapper, granted in sudoers).
    if (url == "/name") {
        const std::string v = param(query, "value");
        std::string err;
        if (!write_board_name(v, &err)) {
            std::string o = "{\"ok\":false,\"error\":";
            jstr(o, err.c_str());
            o += '}';
            send(fd, "400 Bad Request", "application/json", o.data(), o.size());
            return;
        }
        std::string o = "{\"ok\":true,\"name\":";
        jstr(o, v.c_str());
        o += '}';
        send(fd, "200 OK", "application/json", o.data(), o.size());
        return;
    }
    if (url == "/timezones") {
        int rc = 0;
        const std::string list =
            run_cmd("timedatectl list-timezones 2>/dev/null", &rc);
        std::string o = "{\"zones\":[";
        bool first = true;
        size_t p = 0;
        while (p < list.size()) {
            size_t e = list.find('\n', p);
            if (e == std::string::npos) e = list.size();
            const std::string z = list.substr(p, e - p);
            p = e + 1;
            if (z.empty()) continue;
            if (!first) o += ',';
            first = false;
            jstr(o, z.c_str());
        }
        o += "]}";
        send(fd, "200 OK", "application/json", o.data(), o.size());
        return;
    }
    if (url == "/timezone") {
        const std::string zone = param(query, "zone");
        bool ok = !zone.empty() && zone.size() < 64 &&
                  zone.find("..") == std::string::npos && zone[0] != '/';
        for (char c : zone)
            if (!isalnum((unsigned char)c) && c != '/' && c != '_' && c != '+' &&
                c != '-')
                ok = false;
        if (!ok) {
            const char *e = "{\"ok\":false,\"error\":\"invalid time zone\"}";
            send(fd, "400 Bad Request", "application/json", e, strlen(e));
            return;
        }
        const std::string cmd =
            "sudo -n /usr/local/sbin/unplugged-set-timezone " + zone;
        int rc = 0;
        const std::string out = run_cmd(cmd.c_str(), &rc);
        std::string o = "{\"ok\":";
        o += (rc == 0) ? "true" : "false";
        o += ",\"zone\":";
        jstr(o, zone.c_str());
        if (rc != 0) {
            std::string msg = out;
            while (!msg.empty() && (msg.back() == '\n' || msg.back() == '\r'))
                msg.pop_back();
            o += ",\"error\":";
            jstr(o, msg.c_str());
        }
        o += '}';
        send(fd, rc == 0 ? "200 OK" : "400 Bad Request", "application/json",
             o.data(), o.size());
        return;
    }
    // POWER. Two verbs, through a root-owned wrapper that accepts nothing else.
    // The reply is sent BEFORE the unit stops, so the page says "shutting
    // down" instead of watching a dead socket.
    if (url == "/power") {
        const std::string act = param(query, "action");
        const std::string arg =
            (act == "reboot")                          ? "reboot"
            : (act == "shutdown" || act == "poweroff") ? "poweroff"
                                                       : std::string();
        if (arg.empty()) {
            const char *e =
                "{\"ok\":false,\"error\":\"action must be shutdown or reboot\"}";
            send(fd, "400 Bad Request", "application/json", e, strlen(e));
            return;
        }
        std::string o = "{\"ok\":true,\"action\":";
        jstr(o, arg.c_str());
        o += '}';
        send(fd, "200 OK", "application/json", o.data(), o.size());
        // setsid: the command has to outlive this process, which systemd is
        // about to stop.
        char cmd[256];
        snprintf(cmd, sizeof cmd,
                 "setsid sudo -n /usr/local/sbin/unplugged-power %s "
                 ">/dev/null 2>&1 &",
                 arg.c_str());
        if (system(cmd) != 0)
            fprintf(stderr, "http: power %s failed to start\n", arg.c_str());
        return;
    }
    // NETWORK SOURCES. The page writes the list; a root unit mounts it. The SMB
    // password is accepted and stored (0600) but is NEVER returned: the JSON
    // this route serves has no pass field at all.
    if (url == "/sources") {
        // WHAT THE HELPER SAID ABOUT EACH ONE. The mount result lives in a
        // root-owned log on the box, so the page could only ever say "not
        // mounted" — a wrong password and a dead server looked identical.
        // unplugged-sources-apply.sh now writes name<TAB>ok|fail<TAB>reason
        // here, and this route hands it to the page verbatim.
        std::vector<std::pair<std::string, std::string>> status;   // name, ok|reason
        {
            const char *home = getenv("HOME");
            const std::string path =
                std::string(home && *home ? home : "/home/pi") +
                "/.unplugged/run/sources.status";
            FILE *f = fopen(path.c_str(), "r");
            if (f) {
                char line[512];
                while (fgets(line, sizeof line, f)) {
                    std::string s(line);
                    while (!s.empty() && (s.back() == '\n' || s.back() == '\r'))
                        s.pop_back();
                    const size_t t1 = s.find('\t');
                    if (t1 == std::string::npos) continue;
                    const size_t t2 = s.find('\t', t1 + 1);
                    status.push_back({s.substr(0, t1),
                                      s.substr(t1 + 1,
                                               t2 == std::string::npos
                                                   ? std::string::npos
                                                   : t2 - t1 - 1)});
                }
                fclose(f);
            }
        }
        std::string o = "{\"sources\":[";
        bool first = true;
        for (const auto &s : read_sources()) {
            if (!first) o += ',';
            first = false;
            // A Plex source is not a mount: "there" is the board reaching the server
            // right now, probed here — not a status line a helper may never
            // have written.
            bool plexOk = is_mounted("/mnt/" + s.name);
            if (s.type == "plex") {
                const std::string srv = param(s.params, "server");
                plexOk = !srv.empty() && plex_reachable(srv);
            }
            o += "{\"type\":";
            jstr(o, s.type.c_str());
            o += ",\"name\":";
            jstr(o, s.name.c_str());
            o += ",\"mounted\":";
            jnum(o, plexOk ? 1 : 0);
            for (const auto &st : status) {
                if (st.first != s.name) continue;
                const bool ok = st.second == "ok";
                o += ",\"lastOk\":";
                jnum(o, ok ? 1 : 0);
                o += ",\"status\":";
                jstr(o, ok ? "" : st.second.c_str());
            }
            o += '}';
        }
        o += "]}";
        send(fd, "200 OK", "application/json", o.data(), o.size());
        return;
    }
    // PLEX LINKING, PIN FLOW. The board asks plex.tv for a code, the user types it
    // at plex.tv/link on whatever device is in their hand (usually the phone
    // they are reading this page on — which is why there is no QR: you cannot
    // scan a code with the screen that shows it). The resulting token goes
    // straight into sources.conf, and /plex/link/status serves the state file
    // with the token blanked, so the page never holds a credential.
    if (url == "/plex/link") {
        const char *home = getenv("HOME");
        const std::string run =
            std::string(home && *home ? home : "/home/pi") + "/.unplugged/run";
        const std::string cmd =
            "mkdir -p '" + run + "' && setsid python3 " +
            "/home/pi/shell/plex_link.py begin 300 >>'" + run +
            "/plex_link.log' 2>&1 &";
        const int rc = system(cmd.c_str());
        std::string o = "{\"ok\":";
        o += rc == 0 ? "true" : "false";
        o += '}';
        send(fd, rc == 0 ? "200 OK" : "500 Internal Server Error",
             "application/json", o.data(), o.size());
        return;
    }
    if (url == "/plex/link/status") {
        const char *home = getenv("HOME");
        const std::string path =
            std::string(home && *home ? home : "/home/pi") +
            "/.unplugged/run/plex_link.json";
        std::string body = state_without_token(read_file(path.c_str()));
        if (body.empty()) body = "{\"state\":\"idle\"}";
        send(fd, "200 OK", "application/json", body.data(), body.size());
        return;
    }
    if (url == "/plex/cancel") {
        system("python3 /home/pi/shell/plex_link.py cancel >/dev/null 2>&1");
        const char *ok = "{\"ok\":true}";
        send(fd, "200 OK", "application/json", ok, strlen(ok));
        return;
    }
    if (url == "/plex/claim") {
        const std::string name = param(query, "name");
        const std::string idx = param(query, "index");
        // The name is OPTIONAL here: Plex names itself and plex_link.py derives
        // a safe label when none is given. Only a name the user did supply is
        // checked, and it says exactly what is wrong.
        if (!name.empty() && !share_name_ok(name)) {
            const char *e =
                "{\"ok\":false,\"error\":\"the source name must be 1-24 "
                "letters, digits, - or _\"}";
            send(fd, "400 Bad Request", "application/json", e, strlen(e));
            return;
        }
        if (idx.empty() || idx.size() > 2) {
            const char *e = "{\"ok\":false,\"error\":\"pick a server first\"}";
            send(fd, "400 Bad Request", "application/json", e, strlen(e));
            return;
        }
        const std::string cmd = "python3 /home/pi/shell/plex_link.py claim " +
                                idx + " '" + name + "' >" +
                                std::string(getenv("HOME") ? getenv("HOME")
                                                          : "/home/pi") +
                                "/.unplugged/run/plex_link.log 2>&1";
        const int rc = system(cmd.c_str());
        if (rc == 0) {
            // The name Plex supplied, if the page did not send one.
            std::string used = name;
            if (used.empty()) {
                const char *home0 = getenv("HOME");
                const std::string nf =
                    std::string(home0 && *home0 ? home0 : "/home/pi") +
                    "/.unplugged/run/plex_claim_name";
                FILE *nfp = fopen(nf.c_str(), "r");
                if (nfp) {
                    char buf[64] = {0};
                    if (fgets(buf, sizeof buf, nfp)) {
                        used = buf;
                        while (!used.empty() &&
                               (used.back() == '\n' || used.back() == '\r'))
                            used.pop_back();
                    }
                    fclose(nfp);
                }
            }
            // SYNC NOW, HERE. The claim used to rely on the mount unit's plex
            // branch, which is only as new as the helper installed on the box:
            // a fresh link could end with a source and an empty library. The
            // sync is cheap and this is the moment the user expects titles.
            const std::string home = getenv("HOME") ? getenv("HOME")
                                                    : "/home/pi";
            int src = -1;
            if (!used.empty()) {
                const std::string sync =
                    "python3 /home/pi/shell/plex_sync.py '" + used + "' >>'" +
                    home + "/.unplugged/run/plex_link.log' 2>&1";
                src = system(sync.c_str());
            }
            fprintf(stderr, "http: plex claim '%s' sync rc=%d\n",
                    used.c_str(), src);
            // And tell a running library screen to show them.
            const std::string done = home + "/.unplugged/run/rescan.done";
            if (FILE *f = fopen(done.c_str(), "w")) fclose(f);
            system("setsid sudo -n systemctl restart "
                   "unplugged-sources.service >/dev/null 2>&1 &");
            std::string o = "{\"ok\":true";
            o += src == 0 ? ",\"synced\":true" : ",\"synced\":false";
            o += '}';
            send(fd, "200 OK", "application/json", o.data(), o.size());
            return;
        }
        std::string o = "{\"ok\":";
        o += rc == 0 ? "true" : "false";
        o += '}';
        send(fd, rc == 0 ? "200 OK" : "500 Internal Server Error",
             "application/json", o.data(), o.size());
        return;
    }
    // WIPE THE LIBRARY. Irreversible, so the request must carry the phrase the
    // page makes the user type — a stray tap or a replayed URL does nothing.
    if (url == "/library/wipe") {
        if (param(query, "confirm") != "REMOVE ALL") {
            const char *e =
                "{\"ok\":false,\"error\":\"type REMOVE ALL to confirm\"}";
            send(fd, "400 Bad Request", "application/json", e, strlen(e));
            return;
        }
        const char *script = getenv("SH_WIPE_SCRIPT");
        if (!script || !*script) script = "/home/pi/shell/library_wipe.sh";
        const int rc = system(script);
        fprintf(stderr, "http: library wipe -> %d\n", rc);
        std::string o = "{\"ok\":";
        o += rc == 0 ? "true" : "false";
        o += '}';
        send(fd, rc == 0 ? "200 OK" : "500 Internal Server Error",
             "application/json", o.data(), o.size());
        return;
    }
    // DISPLAY MODES. What the ATTACHED display advertises, grouped by resolution,
// plus the timing in force and the user's choice. A DCI-4K (4096x2160)
// projector lists that timing in its EDID; a 16:9 panel does not, and this is
// how a person can see the difference before buying. Choosing one writes
// ~/.unplugged/display.conf and restarts the shell, which re-drives the
// connector at the chosen size.
    if (url == "/display/modes") {
        int aw = 0, ah = 0;
        double ahz = 0.0;
        const std::vector<uq::DisplayMode> modes =
            uq::display_modes("/dev/dri/card0", &aw, &ah, &ahz);
        int cw = 0, ch = 0;
        double chz = 0.0;
        {
            const char *home = getenv("HOME");
            const std::string p =
                std::string(home && *home ? home : "/home/pi") +
                "/.unplugged/display.conf";
            if (FILE *f = fopen(p.c_str(), "r")) {
                char line[128];
                while (fgets(line, sizeof line, f)) {
                    char k[32] = {0};
                    double v = 0.0;
                    if (sscanf(line, "%31[^=]=%lf", k, &v) != 2) continue;
                    if (!strcmp(k, "w")) cw = (int)(v + 0.5);
                    else if (!strcmp(k, "h")) ch = (int)(v + 0.5);
                    else if (!strcmp(k, "hz")) chz = v;
                }
                fclose(f);
            }
        }
        std::string o = "{\"current\":{\"w\":";
        jnum(o, aw);
        o += ",\"h\":";
        jnum(o, ah);
        o += ",\"hz\":";
        jnum(o, ahz);
        o += "},\"display\":{\"name\":";
        const uq::DisplayId did = uq::display_edid_auto();
        jstr(o, did.name.c_str());
        o += ",\"mfg\":";
        jstr(o, did.mfg.c_str());
        o += ",\"serial\":";
        jstr(o, did.serial.c_str());
        o += ",\"cmW\":";
        jnum(o, did.cm_w);
        o += ",\"cmH\":";
        jnum(o, did.cm_h);
        o += "},\"chosen\":";
        if (cw > 0) {
            o += "{\"w\":";
            jnum(o, cw);
            o += ",\"h\":";
            jnum(o, ch);
            o += ",\"hz\":";
            jnum(o, chz);
            o += '}';
        } else {
            o += "null";
        }
        o += ",\"modes\":[";
        bool first = true;
        for (size_t i = 0; i < modes.size();) {
            const int w = modes[i].w, h = modes[i].h;
            if (!first) o += ',';
            first = false;
            o += "{\"w\":";
            jnum(o, w);
            o += ",\"h\":";
            jnum(o, h);
            o += ",\"interlaced\":";
            o += modes[i].interlaced ? "true" : "false";
            o += ",\"current\":";
            o += (w == aw && h == ah) ? "true" : "false";
            o += ",\"rates\":[";
            bool firstRate = true;
            for (; i < modes.size() && modes[i].w == w && modes[i].h == h;
                 i++) {
                if (modes[i].interlaced) continue;
                if (!firstRate) o += ',';
                firstRate = false;
                jnum(o, modes[i].hz);
            }
            o += "]}";
        }
        o += "]}";
        send(fd, "200 OK", "application/json", o.data(), o.size());
        return;
    }
    if (url == "/display/set" || url == "/display/auto") {
        const char *home = getenv("HOME");
        const std::string p = std::string(home && *home ? home : "/home/pi") +
                              "/.unplugged/display.conf";
        std::string err;
        if (url == "/display/set") {
            const int w = atoi(param(query, "w").c_str());
            const int h = atoi(param(query, "h").c_str());
            const double hz = atof(param(query, "hz").c_str());
            if (w < 320 || h < 200 || hz < 20.0 || hz > 240.0) {
                err = "that is not a display mode";
            } else {
                const std::string tmp = p + ".tmp";
                FILE *f = fopen(tmp.c_str(), "w");
                if (!f) {
                    err = "cannot write the display choice";
                } else {
                    fprintf(f, "w=%d\nh=%d\nhz=%.3f\n", w, h, hz);
                    if (fclose(f) != 0 || rename(tmp.c_str(), p.c_str()) != 0)
                        err = "cannot save the display choice";
                }
            }
        } else {
            unlink(p.c_str());      // back to the connector's preferred timing
        }
        if (!err.empty()) {
            std::string o = "{\"ok\":false,\"error\":";
            jstr(o, err.c_str());
            o += '}';
            send(fd, "400 Bad Request", "application/json", o.data(), o.size());
            return;
        }
        const char *ok = "{\"ok\":true}";
        send(fd, "200 OK", "application/json", ok, strlen(ok));
        // The reply goes first: the restart ends this process on purpose.
        system("setsid sudo -n systemctl restart unplugged.service "
               ">/dev/null 2>&1 &");
        return;
    }
    // "Try again": re-run the mount helper. The script is idempotent (mounted
    // shares are left alone, unmounted ones are mounted), so this is exactly
    // the retry a wrong password or a server that came back needs.
    if (url == "/source/retry") {
        const int rc = system("setsid sudo -n systemctl restart "
                              "unplugged-sources.service >/dev/null 2>&1 &");
        std::string o = "{\"ok\":";
        o += rc == 0 ? "true" : "false";
        o += '}';
        send(fd, rc == 0 ? "200 OK" : "500 Internal Server Error",
             "application/json", o.data(), o.size());
        return;
    }
    // "Index now": run the library scan immediately, whatever screen the shell is
    // on. The scan itself takes the lock, so a scan already in flight makes this
    // a no-op rather than a second one.
    if (url == "/library/rescan") {
        const char *home = getenv("HOME");
        const std::string run =
            std::string(home && *home ? home : "/home/pi") + "/.unplugged/run";
        const std::string cmd =
            "mkdir -p '" + run + "' && setsid /home/pi/shell/rescan_library.sh "
            ">>'" + run + "/scan.log' 2>&1 &";
        const int rc = system(cmd.c_str());
        std::string o = "{\"ok\":";
        o += rc == 0 ? "true" : "false";
        o += '}';
        send(fd, rc == 0 ? "200 OK" : "500 Internal Server Error",
             "application/json", o.data(), o.size());
        return;
    }
    if (url == "/art/refetch") {
        // Re-acquire posters on demand. The boot backfill has a time budget and
        // is skipped item by item when it fails, so a card that came up before
        // the clock was valid had no way to ask again without a reboot. This is
        // that ask: the same job, detached, with the clock gate inside it.
        const char *home = getenv("HOME");
        const std::string run =
            std::string(home && *home ? home : "/home/pi") + "/.unplugged/run";
        const std::string cmd =
            "mkdir -p '" + run + "' && LIBRARY_SRC=/home/pi/shell ART_WAIT=900 "
            "setsid nice -n 19 python3 /home/pi/shell/art_backfill.py "
            ">>'" + run + "/art.log' 2>&1 &";
        const int rc = system(cmd.c_str());
        std::string o = "{\"ok\":";
        o += rc == 0 ? "true" : "false";
        o += '}';
        send(fd, rc == 0 ? "200 OK" : "500 Internal Server Error",
             "application/json", o.data(), o.size());
        return;
    }
    if (url == "/source/add") {
        const std::string type = param(query, "type");
        const std::string name = param(query, "name");
        std::string err;
        if (!source_type_enabled(type))
            err = "that source type is not available yet";
        else if (!share_name_ok(name))
            err = "name must be 1-24 letters, digits, - or _";
        else if (query.find('|') != std::string::npos ||
                 query.find('\n') != std::string::npos ||
                 query.find('\r') != std::string::npos)
            err = "invalid characters in the fields";
        if (!err.empty()) {
            std::string o = "{\"ok\":false,\"error\":";
            jstr(o, err.c_str());
            o += '}';
            send(fd, "400 Bad Request", "application/json", o.data(), o.size());
            return;
        }
        Source s;
        s.type = type;
        s.name = name;
        // The whole query is the type's field set; the helper decodes it with
        // the type manifest's field names.
        s.params = query;
        auto v = read_sources();
        bool replaced = false;
        for (auto &x : v)
            if (x.name == s.name) { x = s; replaced = true; }
        if (!replaced) v.push_back(s);
        if (!write_sources(v)) {
            const char *e = "{\"ok\":false,\"error\":\"cannot save sources\"}";
            send(fd, "500 Internal Server Error", "application/json", e, strlen(e));
            return;
        }
        system("setsid sudo -n systemctl restart unplugged-sources.service "
               ">/dev/null 2>&1 &");
        const char *ok = "{\"ok\":true}";
        send(fd, "200 OK", "application/json", ok, strlen(ok));
        return;
    }
    if (url == "/source/remove") {
        const std::string name = param(query, "name");
        auto v = read_sources();
        std::vector<Source> keep;
        for (const auto &x : v)
            if (x.name != name) keep.push_back(x);
        if (keep.size() == v.size()) {
            const char *e = "{\"ok\":false,\"error\":\"no such source\"}";
            send(fd, "400 Bad Request", "application/json", e, strlen(e));
            return;
        }
        if (!write_sources(keep)) {
            const char *e = "{\"ok\":false,\"error\":\"cannot save sources\"}";
            send(fd, "500 Internal Server Error", "application/json", e, strlen(e));
            return;
        }
        system("setsid sudo -n systemctl restart unplugged-sources.service "
               ">/dev/null 2>&1 &");
        const char *ok = "{\"ok\":true}";
        send(fd, "200 OK", "application/json", ok, strlen(ok));
        return;
    }
    // WI-FI. NetworkManager is the source of truth; these three calls are the
    // whole control surface. The password arrives in the POST body and is
    // handed to the helper on stdin — it is never read back out of NM.
    if (url == "/wifi/scan") {
        const std::string o = wifi_scan_json();
        send(fd, "200 OK", "application/json", o.data(), o.size());
        return;
    }
    if (url == "/wifi/connect") {
        const std::string ssid = param(query, "ssid");
        const std::string psk = param(query, "psk");
        std::string err;
        if (!wifi_connect(ssid, psk, &err)) {
            std::string o = "{\"ok\":false,\"error\":";
            jstr(o, err.c_str());
            o += '}';
            send(fd, "400 Bad Request", "application/json", o.data(), o.size());
            return;
        }
        // The join runs in the background and can take up to 45 s; the page
        // watches `wifi.pending` in /state instead of holding this socket.
        const char *ok = "{\"ok\":true,\"state\":\"connecting\"}";
        send(fd, "200 OK", "application/json", ok, strlen(ok));
        return;
    }
    if (url == "/wifi/forget") {
        const std::string ssid = param(query, "ssid");
        std::string err;
        const bool ok = wifi_forget(ssid, &err);
        std::string o = "{\"ok\":";
        o += ok ? "true" : "false";
        if (!ok) {
            o += ",\"error\":";
            jstr(o, err.c_str());
        }
        o += '}';
        send(fd, ok ? "200 OK" : "400 Bad Request", "application/json",
             o.data(), o.size());
        return;
    }
    // SUPPORT BUNDLES. Built in RAM on request and served straight out, so the
// disk is never written and the box needs no USB stick to be diagnosed.
    //   /diagnostics.tar.gz  logs, state, settings, DRM and capture state
    //   /settings.tar.gz     settings + presets + hidden list, for a backup
    if (url == "/diagnostics.tar.gz" || url == "/settings.tar.gz") {
        const char *script = getenv("SH_BUNDLE_SCRIPT");
        if (!script) script =
            url == "/diagnostics.tar.gz" ? "/home/pi/shell/diag_bundle.sh"
                                         : "/home/pi/shell/settings_backup.sh";
        const char *out = url == "/diagnostics.tar.gz"
                              ? "/home/pi/.unplugged/run/diagnostics.tar.gz"
                              : "/home/pi/.unplugged/run/settings.tar.gz";
        char cmd[512];
        snprintf(cmd, sizeof cmd, "%s %s %s >/dev/null 2>&1", script,
                 url == "/settings.tar.gz" ? "backup" : "", out);
        const int rc = system(cmd);
        std::string body = read_file(out);
        if (rc != 0 || body.empty()) {
            const char *e = "{\"error\":\"bundle failed\"}";
            send(fd, "500 Internal Server Error", "application/json", e,
                 strlen(e));
            return;
        }
        send(fd, "200 OK", "application/gzip", body.data(), body.size());
        return;
    }
    // RESTORE: the body is the settings archive itself (binary, already read by
    // handle()). Validated and applied by the script, which snapshots what it
    // replaces and restarts the service.
    // A SIGNED UPDATE BUNDLE uploaded from the page. The upload is only a
// TRANSPORT: the updater verifies the manifest signature against the
// image-side key before anything is installed, so an unsigned or tampered
// bundle is refused no matter who posts it. One bundle at a time; the file
// lands under the shell's run dir and the updater service applies it.
    if (url == "/update_upload") {
        const size_t kMin = 64 * 1024, kMax = 64u << 20;
        if (body.size() < kMin || body.size() > kMax) {
            const char *e = "{\"ok\":false,\"error\":\"upload the signed "
                            "bundle (.tgz), 64 KB - 64 MB\"}";
            send(fd, "400 Bad Request", "application/json", e, strlen(e));
            return;
        }
        const char *home = getenv("HOME");
        const std::string dir =
            std::string(home && *home ? home : "/home/pi") + "/.unplugged/run";
        mkdir(dir.c_str(), 0755);
        const std::string path = dir + "/update_upload.tgz";
        FILE *uf = fopen(path.c_str(), "wb");
        if (!uf) {
            const char *e = "{\"ok\":false,\"error\":\"cannot stage the upload\"}";
            send(fd, "500 Internal Server Error", "application/json", e,
                 strlen(e));
            return;
        }
        const bool wrote = fwrite(body.data(), 1, body.size(), uf) == body.size();
        fclose(uf);
        if (!wrote) {
            remove(path.c_str());
            const char *e = "{\"ok\":false,\"error\":\"short write\"}";
            send(fd, "500 Internal Server Error", "application/json", e,
                 strlen(e));
            return;
        }
        FILE *rf = fopen((dir + "/update_request").c_str(), "w");
        if (!rf) {
            const char *e = "{\"ok\":false,\"error\":\"cannot queue the update\"}";
            send(fd, "500 Internal Server Error", "application/json", e,
                 strlen(e));
            return;
        }
        fprintf(rf, "bundle\n%s\n", path.c_str());
        fclose(rf);
        run_output("sudo -n systemctl start unplugged-update.service 2>&1");
        const char *ok = "{\"ok\":true}";
        send(fd, "200 OK", "application/json", ok, strlen(ok));
        return;
    }
    if (url == "/restore") {
        if (body.size() < 32) {
            const char *e = "{\"ok\":false,\"error\":\"empty body\"}";
            send(fd, "400 Bad Request", "application/json", e, strlen(e));
            return;
        }
        const char *path = "/home/pi/.unplugged/run/restore.tar.gz";
        FILE *f = fopen(path, "wb");
        if (!f) {
            const char *e = "{\"ok\":false,\"error\":\"cannot stage\"}";
            send(fd, "500 Internal Server Error", "application/json", e,
                 strlen(e));
            return;
        }
        fwrite(body.data(), 1, body.size(), f);
        fclose(f);
        char cmd[512];
        snprintf(cmd, sizeof cmd,
                 "/home/pi/shell/settings_backup.sh restore %s 2>/dev/null",
                 path);
        std::string reply = run_output(cmd);
        if (reply.empty()) reply = "{\"ok\":false,\"error\":\"restore failed\"}";
        send(fd, "200 OK", "application/json", reply.data(), reply.size());
        return;
    }
    // WHERE THE UPDATER IS. The root helper writes one line per phase
    // (downloading / signature ok / installing / restarting / ok / rolled
    // back); the page shows it while an update runs. Read-only, no auth: the
    // same box already serves its entire settings surface here.
    if (url == "/update_status") {
        std::string line = read_file("/run/unplugged-update/status");
        while (!line.empty() && (line.back() == '\n' || line.back() == '\r'))
            line.pop_back();
        std::string o = "{\"status\":";
        jstr(o, line.c_str());
        o += "}";
        send(fd, "200 OK", "application/json", o.data(), o.size());
        return;
    }
    // The last PNG snapshot. The player's VO writes it on request; the page
    // shows it in an overlay with a download link.
    if (url == "/snapshot.png") {
        const char *p = getenv("SH_SNAP_PATH");
        if (!p || !*p) p = "/tmp/zion_snap.png";
        std::string body = read_file(p);
        if (body.empty()) {
            const char *e = "{\"error\":\"no snapshot yet\"}";
            send(fd, "404 Not Found", "application/json", e, strlen(e));
        } else {
            send(fd, "200 OK", "image/png", body.data(), body.size());
        }
        return;
    }
    // Static asset from the page directory (images, styles, scripts).
    if (safe_asset_path(url)) {
        std::string file = std::string(www_) + url;
        std::string body = read_file(file.c_str());
        if (!body.empty()) {
            send(fd, "200 OK", ctype_for(url.c_str()), body.data(),
                 body.size());
            return;
        }
    }
    const char *nf = "{\"error\":\"not found\"}";
    send(fd, "404 Not Found", "application/json", nf, strlen(nf));
}