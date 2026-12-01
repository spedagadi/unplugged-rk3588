#include "wifi.h"

#include <fcntl.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

// Where the two helper scripts live. The board runs the shell from
// /home/pi/shell; a test tree can point SH_WIFI_CTL elsewhere.
static std::string ctl_path() {
    const char *p = getenv("SH_WIFI_CTL");
    if (p && *p) return p;
    return "/home/pi/shell/wifi_ctl.sh";
}

static char **argv_of(const std::vector<std::string> &a,
                      std::vector<char *> *store) {
    store->clear();
    for (const auto &s : a) store->push_back(const_cast<char *>(s.c_str()));
    store->push_back(nullptr);
    return store->data();
}

// Run and collect stdout. stderr is discarded: the scripts report through
// their output and their exit status, and a failing nmcli would otherwise
// fill the journal with the same warning every second.
static bool run_capture(const std::vector<std::string> &argv, std::string *out,
                        unsigned timeoutSec) {
    int pfd[2];
    if (pipe(pfd) != 0) return false;
    const pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return false;
    }
    if (pid == 0) {
        dup2(pfd[1], STDOUT_FILENO);
        const int nul = open("/dev/null", O_WRONLY);
        if (nul >= 0) dup2(nul, STDERR_FILENO);
        close(pfd[0]);
        close(pfd[1]);
        // An alarm survives exec and kills a hung helper; SIGALRM's default
        // action is re-installed by exec, so no handler is needed.
        if (timeoutSec) alarm(timeoutSec);
        std::vector<char *> a;
        execv(argv[0].c_str(), argv_of(argv, &a));
        _exit(127);
    }
    close(pfd[1]);
    if (out) out->clear();
    char buf[4096];
    ssize_t n;
    while ((n = read(pfd[0], buf, sizeof buf)) > 0) {
        if (!out) continue;
        if (out->size() > (1u << 20)) break;   // a runaway helper cannot eat RAM
        out->append(buf, (size_t)n);
    }
    close(pfd[0]);
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
    }
    return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

// Fork a helper that outlives this request. `input`, when given, is written to
// its stdin: the Wi-Fi password goes that way so it is not in the board's own
// process list (nmcli still takes it on its own argv — that is NM's interface).
static bool run_detached(const std::vector<std::string> &argv,
                         const char *input) {
    int in_pfd[2] = {-1, -1};
    if (input) {
        if (pipe(in_pfd) != 0) return false;
    }
    const pid_t pid = fork();
    if (pid < 0) {
        if (input) {
            close(in_pfd[0]);
            close(in_pfd[1]);
        }
        return false;
    }
    if (pid == 0) {
        setsid();   // its own session: an app restart must not kill the join
        if (input) dup2(in_pfd[0], STDIN_FILENO);
        const int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
        }
        std::vector<char *> a;
        execv(argv[0].c_str(), argv_of(argv, &a));
        _exit(127);
    }
    if (input) {
        close(in_pfd[0]);
        const size_t len = strlen(input);
        size_t off = 0;
        while (off < len) {
            const ssize_t w = write(in_pfd[1], input + off, len - off);
            if (w <= 0) break;
            off += (size_t)w;
        }
        close(in_pfd[1]);
    }
    return true;
}

bool wifi_status(WifiStatus *out) {
    *out = WifiStatus();
    std::string o;
    if (!run_capture({ctl_path(), "status"}, &o, 8)) return false;
    size_t p = 0;
    while (p < o.size()) {
        size_t e = o.find('\n', p);
        if (e == std::string::npos) e = o.size();
        const std::string line = o.substr(p, e - p);
        p = e + 1;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        if (k == "present") out->present = atoi(v.c_str()) != 0;
        else if (k == "if") out->ifname = v;
        else if (k == "state") out->state = v;
        else if (k == "ssid") out->ssid = v;
        else if (k == "ip") out->ip = v;
        else if (k == "sec") out->sec = v;
        else if (k == "pending") out->pending = v;
        else if (k == "signal") out->signal = atoi(v.c_str());
    }
    return true;
}

std::string wifi_scan_json() {
    std::string o;
    // The rescan itself waits ~3 s for the driver's scan to land; the alarm
    // bounds a driver that never finishes one.
    if (!run_capture({ctl_path(), "scan"}, &o, 25) || o.find('{') == std::string::npos)
        return "{\"error\":\"scan failed\"}";
    return o;
}

bool wifi_connect(const std::string &ssid, const std::string &psk,
                  std::string *err) {
    if (ssid.empty()) {
        if (err) *err = "missing ssid";
        return false;
    }
    // No secret in argv: the script reads both lines from stdin.
    const std::string input = ssid + "\n" + psk + "\n";
    if (!run_detached({ctl_path(), "connect"}, input.c_str())) {
        if (err) *err = "could not start the join";
        return false;
    }
    return true;
}

bool wifi_forget(const std::string &ssid, std::string *err) {
    if (ssid.empty()) {
        if (err) *err = "missing ssid";
        return false;
    }
    std::string o;
    if (!run_capture({ctl_path(), "forget", ssid}, &o, 20)) {
        if (err) *err = o.empty() ? "could not forget the network" : o;
        return false;
    }
    return true;
}