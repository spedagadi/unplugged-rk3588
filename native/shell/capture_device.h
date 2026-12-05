#pragma once

#include <cstdlib>

namespace uq {

inline const char *capture_device() {
    const char *device = std::getenv("SH_VIDEO_DEVICE");
    return device && *device ? device : "/dev/video20";
}

}  // namespace uq
