#pragma once

#include <cmath>

namespace uq {

enum class VpProfile { Acquiring, FullQuality, Cinema, Balanced, Lean, StrictLean };

inline VpProfile vp_profile(int width, int height, double fps) {
    if (width <= 0 || height <= 0 || !std::isfinite(fps) || fps <= 0)
        return VpProfile::Acquiring;
    if (fps > 60.1) return VpProfile::StrictLean;
    if (width < 3840 || height < 2160) return VpProfile::FullQuality;
    if (fps <= 25.1) return VpProfile::Cinema;
    if (fps <= 30.1) return VpProfile::Balanced;
    if (fps <= 50.1) return VpProfile::Lean;
    return VpProfile::StrictLean;
}

inline const char *vp_profile_name(VpProfile p) {
    switch (p) {
        case VpProfile::Acquiring: return "Safe acquisition";
        case VpProfile::FullQuality: return "Full Quality";
        case VpProfile::Cinema: return "Cinema Quality (4K24/25)";
        case VpProfile::Balanced: return "Balanced (4K30)";
        case VpProfile::Lean: return "Lean (4K50)";
        case VpProfile::StrictLean: return "Strict Lean (4K60; unqualified)";
    }
    return "Unknown";
}

} // namespace uq
