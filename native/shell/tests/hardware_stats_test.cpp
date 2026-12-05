#include "../ui_osd.cpp"

#include <cassert>
#include <unistd.h>

int main() {
    char path[] = "/tmp/unplugged-gpu-test-XXXXXX";
    const int fd = mkstemp(path);
    assert(fd >= 0);
    FILE *f = fdopen(fd, "w");
    assert(f);
    assert(fputs("58@1000000000Hz\n", f) >= 0);
    assert(fclose(f) == 0);

    const char *paths[] = {"/nonexistent-unplugged-gpu", path};
    int pct;
    long long hz;
    uq::gpu_stats(paths, 2, &pct, &hz);
    assert(pct == 58 && hz == 1000000000);

    f = fopen(path, "w");
    assert(f);
    assert(fputs("0@300000000Hz\n", f) >= 0);
    assert(fclose(f) == 0);
    uq::gpu_stats(paths, 2, &pct, &hz);
    assert(pct == 0 && hz == 300000000);

    f = fopen(path, "w");
    assert(f);
    assert(fputs("invalid\n", f) >= 0);
    assert(fclose(f) == 0);
    uq::gpu_stats(paths, 2, &pct, &hz);
    assert(pct == -1 && hz == -1);
    assert(unlink(path) == 0);

    uq::HwStats live;
    uq::hardware_stats(&live);
    sleep(1);
    uq::hardware_stats(&live);
    assert(live.cpuPct >= 0 && live.cpuPct <= 100);
    if (access("/sys/class/devfreq/fb000000.gpu-mali/load", R_OK) == 0) {
        assert(live.gpuPct >= 0 && live.gpuPct <= 100);
        assert(live.gpuHz > 0);
    }
    printf("CPU: %d%%, %lld kHz; GPU: %d%%, %lld Hz\n",
           live.cpuPct, live.cpuHz, live.gpuPct, live.gpuHz);
}
