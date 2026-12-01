// Board shim for MPC-BE's Utils/Util.h. The extractor only uses DLog there, and
// only for one clamp diagnostic, so a no-op keeps the port faithful.
#pragma once

#include <cstdarg>

template <typename... Args>
inline void DLog(const wchar_t *fmt, Args &&...) {
    (void)fmt;
}