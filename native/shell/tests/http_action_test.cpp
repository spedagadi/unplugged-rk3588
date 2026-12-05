#include "../http_api.h"
#include "../router.h"

#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cassert>
#include <string>

static int unused_port() {
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    assert(fd >= 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    assert(bind(fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr) == 0);
    socklen_t len = sizeof addr;
    assert(getsockname(fd, reinterpret_cast<sockaddr *>(&addr), &len) == 0);
    close(fd);
    return ntohs(addr.sin_port);
}

static std::string request(int port, const std::string &target) {
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    assert(fd >= 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);
    assert(connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr) == 0);
    const std::string wire = "POST " + target +
        " HTTP/1.0\r\nHost: localhost\r\nContent-Length: 0\r\n\r\n";
    assert(send(fd, wire.data(), wire.size(), 0) ==
           static_cast<ssize_t>(wire.size()));
    std::string response;
    char buf[512];
    ssize_t n;
    while ((n = recv(fd, buf, sizeof buf, 0)) > 0) response.append(buf, n);
    assert(n == 0);
    close(fd);
    return response;
}

static std::string action(int port, const char *key, int value) {
    return request(port, "/action?key=" + std::string(key) +
                         "&value=" + std::to_string(value));
}

int main() {
    Router router;
    HttpApi api;
    const int port = unused_port();
    assert(api.start(&router, nullptr, port, nullptr));
    const std::string initialState = request(port, "/state");
    assert(initialState.find("\"gpuPct\":-1") != std::string::npos);
    assert(initialState.find("\"cpuPct\":-1") != std::string::npos);
    assert(initialState.find("\"gpuMHz\":-1") != std::string::npos);
    assert(initialState.find("\"cpuMHz\":-1") != std::string::npos);
    assert(action(port, "zion.enabled", 0).find("\"result\":0") != std::string::npos);
    assert(router.get("zion.enabled") == 0);
    assert(action(port, "zion.enabled", 1).find("\"result\":0") != std::string::npos);
    assert(router.get("zion.enabled") == 1);

    assert(action(port, "geo.nls", 1).find("\"result\":0") != std::string::npos);
    assert(router.get("geo.nls") == 1);
    assert(request(port, "/state").find("\"geo.nls\":1") != std::string::npos);
    assert(action(port, "geo.nls", 0).find("\"result\":0") != std::string::npos);
    assert(router.get("geo.nls") == 0);
    assert(action(port, "hdr.toneMap", 0).find("\"result\":0") != std::string::npos);
    assert(router.get("hdr.toneMap") == 0);
    assert(action(port, "zion.enabled", 0).find("\"result\":0") != std::string::npos);

    router.set_locked(true);
    assert(action(port, "zion.enabled", 1).find("\"result\":-4") != std::string::npos);
    assert(router.get("zion.enabled") == 0);
    assert(request(port, "/state").find("\"zion.enabled\":0") != std::string::npos);
    assert(request(port, "/preset?action=apply&name=Default").find(
               "\"ok\":false") != std::string::npos);
    api.stop();
}
