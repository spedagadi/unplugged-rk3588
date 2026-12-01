// Board shim: ml_features.cpp is copied verbatim from the DirectX renderer so
// the feature vector stays bit-identical. This stands in for MPC-BE's precompiled
// header, which only supplies the standard library.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

// Windows-isms the extractor uses. LONG is 32-bit on Windows even on x64.
#ifndef ZeroMemory
#define ZeroMemory(dest, size) std::memset((dest), 0, (size))
#endif
typedef int32_t LONG;
inline LONG InterlockedIncrement(LONG *p) { return ++(*p); }