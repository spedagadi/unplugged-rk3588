// What the attached display actually offers, and what it is using now.
//
// The shell already walks the connector's mode list for frame-rate matching;
// this is the same walk, exposed so the Device page can show a person the
// resolutions their projector advertises and let them choose one. A DCI-4K
// (4096x2160) projector advertises that mode in its EDID; a 16:9 panel does
// not, and the page must say so rather than pretend.
#pragma once

#include <fcntl.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <dirent.h>
#include <sys/stat.h>
#include <vector>

namespace uq {

// WHAT THE DISPLAY CALLS ITSELF. The EDID's monitor-name descriptor (0xFC) and
// the manufacturer's PNP id are the only names a panel gives us; the physical
// size (cm) comes from the same block. A DCI-4K projector identifies itself
// here too, which is what a person expects to see above a list of modes.
struct DisplayId {
    std::string name, mfg, serial;
    int cm_w = 0, cm_h = 0;
};

inline DisplayId display_edid_read(const char *path) {
    DisplayId id;
    FILE *f = fopen(path, "rb");
    if (!f) return id;
    unsigned char b[512] = {0};
    const size_t n = fread(b, 1, sizeof b, f);
    fclose(f);
    static const unsigned char hdr[8] = {0x00, 0xFF, 0xFF, 0xFF,
                                         0xFF, 0xFF, 0xFF, 0x00};
    if (n < 128 || memcmp(b, hdr, 8) != 0) return id;
    const unsigned v = ((unsigned)b[8] << 8) | b[9];
    for (int shift : {10, 5, 0}) {
        const int c = (int)((v >> shift) & 0x1F);
        if (c) id.mfg += (char)('@' + c);
    }
    id.cm_w = b[21];
    id.cm_h = b[22];
    for (int off : {54, 72, 90, 108}) {
        if ((size_t)(off + 18) > n) break;
        if (b[off] || b[off + 1] || b[off + 2]) continue;   // not a descriptor
        const int tag = b[off + 3];
        if (tag != 0xFC && tag != 0xFF) continue;
        std::string t;
        for (int i = 5; i < 18; i++) {
            const unsigned char c = b[off + i];
            if (c == 0x0A || c == 0) break;
            if (c >= 0x20 && c < 0x7F) t += (char)c;
        }
        while (!t.empty() && t.back() == ' ') t.pop_back();
        while (!t.empty() && t.front() == ' ') t.erase(0, 1);
        if (tag == 0xFC && id.name.empty()) id.name = t;
        if (tag == 0xFF && id.serial.empty()) id.serial = t;
    }
    return id;
}

// The EDID of whichever card0 connector is connected (the drm node name is not
// fixed: HDMI-A-1 here, HDMI-A-2 on another board).
inline DisplayId display_edid_auto() {
    DisplayId id;
    DIR *d = opendir("/sys/class/drm");
    if (!d) return id;
    struct dirent *e;
    while ((e = readdir(d))) {
        const std::string name = e->d_name;
        if (name.rfind("card0-", 0) != 0) continue;
        const std::string base = "/sys/class/drm/" + name;
        struct stat st{};
        if (stat((base + "/status").c_str(), &st) != 0) continue;
        FILE *sf = fopen((base + "/status").c_str(), "r");
        if (!sf) continue;
        char state[32] = {0};
        if (!fgets(state, sizeof state, sf)) {
            fclose(sf);
            continue;
        }
        fclose(sf);
        if (strncmp(state, "connected", 9) != 0) continue;
        DisplayId got = display_edid_read((base + "/edid").c_str());
        if (!got.name.empty() || !got.mfg.empty()) {
            closedir(d);
            return got;
        }
    }
    closedir(d);
    return id;
}

struct DisplayMode {
    int w = 0, h = 0;
    double hz = 0.0;
    bool interlaced = false;
    bool preferred = false;
};

// Modes of the first CONNECTED connector, plus the timing in force.
inline std::vector<DisplayMode> display_modes(const char *device,
                                              int *active_w, int *active_h,
                                              double *active_hz) {
    if (active_w) *active_w = 0;
    if (active_h) *active_h = 0;
    if (active_hz) *active_hz = 0.0;
    std::vector<DisplayMode> out;
    const int fd = open(device, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return out;
    drmModeRes *res = drmModeGetResources(fd);
    if (!res) {
        close(fd);
        return out;
    }
    for (int i = 0; i < res->count_connectors; i++) {
        drmModeConnector *c = drmModeGetConnector(fd, res->connectors[i]);
        if (!c) continue;
        if (c->connection != DRM_MODE_CONNECTED || c->count_modes == 0) {
            drmModeFreeConnector(c);
            continue;
        }
        // The mode in force, from the CRTC this connector drives. Old libdrm
        // has no connector->crtc_id, so go through the encoder.
        if (active_w && active_h && c->encoder_id) {
            drmModeEncoder *enc = drmModeGetEncoder(fd, c->encoder_id);
            const uint32_t crtc_id = enc ? enc->crtc_id : 0;
            if (enc) drmModeFreeEncoder(enc);
            if (crtc_id) {
                drmModeCrtc *crtc = drmModeGetCrtc(fd, crtc_id);
                if (crtc && crtc->mode_valid) {
                    *active_w = crtc->mode.hdisplay;
                    *active_h = crtc->mode.vdisplay;
                    if (active_hz && crtc->mode.htotal && crtc->mode.vtotal)
                        *active_hz = (double)crtc->mode.clock * 1000.0 /
                                     ((double)crtc->mode.htotal *
                                      crtc->mode.vtotal);
                }
                if (crtc) drmModeFreeCrtc(crtc);
            }
        }
        for (int j = 0; j < c->count_modes; j++) {
            const drmModeModeInfo &m = c->modes[j];
            if (!m.clock || !m.htotal || !m.vtotal || m.vscan > 1) continue;
            DisplayMode d;
            d.w = m.hdisplay;
            d.h = m.vdisplay;
            d.hz = (double)m.clock * 1000.0 / ((double)m.htotal * (double)m.vtotal);
            d.interlaced = (m.flags & DRM_MODE_FLAG_INTERLACE) != 0;
            d.preferred = (m.type & DRM_MODE_TYPE_PREFERRED) != 0;
            if (!std::isfinite(d.hz) || d.hz < 1.0) continue;
            out.push_back(d);
        }
        drmModeFreeConnector(c);
        break;   // the first connected connector is the one on the glass
    }
    drmModeFreeResources(res);
    close(fd);
    std::sort(out.begin(), out.end(), [](const DisplayMode &a,
                                         const DisplayMode &b) {
        if (a.w != b.w) return a.w > b.w;       // biggest first
        if (a.h != b.h) return a.h > b.h;
        return a.hz > b.hz;
    });
    return out;
}

// The timing in force right now, cached for a second: every published fact
// (Home, VP, player) wants it, and none of them may show a remembered size
// while the connector is on another one — that is how "Device output 3840x2160"
// stayed on screen while the AVR was on 4096x2160.
inline bool display_active(int *w, int *h, double *hz) {
    static int cw = 0, ch = 0;
    static double chz = 0.0;
    static unsigned long long at = 0;
    const unsigned long long now =
        (unsigned long long)std::chrono::steady_clock::now()
            .time_since_epoch()
            .count() / 1000000ULL;
    if (now - at > 1000 || cw == 0) {
        int aw = 0, ah = 0;
        double ahz = 0.0;
        const std::vector<DisplayMode> modes =
            display_modes("/dev/dri/card0", &aw, &ah, &ahz);
        if (aw > 0 && ah > 0) {
            cw = aw;
            ch = ah;
            chz = ahz;
        }
        at = now;
    }
    if (cw == 0) return false;
    if (w) *w = cw;
    if (h) *h = ch;
    if (hz) *hz = chz;
    return true;
}

}  // namespace uq