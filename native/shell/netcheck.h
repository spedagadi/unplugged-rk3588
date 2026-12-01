// Reachability for network sources.
//
// One implementation, used by the play guard (unplugged_shell.cpp) and by the
// Device page (/sources in http_api.cpp): a source's verdict must not depend on
// which of the two asks.
//
// A Plex title is a URL, not a file, so "is the source there?" cannot be a
// stat(): it is a short TCP connect to the server that owns the row. The mount
// table answers for SMB/NFS, which do have a path.
#pragma once

#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace uq {

// sources.conf stores each source's fields as the percent-encoded query the
// page posted ("server=192.0.2.10%3A32400"). Percent-decoding is NOT
// optional: a parser that forgets it probes a hostname with "%3A" in it and
// declares a healthy server unreachable — which is exactly how a Plex title was
// refused while the same source row said "connected".
inline std::string url_decode(const std::string &s) {
    std::string o;
    o.reserve(s.size());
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

// Non-blocking connect with a deadline. "host:port", or a bare host (32400).
inline bool tcp_reachable(const std::string &hostport, int timeout_ms) {
    std::string host = hostport;
    int port = 32400;
    const size_t colon = hostport.rfind(':');
    if (colon != std::string::npos && colon + 1 < hostport.size()) {
        port = atoi(hostport.c_str() + colon + 1);
        host = hostport.substr(0, colon);
    }
    if (host.empty()) return false;
    addrinfo hints{};
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_family = AF_UNSPEC;
    addrinfo *res = nullptr;
    char portstr[16];
    snprintf(portstr, sizeof portstr, "%d", port);
    if (getaddrinfo(host.c_str(), portstr, &hints, &res) != 0) return false;
    bool ok = false;
    for (addrinfo *p = res; p && !ok; p = p->ai_next) {
        const int fd = socket(p->ai_family,
                              p->ai_socktype | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (fd < 0) continue;
        const int rc = connect(fd, p->ai_addr, p->ai_addrlen);
        if (rc == 0) {
            ok = true;
        } else if (errno == EINPROGRESS) {
            pollfd pf{fd, POLLOUT, 0};
            if (poll(&pf, 1, timeout_ms) > 0) {
                int err = 0;
                socklen_t el = sizeof err;
                getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el);
                ok = err == 0;
            }
        }
        close(fd);
    }
    freeaddrinfo(res);
    return ok;
}

// The "server" field of one source line in ~/.unplugged/sources.conf.
inline std::string plex_server_for(const std::string &name) {
    const char *home = getenv("HOME");
    const std::string conf =
        std::string(home && *home ? home : "/home/pi") +
        "/.unplugged/sources.conf";
    FILE *f = fopen(conf.c_str(), "r");
    if (!f) return std::string();
    const std::string prefix = "plex|" + name + "|";
    std::string query;
    char line[4096];
    while (fgets(line, sizeof line, f)) {
        const std::string s(line);
        if (s.rfind(prefix, 0) == 0) {
            query = s.substr(prefix.size());
            while (!query.empty() &&
                   (query.back() == '\n' || query.back() == '\r'))
                query.pop_back();      // the line terminator is not a value
            break;
        }
    }
    fclose(f);
    const std::string key = "server=";
    size_t p = 0;
    while (p < query.size()) {
        size_t e = query.find('&', p);
        if (e == std::string::npos) e = query.size();
        if (query.compare(p, key.size(), key) == 0)
            return url_decode(query.substr(p + key.size(), e - p - key.size()));
        p = e + 1;
    }
    return std::string();
}

// "plex:<source>:<part key>" -> is the source configured AND answering?
inline bool plex_path_reachable(const std::string &path, int timeout_ms = 400) {
    if (path.rfind("plex:", 0) != 0) return false;
    const size_t colon = path.find(':', 5);
    if (colon == std::string::npos) return false;
    const std::string server = plex_server_for(path.substr(5, colon - 5));
    if (server.empty()) return false;
    return tcp_reachable(server, timeout_ms);
}

}  // namespace uq