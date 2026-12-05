#pragma once

namespace uq {

// Device health shared by the TV panel and web page.
struct HwStats {
    double gpuTempC = -1.0;   // -1 = the sensor is absent
    double cpuTempC = -1.0;
    int gpuPct = -1;          // devfreq load; -1 = unavailable
    int cpuPct = -1;          // /proc/stat utilisation, 1 s window
    long long gpuHz = -1;
    long long cpuHz = -1;     // fastest scaling_cur_freq
};
void hardware_stats(HwStats *out);

}  // namespace uq