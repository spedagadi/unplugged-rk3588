#include "ui_osd.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace uq {
namespace {

void read_file(const char *p, char *out, size_t n) {
    out[0] = 0;
    FILE *f = fopen(p, "rb");
    if (!f) return;
    size_t got = fread(out, 1, n - 1, f);
    out[got] = 0;
    fclose(f);
    for (size_t i = 0; i < got; i++)
        if (out[i] == '\n' || out[i] == '\r' || out[i] == 0) {
            out[i] = 0;
            break;
        }
}

int find_zone(const char *want) {
    for (int i = 0; i < 16; i++) {
        char p[96], t[64];
        snprintf(p, sizeof p, "/sys/class/thermal/thermal_zone%d/type", i);
        read_file(p, t, sizeof t);
        if (t[0] && strcmp(t, want) == 0) return i;
    }
    return -1;
}

double zone_temp(int z) {
    if (z < 0) return -1.0;
    char p[96];
    snprintf(p, sizeof p, "/sys/class/thermal/thermal_zone%d/temp", z);
    FILE *f = fopen(p, "r");
    if (!f) return -1.0;
    int v = -1;
    if (fscanf(f, "%d", &v) != 1) v = -1;
    fclose(f);
    return v > 0 ? v / 1000.0 : -1.0;
}

void gpu_stats(const char *const *paths, size_t count, int *pct, long long *hz) {
    *pct = -1;
    *hz = -1;
    for (size_t i = 0; i < count; i++) {
        char b[64];
        read_file(paths[i], b, sizeof b);
        int load;
        long long freq;
        if (sscanf(b, "%d@%lldHz", &load, &freq) == 2 &&
            load >= 0 && load <= 100 && freq > 0) {
            *pct = load;
            *hz = freq;
            return;
        }
    }
}

long long cpu_freq_max() {
    long long best = -1;
    for (int i = 0; i < 8; i++) {
        char p[96];
        snprintf(p, sizeof p,
                 "/sys/devices/system/cpu/cpufreq/policy%d/scaling_cur_freq", i);
        FILE *f = fopen(p, "r");
        if (!f) continue;
        long long v = 0;
        if (fscanf(f, "%lld", &v) == 1 && v > 0 && v > best) best = v;
        fclose(f);
    }
    return best;
}

}  // namespace

// CPU utilisation from /proc/stat deltas. Called once a second by the facts
// thread (never the frame loop); the first call only seeds the previous
// counters, so the value appears from the second poll on.
static void cpu_load(int *pct) {
    static long long prevIdle = -1, prevTotal = -1;
    *pct = -1;
    FILE *f = fopen("/proc/stat", "r");
    if (!f) return;
    char line[256];
    const bool got = fgets(line, sizeof line, f) != nullptr;
    fclose(f);
    if (!got) return;
    long long v[10] = {0};
    const int n = sscanf(line,
                         "cpu %lld %lld %lld %lld %lld %lld %lld %lld %lld %lld",
                         &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6],
                         &v[7], &v[8], &v[9]);
    if (n < 4) return;
    const long long idle = v[3] + v[4];   // idle + iowait
    long long total = 0;
    for (int i = 0; i < n && i < 8; i++) total += v[i];
    if (prevTotal >= 0 && total > prevTotal) {
        const double dt = (double)(total - prevTotal);
        const double di = (double)(idle - prevIdle);
        int p = (int)(100.0 * (dt - di) / dt + 0.5);
        if (p < 0) p = 0;
        if (p > 100) p = 100;
        if (pct) *pct = p;
    }
    prevTotal = total;
    prevIdle = idle;
}

void hardware_stats(HwStats *out) {
    if (!out) return;
    const char *gpuPaths[] = {
        "/sys/class/devfreq/fb000000.gpu/load",
        "/sys/class/devfreq/fb000000.gpu-mali/load",
    };
    gpu_stats(gpuPaths, sizeof gpuPaths / sizeof gpuPaths[0],
              &out->gpuPct, &out->gpuHz);
    out->gpuTempC = zone_temp(find_zone("gpu-thermal"));
    out->cpuTempC = zone_temp(find_zone("soc-thermal"));
    out->cpuHz = cpu_freq_max();
    cpu_load(&out->cpuPct);
}

}  // namespace uq
