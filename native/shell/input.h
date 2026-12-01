// Direct evdev input. There is no window system, so we read the devices
// ourselves: a wireless keyboard/mouse pair shows up as ordinary evdev nodes.
#pragma once

#include <functional>
#include <string>
#include <vector>

struct InputEvent {
    enum Type { MOVE, BUTTON, KEY, SCROLL } type;
    int x = 0, y = 0;      // MOVE: new cursor position
    int code = 0;          // KEY: Linux key code; BUTTON: 1 = left
    bool down = true;
};

class Input {
public:
    bool open(int screen_w, int screen_h);
    void poll(int timeout_ms, const std::function<void(const InputEvent &)> &fn);
    void poll_now(const std::function<void(const InputEvent &)> &fn);

    int cursor_x() const { return x_; }
    int cursor_y() const { return y_; }

private:
    struct Device {
        int fd = -1;
        bool mouse = false;
    };
    std::vector<Device> devices_;
    int w_ = 0, h_ = 0;
    int x_ = 0, y_ = 0;
};