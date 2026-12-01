#include "remote_server.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {

std::string url_decode(const std::string &s) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '+') {
            o += ' ';
        } else if (s[i] == '%' && i + 2 < s.size()) {
            auto hex = [](char c) {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                return 0;
            };
            o += (char)(hex(s[i + 1]) * 16 + hex(s[i + 2]));
            i += 2;
        } else {
            o += s[i];
        }
    }
    return o;
}

std::string param(const std::string &query, const char *key) {
    const size_t klen = strlen(key);
    size_t p = 0;
    while (p <= query.size()) {
        size_t e = query.find('&', p);
        if (e == std::string::npos) e = query.size();
        const std::string kv = query.substr(p, e - p);
        if (kv.size() > klen && kv[klen] == '=' &&
            kv.compare(0, klen, key) == 0)
            return url_decode(kv.substr(klen + 1));
        p = e + 1;
    }
    return std::string();
}

void jstr(std::string &o, const std::string &s) {
    o += '"';
    for (char c : s) {
        if (c == '"' || c == '\\') o += '\\';
        if ((unsigned char)c < 0x20) continue;
        o += c;
    }
    o += '"';
}

}  // namespace

bool RemoteServer::start(int port, const std::string &wwwDir) {
    if (run_.load()) return true;
    port_ = port;
    www_ = wwwDir;
    listenFd_ = socket(AF_INET, SOCK_STREAM, 0);
    if (listenFd_ < 0) return false;
    int one = 1;
    setsockopt(listenFd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons((unsigned short)port);
    if (bind(listenFd_, (sockaddr *)&a, sizeof a) != 0 ||
        listen(listenFd_, 8) != 0) {
        close(listenFd_);
        listenFd_ = -1;
        return false;
    }
    run_.store(true);
    accept_ = std::thread([this] { loop(); });
    fprintf(stderr, "remote: http://0.0.0.0:%d/ (www %s)\n", port,
            www_.c_str());
    return true;
}

void RemoteServer::stop() {
    if (!run_.exchange(false)) return;
    if (listenFd_ >= 0) {
        shutdown(listenFd_, SHUT_RDWR);
        close(listenFd_);
        listenFd_ = -1;
    }
    if (accept_.joinable()) accept_.join();
}

void RemoteServer::loop() {
    while (run_.load()) {
        sockaddr_in peer{};
        socklen_t pl = sizeof peer;
        const int fd = accept(listenFd_, (sockaddr *)&peer, &pl);
        if (fd < 0) {
            if (!run_.load()) break;
            continue;
        }
        // One request per connection; the page opens a few, as browsers do.
        std::thread([this, fd] {
            handle(fd);
            close(fd);
        }).detach();
    }
}

bool RemoteServer::pop(std::string *action) {
    std::lock_guard<std::mutex> lk(actionMu_);
    if (actions_.empty()) return false;
    *action = actions_.front();
    actions_.pop_front();
    return true;
}

void RemoteServer::publish(const Status &s) {
    std::lock_guard<std::mutex> lk(statusMu_);
    status_ = s;
}

void RemoteServer::send(int fd, const char *code, const char *ctype,
                        const std::string &body) {
    char head[256];
    const int n = snprintf(head, sizeof head,
                           "HTTP/1.1 %s\r\nContent-Type: %s\r\n"
                           "Content-Length: %zu\r\nCache-Control: no-store\r\n"
                           "Connection: close\r\n\r\n",
                           code, ctype, body.size());
    if (write(fd, head, (size_t)n) < 0) return;
    size_t off = 0;
    while (off < body.size()) {
        const ssize_t w = write(fd, body.data() + off, body.size() - off);
        if (w <= 0) break;
        off += (size_t)w;
    }
}

std::string RemoteServer::readFile(const std::string &path) const {
    FILE *f = fopen(path.c_str(), "rb");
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
}

void RemoteServer::handle(int fd) {
    timeval tv{};
    tv.tv_sec = 3;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);

    std::string req;
    char buf[2048];
    size_t hdrEnd = std::string::npos;
    long contentLen = 0;
    for (;;) {
        const ssize_t n = read(fd, buf, sizeof buf);
        if (n <= 0) break;
        req.append(buf, (size_t)n);
        if (hdrEnd == std::string::npos) {
            hdrEnd = req.find("\r\n\r\n");
            if (hdrEnd != std::string::npos) {
                const char *cl = strcasestr(req.c_str(), "content-length:");
                if (cl && (size_t)(cl - req.c_str()) < hdrEnd)
                    contentLen = atol(cl + 15);
            }
        }
        if (hdrEnd != std::string::npos &&
            (long)(req.size() - (hdrEnd + 4)) >= contentLen)
            break;
        if (req.size() > 16384) break;
    }
    if (req.empty()) return;

    char method[16] = {0}, rawpath[1024] = {0};
    if (sscanf(req.c_str(), "%15s %1023s", method, rawpath) != 2) return;
    std::string url(rawpath), query;
    const size_t q = url.find('?');
    if (q != std::string::npos) {
        query = url.substr(q + 1);
        url = url.substr(0, q);
    }
    if (hdrEnd != std::string::npos && req.size() > hdrEnd + 4) {
        const std::string body = req.substr(hdrEnd + 4);
        if (!body.empty()) {
            if (!query.empty()) query += '&';
            query += body;
        }
    }

    if (url == "/" || url == "/remote") {
        const std::string act = param(query, "action");
        if (!act.empty()) {
            {
                std::lock_guard<std::mutex> lk(actionMu_);
                actions_.push_back(act);
            }
            const std::string o = "{\"ok\":true}";
            send(fd, "200 OK", "application/json", o);
            return;
        }
        std::string page = readFile(www_ + "/remote.html");
        if (page.empty())
            page = "<html><body>Unplugged: remote page missing at " + www_ +
                   "/remote.html</body></html>";
        send(fd, "200 OK", "text/html; charset=utf-8", page);
        return;
    }
    if (url == "/state") {
        Status s;
        {
            std::lock_guard<std::mutex> lk(statusMu_);
            s = status_;
        }
        std::string o = "{\"selected\":";
        jstr(o, s.selected);
        o += ",\"title\":";
        jstr(o, s.title);
        o += ",\"pos\":";
        o += std::to_string(s.pos);
        o += ",\"dur\":";
        o += std::to_string(s.dur);
        o += ",\"playing\":";
        o += s.playing ? "true" : "false";
        o += ",\"paused\":";
        o += s.paused ? "true" : "false";
        o += ",\"view\":";
        o += std::to_string(s.view);
        o += '}';
        send(fd, "200 OK", "application/json", o);
        return;
    }
    if (url == "/snapshot.png") {
        const char *p = getenv("UNPLUGGED_SNAPSHOT");
        std::string path = (p && *p) ? p : "/tmp/remote_snapshot.png";
        // mpv creates the file and then writes it; a request that lands
        // between the two reads an empty file. Wait for actual content.
        std::string body;
        for (int i = 0; i < 25; i++) {
            body = readFile(path);
            if (body.size() > 1024) break;
            usleep(100 * 1000);
        }
        if (body.size() <= 1024) {
            send(fd, "404 Not Found", "application/json",
                 "{\"error\":\"no snapshot\"}");
        } else {
            send(fd, "200 OK", "image/png", body);
        }
        return;
    }
    send(fd, "404 Not Found", "application/json", "{\"error\":\"not found\"}");
}