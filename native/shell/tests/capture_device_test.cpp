#include "../capture_device.h"

#include <cassert>
#include <cstdlib>
#include <cstring>

int main() {
    unsetenv("SH_VIDEO_DEVICE");
    assert(std::strcmp(uq::capture_device(), "/dev/video20") == 0);
    setenv("SH_VIDEO_DEVICE", "", 1);
    assert(std::strcmp(uq::capture_device(), "/dev/video20") == 0);
    setenv("SH_VIDEO_DEVICE", "/dev/video0", 1);
    assert(std::strcmp(uq::capture_device(), "/dev/video0") == 0);
}
