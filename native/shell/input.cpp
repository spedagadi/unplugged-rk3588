#include "input.h"

#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace {
bool test_bit(const unsigned long *bits, int bit) {
    return (bits[bit / (8 * sizeof(unsigned long))] >>
            (bit % (8 * sizeof(unsigned long)))) & 1ul;
}
}  // namespace

bool Input::open(int screen_w, int screen_h) {
    w_ = screen_w;
    h_ = screen_h;
    x_ = w_ / 2;
    y_ = h_ / 2;

    for (int i = 0; i < 32; i++) {
        char path[64];
        snprintf(path, sizeof path, "/dev/input/event%d", i);
        int fd = ::open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;

        unsigned long keys[KEY_MAX / (8 * sizeof(unsigned long)) + 2] = {0};
        unsigned long rels[REL_MAX / (8 * sizeof(unsigned long)) + 2] = {0};
        if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof keys), keys) < 0) {
            ::close(fd);
            continue;
        }
        ioctl(fd, EVIOCGBIT(EV_REL, sizeof rels), rels);

        bool has_left = test_bit(keys, BTN_LEFT);
        bool has_motion = test_bit(rels, REL_X);
        bool has_letters = test_bit(keys, KEY_A) || test_bit(keys, KEY_ENTER);
        if (!has_left && !has_letters) {   // power buttons etc.
            ::close(fd);
            continue;
        }
        Device d;
        d.fd = fd;
        d.mouse = has_left || has_motion;
        devices_.push_back(d);
        char name[128] = "?";
        ioctl(fd, EVIOCGNAME(sizeof name), name);
        printf("input: %s (%s)\n", path, name);
    }
    printf("input: %d device(s)\n", (int)devices_.size());
    return !devices_.empty();
}

void Input::poll_now(const std::function<void(const InputEvent &)> &fn) {
    for (auto &d : devices_) {
        struct input_event ev;
        while (::read(d.fd, &ev, sizeof ev) == (ssize_t)sizeof ev) {
            if (ev.type == EV_REL) {
                if (ev.code == REL_X) {
                    x_ = std::max(0, std::min(w_ - 1, x_ + ev.value * 2));
                    InputEvent e;
                    e.type = InputEvent::MOVE;
                    e.x = x_; e.y = y_;
                    fn(e);
                } else if (ev.code == REL_Y) {
                    y_ = std::max(0, std::min(h_ - 1, y_ + ev.value * 2));
                    InputEvent e;
                    e.type = InputEvent::MOVE;
                    e.x = x_; e.y = y_;
                    fn(e);
                } else if (ev.code == REL_WHEEL || ev.code == REL_HWHEEL) {
                    InputEvent e;
                    e.type = InputEvent::SCROLL;
                    e.code = ev.value;      // positive = wheel up
                    e.x = x_; e.y = y_;
                    fn(e);
                }
            } else if (ev.type == EV_KEY) {
                InputEvent e;
                if (ev.code == BTN_LEFT) {
                    e.type = InputEvent::BUTTON;
                    e.code = 1;
                    e.down = ev.value == 1;
                    e.x = x_; e.y = y_;
                    fn(e);
                } else if (ev.value == 1 || ev.value == 2) {
                    e.type = InputEvent::KEY;
                    e.code = ev.code;
                    e.down = true;
                    fn(e);
                }
            }
        }
    }
}

void Input::poll(int timeout_ms, const std::function<void(const InputEvent &)> &fn) {
    struct pollfd fds[32];
    int n = 0;
    for (auto &d : devices_) {
        fds[n].fd = d.fd;
        fds[n].events = POLLIN;
        fds[n].revents = 0;
        n++;
    }
    if (n == 0) return;
    if (::poll(fds, n, timeout_ms) <= 0) return;
    poll_now(fn);
}