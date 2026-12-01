// LAN control surface for the media shell: one page (the virtual IR remote)
// plus a JSON status feed. Button presses are QUEUED, never executed on the
// HTTP thread — the shell drains them in its main loop and replays them as the
// same key events the keyboard produces, so every input source shares one map.
#pragma once

#include <atomic>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

class RemoteServer {
public:
    ~RemoteServer() { stop(); }

    bool start(int port, const std::string &wwwDir);
    void stop();

    // UI thread: take the next queued action ("up", "ok", "snapshot", …).
    bool pop(std::string *action);

    // UI thread: what /state reports (selected row, now playing, position).
    struct Status {
        std::string selected;   // highlighted library title
        std::string title;      // now-playing title
        double pos = 0, dur = 0;
        bool playing = false, paused = false;
        int view = 0;
    };
    void publish(const Status &s);

private:
    void loop();
    void handle(int fd);
    void send(int fd, const char *code, const char *ctype,
              const std::string &body);
    std::string readFile(const std::string &path) const;

    int port_ = 0;
    std::string www_;
    int listenFd_ = -1;
    std::atomic<bool> run_{false};
    std::thread accept_;

    mutable std::mutex actionMu_;
    std::deque<std::string> actions_;

    mutable std::mutex statusMu_;
    Status status_;
};