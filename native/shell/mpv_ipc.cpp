#include "mpv_ipc.h"

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

// mpv replies are one JSON object per line:
//   {"data":<scalar|array|object>,"error":"success","request_id":3}
// We only ever read a scalar back, so the parser has to find `"data":` and then
// the value that follows — no full JSON tree needed.
bool parse_scalar(const std::string &line, std::string *out) {
    const size_t d = line.find("\"data\":");
    if (d == std::string::npos) return false;
    size_t i = d + 7;
    while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) i++;
    if (i >= line.size()) return false;
    if (line[i] == '"') {
        std::string s;
        for (i++; i < line.size() && line[i] != '"'; i++) {
            if (line[i] == '\\' && i + 1 < line.size()) {
                const char c = line[++i];
                s += (c == 'n') ? '\n' : (c == 't') ? '\t' : c;
            } else {
                s += line[i];
            }
        }
        *out = s;
        return true;
    }
    if (line.compare(i, 4, "null") == 0) return false;
    const size_t end = line.find_first_of(",}", i);
    *out = line.substr(i, (end == std::string::npos ? line.size() : end) - i);
    return true;
}

std::string json_escape(const char *s) {
    std::string o;
    for (const char *p = s ? s : ""; *p; p++) {
        if (*p == '"' || *p == '\\') o += '\\';
        if ((unsigned char)*p < 0x20) continue;
        o += *p;
    }
    return o;
}

}  // namespace

bool MpvIpc::open(const char *path, int timeoutMs) {
    std::lock_guard<std::mutex> lock(mu_);
    close_locked();
    if (!path || !*path) return false;
    for (int waited = 0; waited <= timeoutMs; waited += 100) {
        int fd = socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0) return false;
        sockaddr_un a{};
        a.sun_family = AF_UNIX;
        snprintf(a.sun_path, sizeof a.sun_path, "%s", path);
        if (connect(fd, (sockaddr *)&a, sizeof a) == 0) {
            // A silent player must not hang the UI thread. `ao-reload` blocks mpv's
    // core for as long as the audio output takes to reopen, so this has to be
    // generous — too short and every audio-mode change kills the socket.
            timeval tv{};
            tv.tv_sec = 12;
            setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
            setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
            fd_ = fd;
            buf_.clear();
            return true;
        }
        ::close(fd);
        usleep(100 * 1000);
    }
    return false;
}

void MpvIpc::close() {
    std::lock_guard<std::mutex> lock(mu_);
    close_locked();
}

void MpvIpc::close_locked() {
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
    buf_.clear();
}

bool MpvIpc::ok() const {
    std::lock_guard<std::mutex> lock(mu_);
    return fd_ >= 0;
}

int MpvIpc::request(const char *json, std::string *reply) {
    std::lock_guard<std::mutex> lock(mu_);
    if (fd_ < 0) return -1;
    std::string line(json);
    if (line.empty() || line.back() != '}') return -1;
    line.pop_back();
    const int want = nextId_++;
    line += ",\"request_id\":" + std::to_string(want) + "}";
    line += '\n';
    size_t off = 0;
    while (off < line.size()) {
        const ssize_t n = send(fd_, line.data() + off, line.size() - off, 0);
        if (n <= 0) {
            close_locked();
            return -1;
        }
        off += (size_t)n;
    }
    // Read whole lines; the reply we want carries request_id == want.
    for (int guard = 0; guard < 64; guard++) {
        size_t nl;
        while ((nl = buf_.find('\n')) == std::string::npos) {
            char tmp[4096];
            const ssize_t n = recv(fd_, tmp, sizeof tmp, 0);
            if (n <= 0) {
                close_locked();
                return -1;
            }
            buf_.append(tmp, (size_t)n);
            if (buf_.size() > 1 << 20) buf_.clear();   // runaway: start over
        }
        const std::string one = buf_.substr(0, nl);
        buf_.erase(0, nl + 1);
        // request_id only exists on replies; events have "event".
        const size_t rid = one.find("\"request_id\":");
        if (rid == std::string::npos) continue;
        if (atoi(one.c_str() + rid + 13) != want) continue;
        *reply = one;
        return 0;
    }
    return -1;
}

bool MpvIpc::get_number(const char *prop, double *out) {
    char cmd[512];
    snprintf(cmd, sizeof cmd,
             "{\"command\":[\"get_property\",\"%s\"]}", prop);
    std::string reply;
    if (request(cmd, &reply) != 0) return false;
    if (reply.find("\"error\":\"success\"") == std::string::npos) return false;
    std::string v;
    if (!parse_scalar(reply, &v)) return false;
    if (out) *out = atof(v.c_str());
    return true;
}

bool MpvIpc::get_string(const char *prop, std::string *out) {
    char cmd[512];
    snprintf(cmd, sizeof cmd,
             "{\"command\":[\"get_property\",\"%s\"]}", prop);
    std::string reply;
    if (request(cmd, &reply) != 0) return false;
    if (reply.find("\"error\":\"success\"") == std::string::npos) return false;
    std::string v;
    if (!parse_scalar(reply, &v)) return false;
    if (out) *out = v;
    return true;
}

bool MpvIpc::set_string(const char *prop, const char *value) {
    char cmd[1024];
    snprintf(cmd, sizeof cmd,
             "{\"command\":[\"set_property\",\"%s\",\"%s\"]}",
             prop, json_escape(value).c_str());
    std::string reply;
    if (request(cmd, &reply) != 0) return false;
    return reply.find("\"error\":\"success\"") != std::string::npos;
}

bool MpvIpc::expand_text(const char *text, std::string *out) {
    const std::string cmd = "{\"command\":[\"expand-text\",\"" +
                            json_escape(text) + "\"]}";
    std::string reply;
    return request(cmd.c_str(), &reply) == 0 &&
           reply.find("\"error\":\"success\"") != std::string::npos &&
           parse_scalar(reply, out);
}

bool MpvIpc::set_number(const char *prop, double value) {
    char cmd[512];
    snprintf(cmd, sizeof cmd,
             "{\"command\":[\"set_property\",\"%s\",%.6f]}", prop, value);
    std::string reply;
    if (request(cmd, &reply) != 0) return false;
    return reply.find("\"error\":\"success\"") != std::string::npos;
}

bool MpvIpc::command(const char *name) {
    char cmd[256];
    snprintf(cmd, sizeof cmd, "{\"command\":[\"%s\"]}", name);
    std::string reply;
    if (request(cmd, &reply) != 0) return false;
    return reply.find("\"error\":\"success\"") != std::string::npos;
}

// Fire and forget: "async" tells mpv not to reply at all. Used for commands
// that take seconds to complete (ao-reload tears the audio output down and
// reopens it) — waiting for the reply would stall the control surface.
bool MpvIpc::command_async(const char *name) {
    std::lock_guard<std::mutex> lock(mu_);
    if (fd_ < 0) return false;
    char cmd[256];
    const int n = snprintf(cmd, sizeof cmd,
                           "{\"command\":[\"%s\"],\"async\":true}\n", name);
    size_t off = 0;
    while (off < (size_t)n) {
        const ssize_t w = send(fd_, cmd + off, (size_t)n - off, 0);
        if (w <= 0) {
            close_locked();
            return false;
        }
        off += (size_t)w;
    }
    return true;
}

bool MpvIpc::command_async_args(const char *name,
                                std::initializer_list<const char *> args) {
    std::lock_guard<std::mutex> lock(mu_);
    if (fd_ < 0) return false;
    std::string cmd = "{\"command\":[\"";
    cmd += name;
    cmd += "\"";
    for (const char *a : args) {
        cmd += ",\"";
        for (const char *p = a; p && *p; p++) {
            if (*p == '"' || *p == '\\') cmd += '\\';
            cmd += *p;
        }
        cmd += "\"";
    }
    cmd += "],\"async\":true}\n";
    size_t off = 0;
    while (off < cmd.size()) {
        const ssize_t w = send(fd_, cmd.data() + off, cmd.size() - off, 0);
        if (w <= 0) {
            close_locked();
            return false;
        }
        off += (size_t)w;
    }
    return true;
}

bool MpvIpc::seek(double seconds, bool relative, bool exact) {
    char cmd[256];
    const char *flags = relative ? (exact ? "relative+exact" : "relative")
                                 : (exact ? "absolute+exact" : "absolute");
    snprintf(cmd, sizeof cmd,
             "{\"command\":[\"seek\",%.3f,\"%s\"]}", seconds, flags);
    std::string reply;
    if (request(cmd, &reply) != 0) return false;
    return reply.find("\"error\":\"success\"") != std::string::npos;
}

// Fire and forget, with `"async":true`: mpv acknowledges nothing, so the caller
// returns as soon as the command is in the socket. This is the whole point of
// the async path — a synchronous command blocks on mpv's core, and during a
// seek an opened audio device or a stalled demux that is seconds, not
// milliseconds. The transport must not be hostage to the file.
bool MpvIpc::send_async(const std::string &json) {
    std::lock_guard<std::mutex> lock(mu_);
    if (fd_ < 0) return false;
    if (json.empty() || json.back() != '}') return false;
    std::string line(json);
    line.pop_back();
    line += ",\"async\":true}\n";
    size_t off = 0;
    while (off < line.size()) {
        const ssize_t w = send(fd_, line.data() + off, line.size() - off, 0);
        if (w <= 0) {
            close_locked();
            return false;
        }
        off += (size_t)w;
    }
    return true;
}

bool MpvIpc::seek_async(double seconds) {
    char cmd[256];
    snprintf(cmd, sizeof cmd,
             "{\"command\":[\"seek\",%.3f,\"absolute+exact\"]}", seconds);
    return send_async(cmd);
}

bool MpvIpc::set_string_async(const char *prop, const char *value) {
    char cmd[1024];
    snprintf(cmd, sizeof cmd,
             "{\"command\":[\"set_property\",\"%s\",\"%s\"]}",
             prop, json_escape(value).c_str());
    return send_async(cmd);
}

// mpv's own read-modify-write (`add`), so volume needs no get_property first:
// one command instead of two, and no window for a second press to interleave.
bool MpvIpc::add_async(const char *prop, double delta) {
    char cmd[512];
    snprintf(cmd, sizeof cmd, "{\"command\":[\"add\",\"%s\",%.3f}]}",
             prop, delta);
    return send_async(cmd);
}

bool MpvIpc::chapter_step(int dir) {
    char cmd[256];
    snprintf(cmd, sizeof cmd,
             "{\"command\":[\"add\",\"chapter\",%d]}", dir);
    std::string reply;
    if (request(cmd, &reply) != 0) return false;
    return reply.find("\"error\":\"success\"") != std::string::npos;
}

bool MpvIpc::show_text(const char *text, int ms) {
    char cmd[512];
    snprintf(cmd, sizeof cmd,
             "{\"command\":[\"show-text\",\"%s\",%d]}",
             json_escape(text).c_str(), ms);
    std::string reply;
    if (request(cmd, &reply) != 0) return false;
    return reply.find("\"error\":\"success\"") != std::string::npos;
}

bool MpvIpc::cycle(const char *prop) {
    char cmd[256];
    snprintf(cmd, sizeof cmd,
             "{\"command\":[\"cycle\",\"%s\"]}", prop);
    std::string reply;
    if (request(cmd, &reply) != 0) return false;
    return reply.find("\"error\":\"success\"") != std::string::npos;
}

bool MpvIpc::set_bool(const char *prop, bool value) {
    char cmd[512];
    snprintf(cmd, sizeof cmd,
             "{\"command\":[\"set_property\",\"%s\",%s]}",
             prop, value ? "true" : "false");
    std::string reply;
    if (request(cmd, &reply) != 0) return false;
    return reply.find("\"error\":\"success\"") != std::string::npos;
}