// Unplugged shell â€” one process, one DRM/GL context, VP and player backends.
//
// Milestone A: engines wired and switchable in-process ('m'); the Cairo UI is
// the next layer (see UI-SPEC.md). VP is the default mode; pass
// `--player <file>` to have a file ready for the switch.
#include <SDL2/SDL.h>
#include <GLES3/gl3.h>

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <linux/videodev2.h>
#include <netinet/in.h>
#include <signal.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

#include <algorithm>
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "config_store.h"
#include "engine.h"
#include "ui_osd.h"
#include "info_card.h"

// The product library screen (migrated from the old media shell): data + the
// 2.1.0 Cairo Ui. Its playback/publisher are NOT here; the player is the
// vo=zion child and presentation runs through this process's GL context.
#include "catalog.h"
#include "artwork.h"
#include "facts.h"
#include "ui.h"
#include "schema_dump.h"
#include "router.h"
#include "settings_rows.h"
#include "http_api.h"
#include "mpv_ipc.h"
#include "netcheck.h"
#include "display_modes.h"
#include "audio_sink.h"
#include "frame_rate_match.h"
#include "bdmv_lang.h"
#include "capabilities.h"
#include "vp_engine.h"
#include "vp_profile.h"
#include "sub_place.h"
#include "wifi.h"
#include "present_kms.h"   // uq::KmsPresent — the one presenter on this board
#include <cairo/cairo.h>
#include <pango/pangocairo.h>

using namespace uq;

static const int kOutW = 3840, kOutH = 2160;

static void renderer_signal(HttpApi::Facts &f, const Router &router, int gamut) {
    auto &s = f.rendererSignal;
    if (f.pipe[1] == 0) return;
    s.width = f.outW; s.height = f.outH;
    s.bitDepth = f.pipe[2];
    s.transport = "DRM/KMS";
    s.container = "N/A";
    s.pixelFormat = "RGB";
    s.chroma = "4:4:4";
    s.matrix = "RGB";
    s.range = "Full";
    s.refreshRate = f.hz;
    const bool sourceSdr = f.sourceSignal.hdr == "SDR";
    const bool passthrough = !sourceSdr && f.pipe[3] == 0;
    s.primaries = passthrough ? f.sourceSignal.primaries :
                  gamut == 0 ? "BT.709" : gamut == 1 ? "BT.2020" :
                  gamut == 2 ? "P3-D65" : "";
    s.transfer = passthrough ? f.sourceSignal.transfer :
        signal_output_transfer((int)router.get("hdr.transfer"), sourceSdr,
                               f.sourceSignal.transfer);
    s.hdr = sourceSdr ? "SDR" : passthrough ? "HDR (base signal)" :
                                           "SDR (tone-mapped)";
    const auto &hdr = f.sourceSignal.hdr;
    const bool sourceHdr = hdr.find("HDR") == 0 || hdr.find("DV ") == 0 ||
                           hdr.find("Dolby Vision") == 0 || hdr == "HLG";
    if (!sourceSdr && !sourceHdr) {
        s.hdr.clear();
        if (passthrough || (int)router.get("hdr.transfer") == 5)
            s.transfer.clear();
    }
    s.note = "Rendered RGB framebuffer, not measured HDMI-wire encoding. "
             "TRC follows the active pipeline and configured display target.";
}

// WHAT THE PANEL IS DOING NOW. Every published fact describes the connector in
// force, not a size remembered at startup: with the output chosen as 4096x2160
// the Device panel kept reporting 3840x2160, because that was W/H from boot.
static void facts_output_now(HttpApi::Facts &f, int fallbackW, int fallbackH) {
    int aw = 0, ah = 0;
    double ahz = 0.0;
    if (uq::display_active(&aw, &ah, &ahz)) {
        f.outW = aw;
        f.outH = ah;
    } else {
        f.outW = fallbackW;
        f.outH = fallbackH;
    }
}

// THE OUTPUT MODE THE USER CHOSE, from ~/.unplugged/display.conf (written by
// the Device page). Zero means "let the connector's preferred timing decide",
// which is what every image did before a DCI-4K projector asked for 4096x2160.
static void load_display_choice(int *w, int *h, double *hz) {
    if (w) *w = 0;
    if (h) *h = 0;
    if (hz) *hz = 0.0;
    const char *home = getenv("HOME");
    const std::string path = std::string(home ? home : "/home/pi") +
                             "/.unplugged/display.conf";
    FILE *f = fopen(path.c_str(), "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof line, f)) {
        char key[32] = {0};
        double v = 0.0;
        if (sscanf(line, "%31[^=]=%lf", key, &v) != 2) continue;
        if (!strcmp(key, "w") && w) *w = (int)(v + 0.5);
        else if (!strcmp(key, "h") && h) *h = (int)(v + 0.5);
        else if (!strcmp(key, "hz") && hz) *hz = v;
    }
    fclose(f);
    // A half-written or nonsensical file must not blank the panel.
    if (w && h && (*w < 320 || *h < 200)) { *w = 0; *h = 0; if (hz) *hz = 0.0; }
}
static const int kOutDepth = 10;

static double now_ms() {
    using namespace std::chrono;
    return (double)duration_cast<microseconds>(
               steady_clock::now().time_since_epoch())
               .count() /
           1000.0;
}

// ---------------------------------------------------------------------------
// BUILD SIGNATURE
//
// The product ships as an OS image, so "version" is three facts at once: the
// hardware it is built for, when it was built, and what it can do. The image
// build writes /etc/unplugged-release:
//
//   HW=CM3588
//   RAM=8G
//   BUILT=2026-11-21T18:42:07Z
//   CAPS=DVFEL,HDR10OUT,ML
//   SDK=unplugged-sdk-arm64-ffe6fd2
//   BUILD=9f3c2a
//
// and this turns it into the one token a person reads out:
//
//   CM3588-8G-261121T1842-DHL-9F3C2A
//
// NOTHING IS GUESSED: no file, or a file that does not parse, is "unknown".
// ---------------------------------------------------------------------------
static const char kAppVersion[] = "2.1.0";

// The version the IMAGE ships, not the one this binary was compiled in. The
// image build writes /home/pi/shell/version.txt, and an app update replaces the
// binary without touching that stamp — so the file wins, and the compile-time
// constant is only the fallback for a tree that has neither.
static const char *app_version() {
    static std::string v;
    static std::once_flag once;
    std::call_once(once, [] {
        const char *env = getenv("SH_VERSION_FILE");
        const std::string path =
            env && *env ? env : "/home/pi/shell/version.txt";
        FILE *f = fopen(path.c_str(), "r");
        if (f) {
            char buf[64] = {0};
            if (fgets(buf, sizeof buf, f)) {
                std::string s(buf);
                while (!s.empty() && (s.back() == '\n' || s.back() == '\r' ||
                                      s.back() == ' '))
                    s.pop_back();
                if (!s.empty() && s.size() < 32) v = s;
            }
            fclose(f);
        }
        if (v.empty()) v = kAppVersion;
    });
    return v.c_str();
}

static std::string release_field(const char *path, const char *key) {
    FILE *f = fopen(path, "r");
    if (!f) return std::string();
    const size_t klen = strlen(key);
    char line[512];
    std::string out;
    while (fgets(line, sizeof line, f)) {
        if (strncmp(line, key, klen) || line[klen] != '=') continue;
        char *v = line + klen + 1;
        char *e = v + strlen(v);
        while (e > v && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ')) e--;
        *e = 0;
        out = v;
        break;
    }
    fclose(f);
    return out;
}

struct BuildTag {
    bool ok = false;
    std::string token;      // CM3588-8G-261121T1842-DHL-9F3C2A
    std::string shortForm;  // 261121T1842 — what fits on the Home bar
    std::string hw, ram, built, caps, sdk, build;
};

// DVFEL -> D, HDR10OUT -> H, LLDV -> L, ML -> M, IR -> I, DECKLINK -> K.
static std::string caps_letters(const std::string &caps) {
    static const struct { const char *name; char letter; } kMap[] = {
        {"DVFEL", 'D'}, {"HDR10OUT", 'H'}, {"LLDV", 'L'},
        {"ML", 'M'},    {"IR", 'I'},       {"DECKLINK", 'K'},
    };
    std::string out;
    size_t at = 0;
    while (at <= caps.size()) {
        const size_t comma = caps.find(',', at);
        std::string item = caps.substr(
            at, comma == std::string::npos ? std::string::npos : comma - at);
        while (!item.empty() && item.back() == ' ') item.pop_back();
        while (!item.empty() && item.front() == ' ') item.erase(0, 1);
        for (const auto &m : kMap)
            if (item == m.name) out += m.letter;
        if (comma == std::string::npos) break;
        at = comma + 1;
    }
    return out;
}

// 2026-11-21T18:42:07Z -> 261121T1842 (sortable, and short enough to read out).
static std::string compact_built(const std::string &built) {
    int y = 0, mo = 0, d = 0, h = 0, mi = 0;
    if (sscanf(built.c_str(), "%d-%d-%dT%d:%d", &y, &mo, &d, &h, &mi) != 5)
        return std::string();
    char buf[32];
    snprintf(buf, sizeof buf, "%02d%02d%02dT%02d%02d", y % 100, mo, d, h, mi);
    return buf;
}

static const BuildTag &build_tag() {
    static BuildTag t;
    static bool tried = false;
    if (tried) return t;
    tried = true;
    const char *kFile = "/etc/unplugged-release";
    t.hw = release_field(kFile, "HW");
    t.ram = release_field(kFile, "RAM");
    t.built = release_field(kFile, "BUILT");
    t.caps = release_field(kFile, "CAPS");
    t.sdk = release_field(kFile, "SDK");
    t.build = release_field(kFile, "BUILD");
    t.shortForm = compact_built(t.built);
    if (!t.hw.empty() && !t.ram.empty() && !t.shortForm.empty() &&
        !t.build.empty()) {
        t.token = t.hw + "-" + t.ram + "-" + t.shortForm + "-" +
                  caps_letters(t.caps) + "-" + t.build;
        t.ok = true;
    } else {
        t.token = "unknown";
        t.shortForm = "unknown";
    }
    if (t.ok)
        fprintf(stderr, "shell: firmware %s (%s)\n", t.token.c_str(),
                t.sdk.empty() ? "no sdk id" : t.sdk.c_str());
    else
        fprintf(stderr, "shell: firmware unknown (no usable %s)\n", kFile);
    return t;
}

// The address the control page is served on: first non-loopback IPv4. The TV
// panel prints it so a phone can join without being told an IP by hand.
static void local_ipv4(char *out, size_t n) {
    if (!out || !n) return;
    out[0] = 0;
    struct ifaddrs *ifs = nullptr;
    if (getifaddrs(&ifs) != 0) return;
    for (struct ifaddrs *p = ifs; p; p = p->ifa_next) {
        if (!p->ifa_addr || p->ifa_addr->sa_family != AF_INET) continue;
        const struct sockaddr_in *a = (const struct sockaddr_in *)p->ifa_addr;
        const unsigned int ip = ntohl(a->sin_addr.s_addr);
        if ((ip >> 24) == 127) continue;
        snprintf(out, n, "%u.%u.%u.%u", (ip >> 24) & 255u, (ip >> 16) & 255u,
                 (ip >> 8) & 255u, ip & 255u);
        break;
    }
    freeifaddrs(ifs);
}

// The panel's own mode: the FIRST entry of the connected connector's mode list
// (DRM orders it with the monitor's preferred timing first). This is what the
// shell must ask for — the connector may have been left on another mode by a
// DRM client that exited without restoring it.
static bool native_panel_mode(int *w, int *h) {
    DIR *d = opendir("/sys/class/drm");
    if (!d) return false;
    bool found = false;
    while (struct dirent *e = readdir(d)) {
        if (!strchr(e->d_name, '-')) continue;      // card0-HDMI-A-1 etc.
        char path[256], status[32] = {0}, line[64] = {0};
        snprintf(path, sizeof path, "/sys/class/drm/%s/status", e->d_name);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        if (fgets(status, sizeof status, f)) {
            snprintf(path, sizeof path, "/sys/class/drm/%s/modes", e->d_name);
            FILE *g = fopen(path, "r");
            if (g) {
                if (fgets(line, sizeof line, g) && !strncmp(status, "connected", 9))
                    found = sscanf(line, "%dx%d", w, h) == 2;
                fclose(g);
            }
        }
        fclose(f);
        if (found) break;
    }
    closedir(d);
    return found;
}

// Can the HDMI output carry compressed audio? The RK3588 HDMI ALSA device is
// fixed to 2 channels (chmap-fixed=FL,FR), so multichannel PCM is not an
// option — but it does advertise IEC958_SUBFRAME, which is exactly what a
// bitstream needs.
static bool hdmi_audio_passthrough() {
    for (int card = 2; card <= 6; card++) {
        char namePath[64], name[80] = {0};
        snprintf(namePath, sizeof namePath, "/proc/asound/card%d/id", card);
        FILE *f = fopen(namePath, "r");
        if (!f) continue;
        if (!fgets(name, sizeof name, f)) { fclose(f); continue; }
        fclose(f);
        if (!strstr(name, "hdmi")) continue;
        char cmd[256], line[256];
        snprintf(cmd, sizeof cmd,
                 "aplay -D hw:%d,0 --dump-hw-params /dev/zero 2>&1", card);
        FILE *p = popen(cmd, "r");
        if (!p) continue;
        bool iec = false;
        while (fgets(line, sizeof line, p))
            if (strstr(line, "IEC958_SUBFRAME")) iec = true;
        pclose(p);
        if (iec) {
            fprintf(stderr, "shell: HDMI card %d accepts IEC958 passthrough\n",
                    card);
            return true;
        }
    }
    return false;
}

// What the SINK advertises. The controller advertising IEC958_SUBFRAME is
// necessary but not sufficient: a monitor whose EDID carries only LPCM SADs
// plays a raw compressed stream as loud white noise. The EDID therefore
// decides BOTH whether bitstream is possible and WHICH codecs are — an AVR
// that lists MLP can take TrueHD/Atmos; one that lists AC-3 only cannot.
// Parse the connected connector's CEA-861 audio data blocks (tag 1). CEA
// format codes (CEA-861-F Table 28): 2 AC-3, 7 DTS, 10 E-AC-3,
// 11 DTS-HD, 12 MAT (MLP/TrueHD), 13 DST. Getting 11/12 backwards here is
// not cosmetic: a TV or splitter that advertises DTS-HD but no MAT would
// then have its TrueHD track passed through, and the sink plays the raw
// bits as white noise.
// The sysfs EDID is only what the kernel read last — an AVR switched on after
// the board booted leaves it EMPTY, and the boot-time verdict then sticks for
// the whole session (measured: "LPCM only" all evening while the AVR decoded
// AC-3). drmModeGetConnector forces a fresh probe, so the sink is asked again
// whenever it matters.
static bool sink_audio_caps_drm(SinkAudioCaps *out) {
    for (int card = 0; card < 4; card++) {
        char path[32];
        snprintf(path, sizeof path, "/dev/dri/card%d", card);
        const int fd = open(path, O_RDWR | O_CLOEXEC);
        if (fd < 0) continue;
        drmModeRes *res = drmModeGetResources(fd);
        if (!res) {
            close(fd);
            continue;
        }
        bool found = false;
        for (int i = 0; i < res->count_connectors && !found; i++) {
            drmModeConnector *c = drmModeGetConnector(fd, res->connectors[i]);
            if (!c) continue;
            if (c->connection == DRM_MODE_CONNECTED) {
                for (int p = 0; p < c->count_props && !found; p++) {
                    drmModePropertyPtr pr = drmModeGetProperty(fd, c->props[p]);
                    const bool isEdid = pr && !strcmp(pr->name, "EDID");
                    if (pr) drmModeFreeProperty(pr);
                    if (!isEdid) continue;
                    drmModePropertyBlobPtr blob =
                        drmModeGetPropertyBlob(fd, c->prop_values[p]);
                    if (blob && blob->data && blob->length >= 128) {
                        *out = parse_sink_audio(
                            (const unsigned char *)blob->data, blob->length);
                        found = out->valid;
                    }
                    if (blob) drmModeFreePropertyBlob(blob);
                }
            }
            drmModeFreeConnector(c);
        }
        drmModeFreeResources(res);
        close(fd);
        if (found) return true;
    }
    return false;
}

static SinkAudioCaps sink_audio_caps() {
    SinkAudioCaps caps;
    if (sink_audio_caps_drm(&caps)) return caps;
    DIR *d = opendir("/sys/class/drm");
    if (!d) return {};
    char edidPath[256] = {0};
    while (struct dirent *e = readdir(d)) {
        if (!strchr(e->d_name, '-')) continue;      // card0-HDMI-A-1 etc.
        char path[256], status[32] = {0};
        snprintf(path, sizeof path, "/sys/class/drm/%s/status", e->d_name);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        const bool conn =
            fgets(status, sizeof status, f) && !strncmp(status, "connected", 9);
        fclose(f);
        if (!conn) continue;
        snprintf(edidPath, sizeof edidPath,
                 "/sys/class/drm/%s/edid", e->d_name);
        break;
    }
    closedir(d);
    if (!edidPath[0]) return {};
    unsigned char edid[128 * 256];
    FILE *f = fopen(edidPath, "rb");
    if (!f) return {};
    const size_t n = fread(edid, 1, sizeof edid, f);
    fclose(f);
    return parse_sink_audio(edid, n);
}

// The mpv `audio-spdif` list for what this sink advertises. The list only
// tells mpv which codecs may pass through; anything not listed is decoded.
static std::string spdif_list(unsigned mask) {
    std::string s;
    auto add = [&](const char *n) {
        if (!s.empty()) s += ",";
        s += n;
    };
    if (mask & (1u << 2)) add("ac3");
    if (mask & (1u << 10)) add("eac3");
    if (mask & (1u << 7)) add("dts");
    if (mask & (1u << 11)) add("dts-hd");
    if (mask & (1u << 12)) add("truehd");
    return s;
}

// WHICH ALSA PCM mpv OPENS. These are two different devices because the
// channel-status bit differs: a compressed stream must be marked non-audio,
// decoded PCM must not.
//
//   spdif_hbr  S16 through a hooks PCM that sets IEC958 channel status. The
//              patched QP HDMI driver applies the status at prepare time and
//              selects HBR for 8-channel non-audio streams.
//   spdif_pcm  Matching hooks PCM that clears the non-audio status.
//
// SH_AUDIO_DEVICE / SH_AUDIO_PCM_DEVICE override either side (e.g. for a
// board wired to HDMI1).
static std::string audio_play_device(bool bitstream) {
    const char *env =
        getenv(bitstream ? "SH_AUDIO_DEVICE" : "SH_AUDIO_PCM_DEVICE");
    if (env && *env) return env;
    return bitstream ? "spdif_hbr:CARD=rockchiphdmi0,DEV=0"
                     : "spdif_pcm:CARD=rockchiphdmi0,DEV=0";
}

// Standard language list for the Playback preferences. The index IS the combo
// value in settings_rows.h (pb.prefAudioLang / pb.prefSubLang); 0 = Any, i.e.
// no preference. Each entry carries both ISO 639-1 and 639-2 codes because
// MKV/MP4 language tags use either form.
static const char *kLangCodes[] = {
    "",             // Any
    "en,eng",       // English
    "de,ger,deu",   // German
    "fr,fre,fra",   // French
    "es,spa",       // Spanish
    "it,ita",       // Italian
    "pt,por",       // Portuguese
    "nl,dut,nld",   // Dutch
    "ru,rus",       // Russian
    "pl,pol",       // Polish
    "tr,tur",       // Turkish
    "sv,swe",       // Swedish
    "no,nor",       // Norwegian
    "da,dan",       // Danish
    "fi,fin",       // Finnish
    "ja,jpn",       // Japanese
    "ko,kor",       // Korean
    "zh,chi,zho",   // Chinese
    "hi,hin",       // Hindi
    "ar,ara",       // Arabic
    "cs,cze,ces",   // Czech
    "el,gre,ell",   // Greek
    "he,heb",       // Hebrew
    "hu,hun",       // Hungarian
    "ro,rum,ron",   // Romanian
    "uk,ukr",       // Ukrainian
};
static const int kLangCount = (int)(sizeof kLangCodes / sizeof kLangCodes[0]);

static long long system_uptime_s() {
    FILE *f = fopen("/proc/uptime", "r");
    if (!f) return 0;
    double up = 0;
    if (fscanf(f, "%lf", &up) != 1) up = 0;
    fclose(f);
    return (long long)up;
}

// WHERE THE LIBRARY MUST LAND when the Home phase starts. Captured at launch
// (finishing a title moves it between CONTINUE/NEW/WATCHED, so the neighbours
// have to be captured before playback) and refined by the player phase when the
// file ends naturally.
struct HomeReturn {
    bool valid = false;
    int view = 0;                 // 0 Movies, 1 TV Shows
    std::string show;             // TVS: "" = the shows grid
    int season = 0;               // 0 = seasons level, >0 = episode list
    enum Kind { FIRST, ITEM, SHOW, SEASON } kind = FIRST;
    std::string path;             // ITEM: the media file
    std::string showName;         // SHOW: series name
    int seasonNo = 0;             // SEASON: the season number
};

// One phase of the shell: the display is OURS. Runs the VP engine and the UI
// until the user asks for the player, or for good.
//
// Returns 0 to leave the program, 1 to hand the display to the mpv child.
// The display is fully torn down before returning: DRM master must be free for
// the child, which is the same "rebuild the pipeline for this path" model the
// Windows app uses with its graph.
// Everything that must survive a mode switch: the settings store, the presets
// and the control surface. The file player is a CHILD process (mpv owns DRM),
// so if these lived inside a phase the web page would go dark exactly while
// the file was playing — which is when its playback rows are needed.
struct ShellCtx {
    Router router;
    cfg::Presets presets;
    HttpApi http;
    MpvIpc ipc;
    const char *playerFile = nullptr;
    // On-demand mode switch from the page: 1 = Video Processor, 2 = Player.
    // Each phase consumes the request and acts only if it is the OTHER mode,
    // so pressing the current mode is a no-op rather than a pending bounce.
    std::atomic<int> modeReq{0};
    std::atomic<int> vpSnapReq{0}, vpSnapDone{0};
    std::atomic<int> playerInfoReq{-1};
    std::atomic<int> vpInfoReq{0};
    // HOME/LIBRARY is the product's default screen. The player is entered by
    // selecting a title; Video Processor is on demand. Navigation from the
    // phone/keyboard is queued here and consumed by the shell thread (the HTTP
    // thread never touches the UI).
    bool screenHome = true;
    std::deque<std::string> navQ;
    std::mutex navMu;
    std::string playPath;   // selected title, stable storage for playerFile
    // A PLEX title: playPath stays the database key (progress, titles, resume)
    // while these carry what mpv actually opens and the header it needs.
    std::string playerUrl, playerHdr;
    // DISPLAY HOST — the DRM fd, the SDL window and the GL context, created
    // ONCE and shared by every shell phase.
    //
    // The presenter below imports its scanout buffers into THIS process's GL
    // context and flips them on THIS fd. Both used to be made per phase, so a
    // presenter carried across a Home<->Input transition held a context that
    // had been destroyed (GL_INVALID_FRAMEBUFFER_OPERATION, page flips refused
    // with ENOTTY) and, one phase later, a closed fd — which made the next
    // init fail with NO diagnostic at all and dropped the shell onto the SDL
    // swapchain: the library then came up upside down and back-to-front at
    // 1280x720, because that path is not the scanout FBO the no-flip shader
    // targets. Three resources with one lifetime is the only arrangement in
    // which "the presenter is still ready" is true.
    bool sdlUp = false;
    int cardFd = -1;
    SDL_Window *win = nullptr;
    SDL_GLContext gl = nullptr;
    // ONE presenter for the life of the process. It used to be a local of each
    // phase, which meant every Home<->Input transition destroyed the buffers
    // the CRTC was scanning and left the plane bare until the next phase
    // painted — the black gap between the status screen and the picture. Held
    // here, the status frame stays on the panel across the phase boundary and
    // the next screen simply draws into it.
    uq::KmsPresent kms;
    uq::KmsPresentCfg kmsCfg;
    bool kmsCfgSet = false;
    // Coalesced seeking. A RELATIVE seek is resolved by mpv against a position
    // that is already moving, and a relative seek that arrives while another is
    // in flight is replaced — five quick "+5" presses moved a 4K DV file five
    // seconds (measured). Presses accumulate here and the player loop issues one
    // ABSOLUTE seek once the burst goes quiet.
    std::mutex seekMu;
    double seekAccum = 0.0;      // seconds still owed
    double seekAskedAt = 0.0;    // when the last press arrived (ms)
    char sockPath[96] = "/tmp/unplugged-mpv.sock";
    std::atomic<bool> playerAlive{false};
    // When to re-prime the audio chain after a track switch (see playerHook).
    double audioSeekAt = -1e9;
    // A TRANSPORT SEEK BREAKS DTS-HD MA BITSTREAMING THE SAME WAY A SWITCH
    // DOES. Resuming mid-stream makes the parser hand spdifenc an HD extension
    // frame without its core ("[ffmpeg] spdif: stray DTS-HD frame"), the muxer
    // fails and mpv parks the chain in a seek that never ends — measured on
    // The Odyssey: every resume and every seek-bar jump, 4/4, audio dead
    // ~4 s until the watchdog rebuilt it. Every seek now arms a re-prime that
    // fires as soon as the seek has landed (the PCM -> Bitstream sequence the
    // user was doing by hand, without the manual toggle).
    std::atomic<bool> audioReprimeAfterSeek{false};
    std::atomic<double> audioReprimeAt{0.0};
    // Passthrough is NOT armed at launch when the file resumes from a stored
    // position: the resume seek itself produces the stray HD frame. Play PCM
    // for the first moments, then open the passthrough output from a settled
    // position (this is the sequence that is proven not to wedge).
    std::atomic<double> audioArmAt{-1e9};
    double launchAt = 0.0;        // when this file's player was spawned (ms)
    // A TRACK SWITCH CAN KILL THE AUDIO CHAIN. Bitstreaming some streams makes
    // the spdif muxer fail ("stray DTS-HD frame"), mpv parks in a seek that
    // never completes and the PICTURE freezes. After each switch, check that
    // the seek finished; if not, decode this file's audio instead of hanging.
    int audioStuckChecks = 0;
    int audioRescueStage = 0;     // 0 fresh, 1 passthrough re-init, 2 decoding
    double audioReinitAt = -1e9;  // stage 1's second half
    // TRUE once the page has picked an audio track during THIS file: the default
    // chooser must never fight an explicit choice. (The silent mirror of the
    // selected track into pb.audioTrack is NOT a choice.)
    std::atomic<bool> userAudioPick{false};
    // The SINK's EDID, not the HDMI controller: a monitor with LPCM-only SADs
    // plays a raw compressed stream as white noise, so bitstream is refused.
    // sinkFormats is the CEA format-code mask (2 AC-3, 7 DTS, 10 E-AC-3,
    // 11 DTS-HD, 12 TrueHD/MLP); sinkBitstream means any of them is set.
    std::atomic<unsigned> sinkFormats{0};
    std::atomic<bool> sinkBitstream{false};
    std::atomic<unsigned> sinkPcmChannels{2};
    void refreshSinkAudio() {
        const SinkAudioCaps caps = sink_audio_caps();
        unsigned formats = caps.formats;
        if (getenv("SH_AUDIO_FORCE_BITSTREAM"))
            formats |= (1u << 2) | (1u << 7) | (1u << 10) |
                       (1u << 11) | (1u << 12);
        sinkFormats = formats;
        sinkBitstream = formats != 0;
        sinkPcmChannels = caps.pcmChannels;
        fprintf(stderr, "shell: sink audio [%s], PCM up to %u channels (%s)\n",
                spdif_list(formats).c_str(), caps.pcmChannels,
                caps.valid ? "EDID" : "missing/invalid EDID; stereo fallback");
    }
    // Why bitstream is unavailable (or why the last request could not be
    // honoured). Published with the facts until the user changes the mode.
    std::mutex audioNoteMu;
    std::string audioNote;
    void setAudioNote(const std::string &note) {
        std::lock_guard<std::mutex> lock(audioNoteMu);
        audioNote = note;
    }
    std::string getAudioNote() {
        std::lock_guard<std::mutex> lock(audioNoteMu);
        return audioNote;
    }
    // Subtitle placement (sub_place.h): the VO publishes the bar geometry and
    // the shell sets mpv's sub-pos from it.
    bool subPlace = true;            // SH_SUBPLACE=0 turns it off (A/B)
    double subPos = 100.0;           // the sub-pos we last set
    int subAuthored = -1;            // the disc's own block bottom, rows
    int subFrameGate = 0;            // evidence must be newer than this frame
    int subRefTop = 0, subRefBot = 0;   // the block in force at the last write
    bool subHaveRef = false;
    int subTrackId = -1;             // the track the learned position belongs to
    bool subBitmap = true;           // the selected track is a bitmap codec
    bool subSelected = false;        // a subtitle track is on
    // When a live row was last changed. The VO's control poll runs at 5 Hz, so
    // for ~1.5 s after a set the live facts still describe the OLD state; the
    // publish loop must not stamp that back over the row the user just moved.
    double liveSetAt = -1e9;
    // The source rate, probed while the "Starting" screen is up (the probe runs
    // ffprobe, which takes a moment; doing it after the display is handed over
    // would be time the panel spends with no owner).
    double playerHz = 0.0;
    double outputHz = 0.0;
    // The title picked, so the handover can repaint the same "Starting" screen
    // after it has moved the output mode.
    std::string playTitle;
    // The Dolby Vision profile of the file being played (ffprobe, 0 = none).
    // Captured at launch because every naming surface must agree, and mpv on
    // this decode path cannot report it (see publishPlayer).
    int dvProfile = 0;
    bool sourceHdr10Plus = false, sourceHdrProbeOk = false;
    SignalInfo playerSignal;
    double playerSignalAt = -1e9;
    // POLICY P1: a Dolby Vision Profile 7 title runs with deband off and the
    // row locked; the user's value is restored when the child exits.
    bool policyDeband = false;
    int policyDebandSaved = 0;
    // ---- auto-next (TV shows) ------------------------------------------------
    // Captured ONCE at launch. The player phase only decides WHEN to use them.
    HomeReturn homeReturn;        // where the library must land next
    bool autoLaunch = false;      // the Home phase starts the selected item
    bool autoOn = false;          // pb.prefAutoNextEpisode at launch
    std::string autoShow;         // episode's show ("" for a movie)
    int autoSeason = 0;
    std::string autoNextEpisode;  // next episode in the same season ("" none)
    int autoNextSeason = 0;       // next season of the show (0 none)
    std::string autoNextShow;     // next series in the TVS order ("" none)
    std::string autoNextMovie;    // next movie in the Movies order ("" none)
    bool autoChainOk = false;     // the next episode is on a mounted source
    // True for the first Home phase after the player child exits, so that phase
    // can say "Returning to the library" until the library's first frame is on
    // the panel. Edge-triggered by the child's exit, cleared by that frame.
    bool fromPlayer = false;
    // Monotonic counter for the VO's on-demand PNG snapshot; the control file
    // carries it so a repeated request is a new value, not a repeated flag.
    unsigned snapSeq = 0;
    // Dashboard snapshots: the HOME frame lives in this process, so the page's
    // PNG button asks the library loop (counter bump) instead of the player.
    std::atomic<unsigned> homeSnap{0};
};

// ---------------------------------------------------------------------------
// SOFTWARE UPDATE — the check
//
// The release channel is a JSON document at UNPLUGGED_UPDATE_URL (a raw file on
// git, or any static server). Checking is a network read and nothing else: the
// answer is published verbatim so the page can say "2.1.1 available" with the
// channel's own notes. APPLYING is deliberately a separate step — it needs the
// versioned payload layout that ships with the image, and it must be able to
// roll back if the new build does not come up.
// ---------------------------------------------------------------------------
static std::mutex g_updMu;
static std::string g_updJson;                 // last answer, verbatim
static std::atomic<bool> g_updBusy{false};

static std::string run_capture(const char *cmd) {
    FILE *p = popen(cmd, "r");
    if (!p) return std::string();
    std::string out;
    char buf[512];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, p)) > 0) out.append(buf, n);
    pclose(p);
    return out;
}

static void update_check_begin() {
    if (g_updBusy.exchange(true)) return;      // one check at a time
    std::thread([] {
        const char *s = getenv("SH_UPDATE_CHECK");
        if (!s) s = "/home/pi/shell/update_check.sh";
        std::string cmd = std::string(s) + " 2>/dev/null";
        std::string out = run_capture(cmd.c_str());
        while (!out.empty() && (out.back() == '\n' || out.back() == '\r'))
            out.pop_back();
        if (out.empty()) out = "{\"state\":\"error\",\"error\":\"no answer\"}";
        {
            std::lock_guard<std::mutex> lk(g_updMu);
            g_updJson = out;
        }
        g_updBusy.store(false);
        fprintf(stderr, "shell: update check -> %s\n", out.c_str());
    }).detach();
}

// CHECK AT STARTUP AND EVERY 6 HOURS. The dashboard banner and the page tag
// need the answer before anyone opens the Device tab; a 2 KB signed manifest
// every six hours is nothing next to the library pollers.
static void update_check_loop() {
    static std::once_flag once;
    std::call_once(once, [] {
        std::thread([] {
            for (;;) {
                update_check_begin();
                sleep(6 * 60 * 60);
            }
        }).detach();
    });
}

// The version the channel confirmed, "" when there is nothing newer. Scans
// the check's answer; the Home bar badge reads this, never its own network.
//
// WHITESPACE-TOLERANT: the check's JSON is produced by python's json.dumps,
// which writes `"state": "available"` with a space after the colon. A literal
// `"state":"available"` search never matched (the badge was dead while the
// page, which parses JSON, showed the update).
static std::string json_value(const std::string &j, const char *key) {
    const std::string k = std::string("\"") + key + "\"";
    size_t p = j.find(k);
    if (p == std::string::npos) return "";
    p += k.size();
    while (p < j.size() && (j[p] == ' ' || j[p] == '\t' || j[p] == '\n' ||
                            j[p] == '\r'))
        p++;
    if (p >= j.size() || j[p] != ':') return "";
    p++;
    while (p < j.size() && (j[p] == ' ' || j[p] == '\t' || j[p] == '\n' ||
                            j[p] == '\r'))
        p++;
    if (p >= j.size() || j[p] != '"') return "";
    p++;
    size_t e = j.find('"', p);
    if (e == std::string::npos) return "";
    return j.substr(p, e - p);
}

static std::string update_available_version() {
    std::lock_guard<std::mutex> lk(g_updMu);
    if (json_value(g_updJson, "state") != "available") return "";
    return json_value(g_updJson, "version");
}

static void fillHardware(HttpApi::Facts &f);

// ---------------------------------------------------------------------------
// HOME / LIBRARY SCREEN (migrated from the old media shell)
//
// Data and painting are the 2.1.0 Ui; presentation is THIS process's GL
// context. The old app published a Cairo surface as an mpv overlay because it
// ran in-process libmpv — that path does not exist here.
//
// Returns 0 = quit, 1 = play (path in ctx.playPath), 2 = Video Processor.
// ---------------------------------------------------------------------------
// Defined below (STATUS FRAMES); the library raises it when a title is picked,
// so the panel says what is happening from the click until the player takes
// the display — no timer, the screen's life is the handover itself.
static bool status_frame(uq::KmsPresent &kms, const char *title,
                         const char *detail, const char *artPath = nullptr);
static double probe_source_fps(const char *file, const char *hdr = nullptr);
// "plex:<source>:<part key>" -> direct-play URL + token header.
static bool plex_resolve(const std::string &path, std::string *url,
                         std::string *hdr);

static int library_screen(ShellCtx &ctx, SDL_Window *win, int W, int H,
                          uq::KmsPresent &kms) {
    const char *home = getenv("HOME");
    const std::string db = std::string(home ? home : ".") +
                           "/.unplugged_mpv/library.db";
    // Where the automounter and the shell talk: one request file, nothing else.
    const std::string ctlRunDir = std::string(home ? home : ".") +
                                  "/.unplugged/run";
    // SAY IT OUT LOUD IF THE RUN DIRECTORY IS NOT OURS. A root-owned run
    // directory (a root service that started first and created it) silently
    // breaks every marker: no wifi feedback, no live reload, no scan signal —
    // and nothing anywhere said so. An image shipped that way once.
    {
        struct stat rst{};
        const bool exists = stat(ctlRunDir.c_str(), &rst) == 0;
        if (!exists) mkdir(ctlRunDir.c_str(), 0755);
        const bool ours = access(ctlRunDir.c_str(), W_OK) == 0;
        if (!ours) {
            if (stat(ctlRunDir.c_str(), &rst) == 0)
                fprintf(stderr,
                        "shell: %s is NOT writable (owner %d, mode %o) — "
                        "markers will fail: no wifi feedback, no live reload\n",
                        ctlRunDir.c_str(), (int)rst.st_uid,
                        (int)(rst.st_mode & 0777));
            else
                fprintf(stderr, "shell: cannot create %s\n", ctlRunDir.c_str());
        }
    }
    Catalog catalog;
    if (!catalog.open(db))
        fprintf(stderr, "home: catalog open failed: %s\n", db.c_str());
    Artwork artwork;
    artwork.open();
    FactsStore facts;
    facts.open();
    Ui ui(&catalog, &artwork, &facts);
    ui.set_size(W, H);
    // The FULL token on the Home bar: it is the line that gets read out.
    ui.set_versions(app_version(), build_tag().shortForm.c_str());
    ui.set_update(update_available_version().c_str());
    // STORAGE SOURCES (colour-coded tags) and the per-root availability probes
    // are set up together in source_setup() below: both are derived from the
    // catalogue's roots, and both have to be rebuilt when a scan adds or
    // removes one. A share added from the phone must appear — with its sticker
    // and its probe — without leaving and re-entering Home.
    // LAND WHERE THE LIBRARY WAS LEFT. This used to be a hardcoded Movies view
    // with no selection, so returning from a film lost the tab, the show and
    // the season the user was in. The place is carried in ctx.homeReturn (see
    // HomeReturn); with nothing valid, Movies + the first card.
    if (ctx.homeReturn.valid) {
        const HomeReturn &h = ctx.homeReturn;
        ui.set_view(h.view);
        if (h.view == 1) {
            if (!h.show.empty()) ui.enter_show(h.show);
            if (h.season > 0) ui.enter_season(h.season);
            switch (h.kind) {
                case HomeReturn::ITEM: ui.select_path(h.path); break;
                case HomeReturn::SHOW: ui.select_show(h.showName); break;
                case HomeReturn::SEASON: ui.select_season(h.seasonNo); break;
                default: ui.select_first(); break;
            }
        } else {
            if (h.kind == HomeReturn::ITEM) ui.select_path(h.path);
            else ui.select_first();
        }
    } else {
        ui.set_view(0);
        ui.select_first();
    }
    ui.layout();

    cairo_surface_t *surf =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, W, H);
    if (cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surf);
        return 0;
    }

    static const char *vs =
        "#version 300 es\n"
        "out vec2 v;\n"
        "void main(){ vec2 p = vec2(float((gl_VertexID << 1) & 2),"
        " float(gl_VertexID & 2));\n"
        "  v = p; gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); }\n";
    static const char *fs =
        "#version 300 es\n"
        "precision mediump float;\n"
        "uniform sampler2D uT; in vec2 v; out vec4 f;\n"
        // NO v flip. This draws into the scanout FBO, and the VOP reads the
        // buffer's row 0 as the TOP scanline — exactly where the Cairo surface's
        // row 0 goes. Flipping here (which the old window-surface path needed
        // for its readback convention) lands the UI upside down on the panel.
        //
        // .bgr, not .rgb: the texture is uploaded straight from Cairo's ARGB32
        // buffer (B,G,R,A in memory) with no CPU shuffle. The swizzle costs
        // nothing and buys back the 8.3 M-pixel loop that used to run on every
        // repaint — the bulk of a keypress's latency.
        "void main(){ f = vec4(texture(uT, v).bgr, 1.0); }\n";
    auto mk = [](GLenum t, const char *s) {
        GLuint id = glCreateShader(t);
        glShaderSource(id, 1, &s, nullptr);
        glCompileShader(id);
        GLint ok = 0;
        glGetShaderiv(id, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char l[512];
            glGetShaderInfoLog(id, sizeof l, nullptr, l);
            fprintf(stderr, "home shader: %s\n", l);
        }
        return id;
    };
    GLuint prog = glCreateProgram();
    glAttachShader(prog, mk(GL_VERTEX_SHADER, vs));
    glAttachShader(prog, mk(GL_FRAGMENT_SHADER, fs));
    glLinkProgram(prog);
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    // GLES3: a draw with gl_VertexID still needs a bound VAO. An empty one is
    // the whole state; without it the draw is rejected and the screen is black.
    GLuint vao = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    std::vector<unsigned char> rgba((size_t)W * H * 4);

    // PRESENTATION. The presenter is created ONCE per phase by shellPhase and
    // handed to every screen, so Home, VP and the player all drive the panel at
    // the SAME size, depth and format. The product therefore never changes the
    // display between screens: a mode/depth/colorimetry change per Home<->play
    // cycle is what left the sink decoding an SDR library as black.
    // (The SDL/EGL window swapchain is not a presenter on this board at all:
    // it adds a plane the CRTC scans, and the buffer stays black while the
    // drawable holds the frame. Measured 2026-11-21.)
    if (!kms.ready())
        fprintf(stderr, "home: no presenter — nothing can be shown\n");
    else
        fprintf(stderr, "home: presenter %dx%d %s\n", kms.width(), kms.height(),
                kms.formatName());

    // The texture is allocated ONCE and repainted in place. A repaint used to
    // re-upload all 3840x2160x4 = 33 MB through glTexImage2D for every key,
    // which was most of the 32-55 ms between a press and the panel. A
    // selection move changes two cards and nothing else, so the caller can
    // hand in the rectangle that changed and only that is uploaded.
    bool texAllocated = false;
    double t_prev = 0.0;
    auto present = [&](const int *dirty) {
        const double t_cairo = now_ms();
        cairo_surface_flush(surf);
        const unsigned char *src = cairo_image_surface_get_data(surf);
        const int stride = cairo_image_surface_get_stride(surf);
        // NO CHANNEL SHUFFLE. Cairo's ARGB32 is BGRA in memory and GLES3 takes
        // GL_BGRA as an upload format, so the surface goes to the GPU as it is.
        const bool packed = (stride == W * 4);
        int x0 = 0, y0 = 0, x1 = W, y1 = H;
        if (dirty && packed && texAllocated) {
            x0 = std::max(0, dirty[0]);
            y0 = std::max(0, dirty[1]);
            x1 = std::min(W, dirty[2]);
            y1 = std::min(H, dirty[3]);
            if (x1 <= x0 || y1 <= y0) { x0 = 0; y0 = 0; x1 = W; y1 = H; }
        }
        const bool full = !packed || (x0 == 0 && y0 == 0 && x1 == W && y1 == H);
        glBindTexture(GL_TEXTURE_2D, tex);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        if (!texAllocated) {
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, W, H, 0, GL_RGBA,
                         GL_UNSIGNED_BYTE, nullptr);
            texAllocated = true;
        }
        if (!packed) {
            // A stride the GPU cannot read as rows: copy row by row, keeping
            // Cairo's byte order so the shader's swizzle still applies.
            for (int y = 0; y < H; y++)
                memcpy(rgba.data() + (size_t)y * W * 4,
                       src + (size_t)y * stride, (size_t)W * 4);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, W, H, GL_RGBA,
                            GL_UNSIGNED_BYTE, rgba.data());
        } else if (full) {
            if (x0 == 0 && (x1 - x0) == W)
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, W, H, GL_RGBA,
                                GL_UNSIGNED_BYTE, src);
            else {
                glPixelStorei(GL_UNPACK_ROW_LENGTH, stride / 4);
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, W, H, GL_RGBA,
                                GL_UNSIGNED_BYTE, src);
                glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            }
        } else {
            glPixelStorei(GL_UNPACK_ROW_LENGTH, stride / 4);
            glTexSubImage2D(GL_TEXTURE_2D, 0, x0, y0, x1 - x0, y1 - y0,
                            GL_RGBA, GL_UNSIGNED_BYTE,
                            src + (size_t)y0 * stride + (size_t)x0 * 4);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        }
        const double t_upload = now_ms();
        const int pw = kms.ready() ? kms.width() : W;
        const int ph = kms.ready() ? kms.height() : H;
        if (kms.ready()) {
            if (!kms.beginFrame()) {
                fprintf(stderr, "home: presenter wait failed; skipping draw\n");
                return;
            }
        } else glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glViewport(0, 0, pw, ph);
        {
            // The capture renderer shares this GL context now, so an error left
            // behind by its last pass would otherwise be blamed on this draw.
            // Drain, then report only what THIS frame did.
            while (glGetError() != GL_NO_ERROR) {}
            static int fbdbg = 0;
            if (kms.ready() && !fbdbg++) {
                const GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
                fprintf(stderr, "home: scanout fbo %u status 0x%x\n",
                        kms.frameFbo(), st);
            }
        }
        {
            // One-shot geometry proof: the drawable SDL reports, the window
            // size, and the viewport actually in force must agree.
            static int dbg = 0;
            if (!dbg++) {
                GLint vp[4] = {0, 0, 0, 0};
                glGetIntegerv(GL_VIEWPORT, vp);
                int dw = 0, dh = 0, ww = 0, wh = 0;
                SDL_GL_GetDrawableSize(win, &dw, &dh);
                SDL_GetWindowSize(win, &ww, &wh);
                fprintf(stderr,
                        "home: W=%d H=%d drawable=%dx%d window=%dx%d "
                        "viewport=%d,%d,%d,%d\n",
                        W, H, dw, dh, ww, wh, vp[0], vp[1], vp[2], vp[3]);
            }
        }
        glDisable(GL_BLEND);
        if (getenv("SH_HOME_SOLID")) {
            // Presentation probe: no texture, no shader. If the panel shows
            // red, GL->scanout works and the defect is in the draw itself.
            glClearColor(1.0f, 0.0f, 0.0f, 1.0f);
            glClear(GL_COLOR_BUFFER_BIT);
        } else {
            glUseProgram(prog);
            glActiveTexture(GL_TEXTURE0);
            glUniform1i(glGetUniformLocation(prog, "uT"), 0);
            glDrawArrays(GL_TRIANGLES, 0, 3);
        }
        if (getenv("SH_HOME_READBACK")) {
            // Per-paint dump: each scanout buffer is checked on its own, so a
            // frame that only goes wrong on the SECOND buffer (the one a flip
            // puts up) cannot hide behind a good first frame.
            static int n = 0;
            if (n < 4) {
                char path[64];
                snprintf(path, sizeof path, "/tmp/gl_read_%d.ppm", n);
                n++;
                std::vector<unsigned char> px((size_t)pw * ph * 4);
                glReadPixels(0, 0, pw, ph, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
                // Bin = the value of a sampled pixel, to catch an all-black
                // buffer without needing the image.
                size_t lit = 0;
                for (size_t i = 0; i < px.size(); i += 4)
                    if (px[i] > 8 || px[i + 1] > 8 || px[i + 2] > 8) lit++;
                fprintf(stderr, "home: readback %s lit=%zu/%zu\n", path, lit,
                        (size_t)px.size() / 4);
                FILE *fp = fopen(path, "wb");
                if (fp) {
                    fprintf(fp, "P6\n%d %d\n255\n", pw, ph);
                    // Memory order IS screen order for a scanout FBO: row 0 of
                    // the buffer is the top scanline.
                    for (int y = 0; y < ph; y++) {
                        const unsigned char *r = &px[(size_t)y * pw * 4];
                        for (int x = 0; x < pw; x++) {
                            fputc(r[x * 4], fp);
                            fputc(r[x * 4 + 1], fp);
                            fputc(r[x * 4 + 2], fp);
                        }
                    }
                    fclose(fp);
                    fprintf(stderr, "home: GL readback %s\n", path);
                }
            }
        }
        {
            const GLenum e = glGetError();
            static int probes = 0;
            if (e && probes++ < 3)
                fprintf(stderr, "home: GL error 0x%x after present\n", e);
            static int painted = 0;
            if (!painted++) fprintf(stderr, "home: first frame presented\n");
        }
        // The flip must not be issued before the GPU has finished writing the
        // buffer: glDrawArrays only queues the work, and the VOP scans whatever
        // is in memory at the next vblank. Without this the second buffer went
        // up black while the FBO readback (which forces a sync) was perfect.
        // libzion_render finishes its own frames for the same reason.
        glFinish();
        if (kms.ready()) {
            // PageFlip (SetCrtc the first time). A refused flip leaves the
            // previous buffer on the panel, so it must never be silent.
            if (!kms.endFrame())
                fprintf(stderr, "home: flip refused (panel keeps the old buffer)\n");
        } else {
            SDL_GL_SwapWindow(win);
        }
        // WHERE THE TIME GOES. One line per repaint: the split between drawing
        // into memory, the texture upload, the draw and the flip is what makes
        // "the UI feels slow" answerable from the journal instead of guessed.
        const double t_flip = now_ms();
        fprintf(stderr,
                "home: present ui=%.1f upload=%.1f %s draw+flip=%.1f\n",
                t_prev > 0.0 ? t_cairo - t_prev : 0.0, t_upload - t_cairo,
                full ? "full 33MB" : "partial", t_flip - t_upload);
        t_prev = t_flip;
    };
    cairo_t *cr = cairo_create(surf);
    // dirty = the surface rectangle (device px) the caller knows it changed;
    // null means the whole frame. Only a selection move passes one.
    auto paint = [&](const int *dirty) {
        cairo_set_source_rgb(cr, 0.03, 0.03, 0.04);
        cairo_paint(cr);
        ui.paint(surf);
        present(dirty);
        // Per-repaint dump: the FIRST frame has no selection, so a one-shot
        // dump could never show the focus ring. Opt-in, one file, overwritten.
        if (getenv("SH_HOME_DUMP"))
            cairo_surface_write_to_png(surf, "/tmp/home.png");
    };
    // NO FIRST FRAME HERE. The source vocabulary is built below, and a card
    // bakes its source sticker into its cached surface: painting before
    // set_sources() left every card on the first screen without its tag, and
    // the cache then kept it that way. The first frame is painted after
    // source_setup(), which is why it lives further down.

    // WHAT IS ACTUALLY THERE — PER SOURCE. The grid is a database SNAPSHOT of
    // every root: the USB volume under /media/pi/<label>, SMB/NFS shares under
    // /mnt/<name> (source types are applied by unplugged-sources-apply.sh).
    // A switched-off drive or a server that went away removes nothing from the
    // grid; "is this source there NOW?" is asked separately, because a rescan
    // is slow on a big library and PRUNES rows. Each root is probed OFF the
    // UI thread: a CIFS share is mounted `soft`, but a dead server still costs
    // a timeout and the library screen must never freeze on it.
    struct SourceRoot {
        std::string root, label;
        bool network = false;
        std::atomic<long long> lastOk{0};   // ms of the last good probe
        std::atomic<bool> checked{false};   // a probe has started at least once
    };
    struct SourceState {
        std::vector<std::unique_ptr<SourceRoot>> roots;
        std::atomic<bool> stop{false};
    };
    // The current root set and its worker. Replaced wholesale when the roots
    // change: the old worker is told to stop and exits at its next tick, and
    // its state stays alive through the thread's own shared_ptr until then.
    std::shared_ptr<SourceState> srcState;
    struct SourceProbeStop {
        std::shared_ptr<SourceState> s;
        ~SourceProbeStop() { if (s) s->stop.store(true); }
        void reset(std::shared_ptr<SourceState> next) {
            if (s) s->stop.store(true);
            s = std::move(next);
        }
    } probeNow;
    // ONE PLACE THAT KNOWS THE ROOTS. Stickers and probes are both derived from
    // the catalogue's roots; rebuilding both together is what makes a share
    // added from the phone show up — sticker, title count, availability — while
    // the library screen is still open.
    auto source_setup = [&]() {
        // STORAGE SOURCES for the colour-coded tags: typed from
        // ~/.unplugged/sources.conf (types the page writes) or from where the
        // mount lives. The UI only matches paths; this is the vocabulary.
        std::map<std::string, std::string> mountType;   // /mnt/<name> -> type
        std::vector<std::string> plexNames;             // pseudo-roots
        const std::string conf =
            std::string(home ? home : ".") + "/.unplugged/sources.conf";
        if (FILE *f = fopen(conf.c_str(), "r")) {
            char line[512];
            while (fgets(line, sizeof line, f)) {
                const std::string l(line);
                const size_t p1 = l.find('|');
                const size_t p2 = p1 == std::string::npos
                                      ? std::string::npos
                                      : l.find('|', p1 + 1);
                if (p1 == std::string::npos || p2 == std::string::npos) continue;
                const std::string type = l.substr(0, p1);
                const std::string sname = l.substr(p1 + 1, p2 - p1 - 1);
                mountType[sname] = type;
                // Plex has no mountpoint: its titles are rows whose path is
                // "plex:<name>:<part key>", so the sticker is matched on that
                // prefix instead of on a directory.
                if (type == "plex") plexNames.push_back(sname);
            }
            fclose(f);
        }
        std::vector<Ui::UiSource> srcs;
        for (const auto &r : catalog.roots()) {
            Ui::UiSource s;
            s.prefix = r;
            const size_t sl = r.find_last_of('/');
            const std::string base =
                (sl == std::string::npos) ? r : r.substr(sl + 1);
            if (r.rfind("/media/", 0) == 0 || r.rfind("/run/media/", 0) == 0) {
                s.kind = "USB";
                s.name = base;
                s.col[0] = 0.36; s.col[1] = 0.82; s.col[2] = 0.48;
            } else if (r.rfind("/mnt/", 0) == 0) {
                const auto it = mountType.find(base);
                const std::string t =
                    it == mountType.end() ? std::string() : it->second;
                if (t == "smb") {
                    s.kind = "SMB";
                    s.col[0] = 0.38; s.col[1] = 0.66; s.col[2] = 0.98;
                } else if (t == "nfs") {
                    s.kind = "NFS";
                    s.col[0] = 0.30; s.col[1] = 0.79; s.col[2] = 0.69;
                } else if (t == "plex") {
                    s.kind = "PLEX";
                    s.col[0] = 0.92; s.col[1] = 0.68; s.col[2] = 0.24;
                } else {
                    s.kind = "NET";
                    s.col[0] = 0.60; s.col[1] = 0.68; s.col[2] = 0.86;
                }
                s.name = base;
            } else {
                s.kind = "LOCAL";
                s.col[0] = 0.55; s.col[1] = 0.55; s.col[2] = 0.58;
            }
            fprintf(stderr, "home: source %s -> %s\n", r.c_str(), s.kind.c_str());
            srcs.push_back(s);
        }
        // PLEX pseudo-roots: a title's path is "plex:<name>:<part key>", and
        // the UI matches the longest prefix, so this gives Plex cards their
        // own sticker without pretending a directory exists.
        for (const auto &n : plexNames) {
            Ui::UiSource s;
            s.prefix = "plex:" + n + ":";
            s.kind = "PLEX";
            s.name = n;
            s.col[0] = 0.92; s.col[1] = 0.68; s.col[2] = 0.24;
            srcs.push_back(s);
        }
        ui.set_sources(std::move(srcs));

        auto state = std::make_shared<SourceState>();
        for (const auto &r : catalog.roots()) {
            // Only MOUNTED VOLUMES are sources that can disappear. A root that
            // lives on the card itself (/home/pi/media, the seeded library) is
            // always there, and probing it as if it were a drive produced a
            // permanent "Source unavailable: media" banner while the USB was
            // mounted and perfectly readable.
            const bool external = r.rfind("/media/", 0) == 0 ||
                                  r.rfind("/run/media/", 0) == 0 ||
                                  r.rfind("/mnt/", 0) == 0;
            if (!external) continue;
            auto s = std::make_unique<SourceRoot>();
            s->root = r;
            s->network = r.rfind("/mnt/", 0) == 0;
            const size_t sl = r.find_last_of('/');
            s->label = (sl == std::string::npos || sl + 1 >= r.size())
                           ? r
                           : r.substr(sl + 1);
            state->roots.push_back(std::move(s));
        }
        if (!state->roots.empty()) {
            std::thread([state]() {
                while (!state->stop.load()) {
                    // The mount table is the non-blocking answer to "mounted?";
                    // a stat on the root answers "reachable?" for soft mounts.
                    std::vector<std::string> mounted;
                    if (FILE *f = fopen("/proc/self/mountinfo", "r")) {
                        char line[4096];
                        while (fgets(line, sizeof line, f)) {
                            int field = 0;
                            char *p = line;
                            std::string field5;
                            for (char *q = line;; q++) {
                                if (*q == ' ' || *q == '\n' || *q == 0) {
                                    if (field == 4) field5.assign(p, q);
                                    field++;
                                    p = q + 1;
                                    if (*q == 0 || *q == '\n') break;
                                }
                            }
                            if (field5.empty()) continue;
                            // Octal escapes: "\040" is a space, and a USB volume
                            // can be labelled "New Volume".
                            std::string out;
                            for (size_t i = 0; i < field5.size(); i++) {
                                if (field5[i] == '\\' && i + 3 < field5.size() &&
                                    field5[i + 1] >= '0' && field5[i + 1] <= '7' &&
                                    field5[i + 2] >= '0' && field5[i + 2] <= '7' &&
                                    field5[i + 3] >= '0' && field5[i + 3] <= '7') {
                                    out += (char)((field5[i + 1] - '0') * 64 +
                                                  (field5[i + 2] - '0') * 8 +
                                                  (field5[i + 3] - '0'));
                                    i += 3;
                                } else {
                                    out += field5[i];
                                }
                            }
                            mounted.push_back(out);
                        }
                        fclose(f);
                    }
                    for (auto &s : state->roots) {
                        s->checked.store(true);
                        bool isMounted = false;
                        for (const auto &m : mounted)
                            if (m == s->root) {
                                isMounted = true;
                                break;
                            }
                        bool ok = false;
                        if (isMounted) {
                            struct stat st{};
                            ok = stat(s->root.c_str(), &st) == 0;
                        }
                        s->lastOk.store(ok ? (long long)now_ms() : 0);
                    }
                    for (int i = 0; i < 30 && !state->stop.load(); i++)
                        usleep(100 * 1000);
                }
            }).detach();
        }
        probeNow.reset(state);
        srcState = state;
    };
    source_setup();
    // The first frame, WITH the source vocabulary in place: a card bakes its
    // sticker into its cached surface, so painting earlier than this is what
    // made the tags disappear.
    paint(nullptr);
    // A probe that has not SUCCEEDED in 15 s is an unavailable source (this is
    // what a hung CIFS stat looks like from the UI's side).
    auto source_online = [&](const SourceRoot &s) -> bool {
        if (!s.checked.load()) return true;      // first probe still running
        const long long t = s.lastOk.load();
        return t != 0 && now_ms() - (double)t < 15000.0;
    };
    auto root_of = [&](const std::string &path) -> SourceRoot * {
        SourceRoot *best = nullptr;
        size_t bestLen = 0;
        for (auto &s : srcState->roots) {
            if (path.rfind(s->root, 0) != 0) continue;
            if (path.size() != s->root.size() && path[s->root.size()] != '/')
                continue;
            if (s->root.size() > bestLen) {
                best = s.get();
                bestLen = s->root.size();
            }
        }
        return best;
    };
    bool sourceOfflineShown = false;
    std::string sourceOfflineList;
    std::vector<std::string> offlineRootsShown;
    // A root with no titles in the library has nothing to warn about and nothing
    // to hide: an auto-discovered USB root left behind by a scan, or a share
    // whose rows were wiped, used to put "Source unavailable: X" on the panel
    // forever, which reads as "the wipe did not work".
    auto root_has_items = [&](const std::string &root) {
        for (const auto &it : catalog.items()) {
            if (it.path.size() > root.size() &&
                it.path.compare(0, root.size(), root) == 0 &&
                (root.back() == '/' || it.path[root.size()] == '/'))
                return true;
        }
        return false;
    };
    auto refresh_sources = [&](bool alwaysPaint) {
        std::string off;
        std::vector<std::string> offlineRoots;
        for (auto &s : srcState->roots)
            if (!source_online(*s)) {
                if (!root_has_items(s->root)) continue;
                if (!off.empty()) off += ", ";
                off += s->label;
                offlineRoots.push_back(s->root);
            }
        const bool any = !off.empty();
        if (!any && !alwaysPaint && !sourceOfflineShown) return;
        const bool changed = any != sourceOfflineShown ||
                             off != sourceOfflineList;
        sourceOfflineShown = any;
        sourceOfflineList = off;
        std::string msg;
        if (any)
            msg = "Source unavailable: " + off +
                  " — its titles are hidden until it is back.";
        ui.set_source_offline(any, msg.empty() ? nullptr : msg.c_str());
        // A GONE SOURCE TAKES ITS CARDS WITH IT — from the screen, not from the
        // database. Rows and progress are the user's and are never pruned; a
        // drive that is unplugged simply stops being laid out, and its titles
        // come back when the probe sees it again.
        const bool rootsChanged = offlineRoots != offlineRootsShown;
        offlineRootsShown = offlineRoots;
        if (rootsChanged) {
            fprintf(stderr, "home: sources offline [%s] — their cards are hidden\n",
                    off.empty() ? "none" : off.c_str());
            ui.set_offline_prefixes(offlineRoots);
            ui.layout();
        }
        if (changed || rootsChanged || alwaysPaint) paint(nullptr);
    };
    refresh_sources(false);

    // NO HOME INFO. The card's values are source facts (what was received,
    // what the renderer measured, what the output carries); with no title and
    // no input there is nothing true to show, so INFO is inert here. The
    // player and the HDMI input own it.
#if 0
    auto buildInfo = [&]() {
        char b[160];
        char host[64] = {0};
        gethostname(host, sizeof host - 1);
        char ipBuf[64] = {0};
        local_ipv4(ipBuf, sizeof ipBuf);
        auto R = [&](const char *k) { return ctx.router.get(k); };
        auto S = [&](const char *k, const char *fmt) -> std::string {
            snprintf(b, sizeof b, fmt, R(k));
            return b;
        };
        infoCard = InfoCard{};
        infoCard.heading = "Home information";
        const std::string fmts = spdif_list(ctx.sinkFormats);
        infoCard.badge = fmts.empty() ? "HOME" : "HOME · " + fmts;
        infoCard.title = "Unplugged " + std::string(app_version());
        {
            snprintf(b, sizeof b, "%d titles · %d hidden",
                     (int)catalog.items().size(), catalog.hidden_count());
            infoCard.position = b;
        }
        const bool mc = R("postfx.mc") > 0.5;
        const bool nls = R("geo.nls") > 0.5;
        const bool grade = R("zion.enabled") > 0.5;
        const char *curve = "Unplugged";
        infoCard.quick = {
            {"LIBRARY", b, "drive: as scanned", "—"},
            {"USER TRIM", std::string(curve) + " · " + (grade ? "grade on" : "grade off"),
             "MC " + std::string(mc ? "on" : "off"), nls ? "NLS on" : "NLS off"},
            {"AUDIO", ctx.sinkBitstream ? "bitstream available" : "PCM only",
             spdif_list(ctx.sinkFormats), "—"},
            {"OUTPUT", "3840x2160 · 60 Hz", "10-bit RGB", "—"},
            {"SYSTEM", host, ipBuf, "—"},
        };
        // Accuracy over decoration: say "—" for anything this screen does not
        // own instead of inventing a value.
        infoCard.quick[0].l2 = srcState->roots.empty()
                                   ? "no media roots"
                                   : (source_online(*srcState->roots[0])
                                          ? "source online"
                                          : "SOURCE OFFLINE");
        infoCard.quick[0].l3 = srcState->roots.empty()
                                   ? "—"
                                   : srcState->roots[0]->label;
        infoCard.left = {
            {"SYSTEM",
             {{"BOARD", host},
              {"ADDRESS", ipBuf},
              {"BUILD", build_tag().shortForm},
              {"APP", app_version()},
              {"PRESET", ctx.presets.active().empty() ? "Default"
                                                      : ctx.presets.active()}}},
            {"LIBRARY",
             {{"TITLES", std::to_string(catalog.items().size())},
              {"HIDDEN", std::to_string(catalog.hidden_count())},
              {"SOURCES", std::to_string(srcState->roots.size())}}},
        };
        infoCard.middle = {
            {"OUTPUT", {{"MODE", "3840 x 2160"}, {"REFRESH", "60 Hz"},
                        {"DEPTH", "10-bit RGB"}, {"GAMUT", "BT.2020"}}},
            {"APPLIED",
             {{"TONE CURVE", curve},
              {"ZION GRADE", grade ? "Active" : "Off (switch is off)"},
              {"ML MODE",
              R("zion.toneMode") >= 1.5   ? "AUTO"
              : R("zion.toneMode") >= 0.5 ? "Grade only"
                                          : "Off"},
              {"MICRO CONTRAST", mc ? "on" : "off"},
              {"NLS", nls ? "on" : "off"},
              {"DITHER", R("out.dither10") > 0.5 ? "10-bit" : "8-bit"},
              {"3D LUT",
              R("zion.gradeLut") >= 2.5   ? "Full 3D"
              : R("zion.gradeLut") >= 1.5 ? "Greyscale"
              : R("zion.gradeLut") >= 0.5 ? "Gamma only"
                                          : "off"}}},
        };
        infoCard.right = {
            {"USER TRIM",
             {{"EXPOSURE", S("hdr.exposureTrim", "%+.0f")},
              {"SHADOW DETAIL", S("hdr.shadowLift", "%+.0f")},
              {"CONTRAST", S("hdr.punch", "%+.0f")},
              {"SDR DISPLAY NITS", S("hdr.sdrNits", "%.0f")},
              {"GAMUT CAPACITY (709)", S("hdr.gamutCap", "%.2f")},
              {"HIGHLIGHT DESAT", S("hdr.hiDesat", "%.2f")}}},
        };
        infoCard.diag = {
            {"SESSION",
             {{"MODE", "HOME"}, {"STATE", grade ? "running" : "idle"},
              {"SOURCES", std::to_string(srcState->roots.size())}}},
        };
    };
    drawOverlay = [&](cairo_t *cr2) {
        if (infoLevel <= 0) return;
        if (infoDirty) {
            buildInfo();
            infoDirty = false;
        }
        info_card_paint(cr2, W, H, infoCard, infoLevel);
    };
#endif

    auto do_action = [&](const std::string &a) -> int {
        if (a == "up") ui.move_selection(0, -1);
        else if (a == "down") ui.move_selection(0, 1);
        else if (a == "left") ui.move_selection(-1, 0);
        else if (a == "right") ui.move_selection(1, 0);
        else if (a == "back") {
            if (ui.tab_focus() >= 0) {
                ui.clear_tab_focus();   // BACK leaves the tab row, not the screen
            } else {
                // BACK remembers where it came from: the seasons list selects
                // the season you were in, the shows grid selects that show.
                const std::string showBefore = ui.tv_show();
                const int seasonBefore = ui.tv_season();
                if (ui.back()) {
                    if (!showBefore.empty() && !ui.tv_show().empty())
                        ui.select_season(seasonBefore);
                    else if (!showBefore.empty())
                        ui.select_show(showBefore);
                }
            }
        }
        else if (a == "home") {
            ui.set_view(0);
            ui.select_first();
            ui.scroll_by(-1000000);
        }
        else if (a == "info") {
            // Inert on the library screen: there is no source, so every value
            // the card would show is meaningless. The player and HDMI input
            // own INFO.
        }
        else if (a == "hide" || a == "restore") {
            // HIDE takes the selected card out of the library (test files,
            // discs never wanted in the grid); RESTORE brings them all back.
            // The list is a sidecar file, so the media index is untouched.
            //
            // The CURSOR keeps its slot: the card that slid into the hidden
            // card's place gets the highlight. Clearing it sent the selection
            // back to the first card, so hiding several test files in a row
            // meant walking the whole list again each time.
            const int idx = ui.selection_index();
            if (a == "hide") {
                const UiCard *card = ui.card_at(idx);
                if (card && card->kind == UiCard::ITEM && card->item)
                    catalog.hide_path(card->item->path);
            } else {
                catalog.unhide_all();
            }
            // Every card pointer belongs to the catalog that is being replaced.
            ui.select(nullptr);
            catalog.open(db);
            ui.layout();
            if (idx >= 0) {
                // Walk back only if the slot no longer exists (the last card
                // was the one removed).
                for (int i = idx; i >= 0; i--) {
                    const UiCard *c = ui.card_at(i);
                    if (c && c->kind == UiCard::ITEM && c->item) {
                        ui.select(c->item);
                        break;
                    }
                }
                ui.layout();
            }
        }
        else if (a == "ok") {
            if (ui.tab_focus() >= 0) {
                // OK on a tab changes place and drops the focus back into the
                // content, one step: UP, LEFT/RIGHT, OK.
                const int v = ui.tab_focus();
                ui.clear_tab_focus();
                ui.set_view(v);
                ui.move_selection(0, 0);   // land on the first card
            } else {
                const UiCard *card = ui.card_at(ui.selection_index());
                if (!card) {
                    ui.move_selection(0, 1);
                } else if (card->kind == UiCard::SHOW) {
                    // COPY BEFORE RELAYOUT: enter_show() rebuilds cards_, which
                    // invalidates `card` — reading card->title afterwards read
                    // freed memory (it came back as "Episode 1" and the resume
                    // selection silently found no episodes).
                    const std::string show = card->title;
                    ui.enter_show(show);
                    // RESUME, not E01: a single-season show opens on its
                    // in-progress (or first unwatched) episode; a multi-season
                    // one opens on the season that holds it.
                    if (ui.tv_season() > 0)
                        ui.select_resume_episode(show, ui.tv_season());
                    else
                        ui.select_resume_season(show);
                } else if (card->kind == UiCard::SEASON) {
                    const int season = card->season;   // same invalidation
                    ui.enter_season(season);
                    ui.select_resume_episode(ui.tv_show(), season);
                } else if (card->kind == UiCard::ITEM && card->item) {
                    // THE SOURCE MAY BE GONE. Handing a dead path to mpv ends
                    // in a silent bounce back to Home; say which source and
                    // stay here. The verdict is per ROOT, so one dead share
                    // does not block a title on a healthy drive.
                    //
                    // COPY FIRST: `card` points into cards_, which any relayout
                    // invalidates (enter_show did exactly that to the resume
                    // path — see the SHOW branch above).
                    const std::string path = card->item->path;
                    const std::string title = card->title;
                    SourceRoot *src = root_of(path);
                    // A PLEX ROW IS A URL. stat() can never succeed on
                    // "plex:<source>:<part key>", so the filesystem test
                    // refused every Plex title — the whole feature could be
                    // reached and then not played. Its "present" is the server
                    // answering, the same probe /sources uses.
                    const bool isPlex = path.rfind("plex:", 0) == 0;
                    struct stat st{};
                    const bool present = isPlex
                        ? uq::plex_path_reachable(path)
                        : stat(path.c_str(), &st) == 0;
                    const bool srcOffline = src && !source_online(*src);
                    if (!present || srcOffline) {
                        std::string label;
                        if (isPlex) {
                            const size_t c2 = path.find(':', 5);
                            label = "Plex (" +
                                path.substr(5, c2 == std::string::npos
                                                   ? std::string::npos
                                                   : c2 - 5) + ")";
                        } else {
                            label = src ? src->label
                                        : std::string("media source");
                        }
                        fprintf(stderr,
                                "home: play refused — source '%s' not "
                                "available: %s\n",
                                label.c_str(), path.c_str());
                        const std::string msg =
                            "Source unavailable: " + label +
                            (isPlex
                                 ? " — the server did not answer. Check that "
                                   "it is running and on this network."
                                 : " — check the drive's power or the server, "
                                   "then replug it. Playing is disabled until "
                                   "then.");
                        ui.set_source_offline(true, msg.c_str());
                        paint(nullptr);
                        return 0;
                    }
                    // CAPTURE THE PLACE AND THE NEIGHBOURS BEFORE PLAYING. Once
                    // the title is watched the grid re-sorts (CONTINUE/NEW/
                    // WATCHED), so "next" must be answered now, against the
                    // order the user is looking at.
                    {
                        HomeReturn h;
                        h.valid = true;
                        h.view = (int)ui.view();
                        h.show = ui.tv_show();
                        h.season = ui.tv_season();
                        h.kind = HomeReturn::ITEM;
                        h.path = path;
                        ctx.homeReturn = h;
                        ctx.autoOn =
                            ctx.router.get("pb.prefAutoNextEpisode") > 0.5;
                        ctx.autoShow.clear();
                        ctx.autoSeason = 0;
                        ctx.autoNextEpisode.clear();
                        ctx.autoNextSeason = 0;
                        ctx.autoNextShow.clear();
                        ctx.autoNextMovie.clear();
                        ctx.autoChainOk = false;   // cleared EVERY launch
                        Catalog::EpisodeParts ep;
                        if (Catalog::parse_episode(card->item->title, ep)) {
                            ctx.autoShow = ep.show;
                            ctx.autoSeason = ep.season;
                            const auto eps = catalog.episodes(ep.show, ep.season);
                            for (size_t i = 0; i + 1 < eps.size(); i++)
                                if (eps[i]->path == path) {
                                    ctx.autoNextEpisode = eps[i + 1]->path;
                                    break;
                                }
                            ctx.autoNextSeason =
                                ui.next_season(ep.show, ep.season);
                            ctx.autoNextShow = ui.next_show_name(ep.show);
                            // Arm the countdown only when the next episode is
                            // actually there: an unmounted drive must not park
                            // the panel on a countdown that cannot play.
                            if (ctx.autoOn && !ctx.autoNextEpisode.empty()) {
                                struct stat nst {};
                                ctx.autoChainOk =
                                    stat(ctx.autoNextEpisode.c_str(), &nst) == 0;
                            }
                        } else {
                            ctx.autoNextMovie = ui.next_movie_path(path);
                        }
                    }
                    ctx.playPath = path;
                    ctx.playTitle = title;
                    // THE CLICK IS THE EVENT. From here until the player
                    // takes the display the panel says what is happening;
                    // there is no timer — the screen lives exactly as long as
                    // the handover does.
                    status_frame(kms, "Starting", title.c_str(),
                                 path.c_str());
                    fprintf(stderr, "home: play %s\n", ctx.playPath.c_str());
                    return 1;
                }
            }
        }
        // Every remote key is logged with what it landed on, so a navigation
        // report from the phone can be matched against the screen.
        {
            const UiCard *sel = ui.card_at(ui.selection_index());
            fprintf(stderr, "home: key %-5s sel=%d view=%d tab=%d at(%d,%d) [%s]\n",
                    a.c_str(), ui.selection_index(), (int)ui.view(),
                    ui.tab_focus(),
                    sel ? sel->x : -1, sel ? sel->y : -1,
                    sel ? (sel->kind == UiCard::SHOW ? sel->title.c_str()
                          : sel->kind == UiCard::SEASON ? "season"
                                                        : "item")
                        : "-");
        }
        ui.layout();
        return 0;
    };

    // Nothing is selected when the screen opens, so the first arrow press used
    // to spend itself on selecting card 0 — it read as a dropped key. Start on
    // the first card: the ring is visible from the first frame and every press
    // moves.
    if (ui.selection_index() < 0) ui.move_selection(0, 0);

    bool run = true;
    int result = 0;
    double lastFacts = -1e9;
    unsigned lastSnap = ctx.homeSnap.load();
    // What the banner currently shows. These are PER CALL, not static: the Ui
    // object is rebuilt every time this screen opens, so a static cache that
    // survived the player handover suppressed the set_board_* calls on the
    // fresh Ui — after playback the name, address and QR simply vanished.
    std::string shownName, shownUrl, shownIp;
    // Hotplug watch: the automounter drops a request file, the scan runs in a
    // child, and the grid reloads when the database changes.
    const std::string rescanMarker = ctlRunDir + "/rescan.request";
    const std::string rescanDone = ctlRunDir + "/rescan.done";
    double rescanWatchAt = 0.0;
    bool scanning = false;
    // The minute the clock was last drawn, so the loop repaints exactly when
    // the corner changes and not on every iteration.
    long long lastClockMinute = (long long)(time(nullptr) / 60);
    // The media roots are re-checked on a slow timer, so switching the drive
    // off while the library is on screen lights the warning within seconds.
    double lastSourceCheck = 0.0;
    while (run) {
        // AUTO-LAUNCH. The player's countdown expired and named the next
        // episode; the place it set is already selected above, so "OK" here is
        // exactly what a remote press would do — same status frame, same
        // per-file setup (DV profile, audio, subtitles).
        if (ctx.autoLaunch) {
            ctx.autoLaunch = false;
            const int r = do_action("ok");
            if (r) {
                result = r;
                break;
            }
        }
        std::string a;
        // DRAIN FIRST, PAINT ONCE. A repaint costs a 4K Cairo pass, a 33 MB
        // texture upload and a flip, so painting between queued keys made a
        // burst of presses play back slowly — the "clicks act with latency"
        // report. The keys are applied to the model in order, then the screen
        // is updated once, which is also what a person expects to see.
        //
        // WHAT CHANGED, NOT EVERYTHING. A pure selection move changes two
        // cards; the whole frame used to go back up the bus for that. The
        // placement is captured before the keys are applied, so the upload can
        // be limited to the union of the old and new card boxes — but ONLY when
        // the layout provably did not move (card 0's position is the witness),
        // the view and the tab focus are the same, and every key was a move.
        // Anything else repaints the whole frame; SH_PARTIAL=0 forces that for
        // an A/B.
        struct NavSnap {
            int sel = -1;
            int refx = 0, refy = 0;
            bool refOk = false;
            int view = 0, tab = -1, season = 0;
            std::string show;
        };
        auto nav_snap = [&]() {
            NavSnap s;
            s.sel = ui.selection_index();
            int x = 0, y = 0, w = 0, h = 0;
            s.refOk = ui.card_screen_rect(0, &x, &y, &w, &h);
            s.refx = x;
            s.refy = y;
            s.view = ui.view();
            s.tab = ui.tab_focus();
            s.season = ui.tv_season();
            s.show = ui.tv_show();
            return s;
        };
        const NavSnap navBefore = nav_snap();
        bool acted = false, onlyMoves = true;
        double navAt = 0.0;
        while (true) {
            {
                std::lock_guard<std::mutex> lk(ctx.navMu);
                if (ctx.navQ.empty()) break;
                a = ctx.navQ.front();
                ctx.navQ.pop_front();
            }
            if (!acted) navAt = now_ms();
            acted = true;
            if (a != "up" && a != "down" && a != "left" && a != "right")
                onlyMoves = false;
            const int r = do_action(a);
            if (r) {
                result = r;
                run = false;
                // LEAVING THE SCREEN: the action already put its own frame on
                // the panel (the "Starting" screen for a play). Repainting the
                // library here would flip straight over it — which is exactly
                // why that screen was never seen: it lived one frame.
                acted = false;
                break;
            }
        }
        if (acted) {
            const bool allowPartial =
                !getenv("SH_PARTIAL") || atoi(getenv("SH_PARTIAL")) != 0;
            int dirty[4] = {0, 0, W, H};
            bool partial = false;
            if (allowPartial && onlyMoves) {
                const NavSnap navAfter = nav_snap();
                const bool same = navBefore.refOk && navAfter.refOk &&
                                  navBefore.refx == navAfter.refx &&
                                  navBefore.refy == navAfter.refy &&
                                  navBefore.view == navAfter.view &&
                                  navBefore.tab == navAfter.tab &&
                                  navBefore.season == navAfter.season &&
                                  navBefore.show == navAfter.show;
                int x0 = W, y0 = H, x1 = 0, y1 = 0;
                auto add_box = [&](int index) {
                    int x = 0, y = 0, w = 0, h = 0;
                    if (!ui.card_screen_rect(index, &x, &y, &w, &h)) return;
                    // The ring, the glow and the caption sit outside the
                    // poster box: pad generously rather than leave a smear.
                    const int pad = 28, below = 48;
                    x0 = std::min(x0, x - pad);
                    y0 = std::min(y0, y - pad);
                    x1 = std::max(x1, x + w + pad);
                    y1 = std::max(y1, y + h + below);
                };
                if (same) {
                    add_box(navBefore.sel);
                    add_box(navAfter.sel);
                }
                if (same && x1 > x0 && y1 > y0) {
                    // Design units -> device pixels (the UI works in 1080p).
                    const double k = H / 1080.0;
                    dirty[0] = std::max(0, (int)(x0 * k));
                    dirty[1] = std::max(0, (int)(y0 * k));
                    dirty[2] = std::min(W, (int)(x1 * k + 1));
                    dirty[3] = std::min(H, (int)(y1 * k + 1));
                    partial = dirty[2] > dirty[0] && dirty[3] > dirty[1];
                }
            }
            paint(partial ? dirty : nullptr);
            fprintf(stderr, "home: drew in %.1f ms\n", now_ms() - navAt);
        }
        // Settings changed from the phone while the library is up must be
        // written too. Only the VP and player loops used to tick the presets,
        // so a row changed on this screen lived in memory and vanished on the
        // next restart — the "Enable ML grade keeps coming back off" trap.
        ctx.presets.tick(now_ms());
        // A DRIVE PLUGGED IN WHILE THE LIBRARY IS UP. The automounter leaves a
        // request; the scan runs detached (never on this thread, so the grid
        // keeps responding) and the catalog is reloaded when the database
        // changes. This is the whole point of the marker: no command, no
        // restart, no blocked UI.
        if (now_ms() - rescanWatchAt > 1000.0) {
            rescanWatchAt = now_ms();
            if (access(rescanMarker.c_str(), F_OK) == 0) {
                unlink(rescanMarker.c_str());
                if (!scanning) {
                    scanning = true;
                    system("setsid /home/pi/shell/rescan_library.sh "
                           ">/dev/null 2>&1 &");
                    fprintf(stderr, "home: media appeared — scanning in the "
                                    "background\n");
                }
            } else if (access(rescanDone.c_str(), F_OK) == 0) {
                // ANY finished scan reloads this screen — not only one this
                // loop asked for. A network source added from the phone is
                // applied by unplugged-sources.service, which runs the same
                // scan and writes the same completion marker; requiring
                // `scanning` here meant its titles (and its sticker, and its
                // availability probe) only appeared after leaving Home and
                // coming back.
                unlink(rescanDone.c_str());
                scanning = false;
                const int keep = ui.selection_index();
                ui.select(nullptr);
                catalog.open(db);
                ui.layout();
                if (keep >= 0)
                    for (int i = keep; i >= 0; i--) {
                        const UiCard *c = ui.card_at(i);
                        if (c && c->kind == UiCard::ITEM && c->item) {
                            ui.select(c->item);
                            break;
                        }
                    }
                ui.layout();
                // The roots changed with the scan: sticker vocabulary and the
                // probe set are rebuilt, not inherited from screen entry.
                source_setup();
                ui.layout();
                paint(nullptr);
                fprintf(stderr, "home: library reloaded after scan\n");
            }
        }
        if (ctx.modeReq.load() != 0) {
            const int want = ctx.modeReq.exchange(0);
            if (want == 1) {   // Video Processor
                result = 2;
                run = false;
                break;
            }
        }
        // The release channel answers on its own thread; the bar re-reads it
        // once a second and REPAINTS when it changes — setting the string
        // alone changed nothing on the glass (this screen paints on events,
        // not per frame).
        {
            static double lastUpd = -1e9;
            static std::string lastUpdTxt;
            if (now_ms() - lastUpd > 1000.0) {
                lastUpd = now_ms();
                std::string t = update_available_version();
                if (t != lastUpdTxt) {
                    lastUpdTxt = t;
                    ui.set_update(t.c_str());
                    fprintf(stderr, "shell: update badge '%s'\n", t.c_str());
                    paint(nullptr);
                }
            }
        }
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) {
                result = 0;
                run = false;
                break;
            }
            if (ev.type != SDL_KEYDOWN) continue;
            const SDL_Keycode k = ev.key.keysym.sym;
            if (k == SDLK_q) {
                result = 0;
                run = false;
                break;
            }
            if (k == SDLK_UP) { do_action("up"); paint(nullptr); }
            else if (k == SDLK_DOWN) { do_action("down"); paint(nullptr); }
            else if (k == SDLK_LEFT) { do_action("left"); paint(nullptr); }
            else if (k == SDLK_RIGHT) { do_action("right"); paint(nullptr); }
            else if (k == SDLK_RETURN || k == SDLK_KP_ENTER) {
                const int r = do_action("ok");
                if (r) { result = r; run = false; break; }
                paint(nullptr);
            } else if (k == SDLK_ESCAPE || k == SDLK_BACKSPACE) {
                do_action("back");
                paint(nullptr);
            }
        }
        // The clock in the top-right corner is part of the frame, so the frame
        // has to be redrawn when the minute rolls over — otherwise a static
        // library screen would show the time it was last touched. Once a
        // minute, and it is the only timed repaint on this screen.
        {
            const long long minute = (long long)(time(nullptr) / 60);
            if (minute != lastClockMinute) {
                lastClockMinute = minute;
                paint(nullptr);
            }
        }
        if (now_ms() - lastSourceCheck > 2000.0) {
            lastSourceCheck = now_ms();
            refresh_sources(false);
        }
                // DASHBOARD SNAPSHOT. The page's PNG button works while a title plays
        // (the player's VO writes the frame); on HOME the frame is this Cairo
        // surface, so the same button is answered here, on this thread. Written
        // to a temp file and renamed: the HTTP server must never read a
        // half-written PNG.
        if (ctx.homeSnap.load() != lastSnap) {
            lastSnap = ctx.homeSnap.load();
            const char *sp = getenv("SH_SNAP_PATH");
            if (!sp || !*sp) sp = "/tmp/zion_snap.png";
            char tmp[160];
            snprintf(tmp, sizeof tmp, "%s.tmp", sp);
            cairo_surface_flush(surf);
            if (cairo_surface_write_to_png(surf, tmp) == CAIRO_STATUS_SUCCESS) {
                if (rename(tmp, sp) == 0)
                    fprintf(stderr, "home: snapshot -> %s\n", sp);
                else
                    unlink(tmp);
            } else {
                unlink(tmp);
                fprintf(stderr, "home: snapshot write failed\n");
            }
        }
        const double now = now_ms();
        if (now - lastFacts > 500.0) {
            lastFacts = now;
            HttpApi::Facts f;
            f.mode = "Home";
            f.signal = "Library";
            f.fps = 0.0;
            f.drops = -1;
            f.outW = W;
            f.outH = H;
            facts_output_now(f, W, H);
            fillHardware(f);
            ctx.http.setFacts(f);
            // The name and the page URL can change at any moment (the page sets
            // the name; DHCP moves the address); redraw when either does, so
            // the banner — including its QR — is never a minute behind.
            // With no name set, the banner shows the hostname: a box with a
            // QR and an IP but no identity is one you cannot tell apart from
            // its neighbour.
            const char *nm =
                (f.name && *f.name) ? f.name : (f.host ? f.host : "");
            const char *u = f.url ? f.url : "";
            const char *a = f.ip ? f.ip : "";
            if (shownName != nm || shownUrl != u || shownIp != a) {
                shownName = nm;
                shownUrl = u;
                shownIp = a;
                ui.set_board_name(shownName.c_str());
                ui.set_board_url(shownUrl.c_str());
                ui.set_board_ip(shownIp.c_str());
                fprintf(stderr, "home: banner name='%s' ip='%s' url='%s'\n",
                        shownName.c_str(), shownIp.c_str(), shownUrl.c_str());
                paint(nullptr);
            }
        }
        usleep(20 * 1000);
    }
    cairo_destroy(cr);
    cairo_surface_destroy(surf);
    glDeleteTextures(1, &tex);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(prog);
    return result;
}

// ---------------------------------------------------------------------------
// STATUS FRAMES
//
// The panel must never be a black rectangle with no explanation. Every
// transition — switching to the capture path, waiting for an HDMI source —
// draws one of these through the SAME KMS presenter the library uses, so what
// the user sees is always "something is happening", never "did it die?".
// Drawn at runtime with Cairo, in the product's own type and colour, so there
// are no splash assets to age or to port.
// ---------------------------------------------------------------------------
static void status_text(cairo_t *cr, double x, double y, const char *s, int px,
                        bool bold, double r, double g, double b) {
    PangoLayout *l = pango_cairo_create_layout(cr);
    PangoFontDescription *fd = pango_font_description_new();
    pango_font_description_set_family(fd, "Inter");
    pango_font_description_set_absolute_size(fd, px * PANGO_SCALE);
    pango_font_description_set_weight(fd, bold ? PANGO_WEIGHT_BOLD
                                               : PANGO_WEIGHT_NORMAL);
    pango_layout_set_font_description(l, fd);
    pango_layout_set_text(l, s, -1);
    cairo_set_source_rgb(cr, r, g, b);
    cairo_move_to(cr, x, y);
    pango_cairo_show_layout(cr, l);
    pango_font_description_free(fd);
    g_object_unref(l);
}

// Returns TRUE when the frame actually reached the panel (the flip was
    // accepted). A false means the CRTC had nothing to flip onto — the caller
    // must re-drive it (SetCrtc), which costs a mode set and a relock.
    static bool status_frame(uq::KmsPresent &kms, const char *title,
                             const char *detail, const char *artPath) {
    if (!kms.ready()) return false;
    const int pw = kms.width(), ph = kms.height();
    if (pw <= 0 || ph <= 0) return false;
    const double k = ph / 2160.0;
    cairo_surface_t *surf =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pw, ph);
    if (cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surf);
        return false;
    }
    cairo_t *cr = cairo_create(surf);
    cairo_set_source_rgb(cr, 0.043, 0.043, 0.051);
    cairo_paint(cr);

    // BRAND, dead centre and at full strength: it is the hero of this screen,
    // not a watermark. Negative space exists to hold it.
    static cairo_surface_t *brand = nullptr;
    static bool brandTried = false;
    if (!brandTried) {
        brandTried = true;
        const char *p = getenv("SH_BRAND");
        if (!p) p = "/home/pi/shell/www/assets/wordmark-brand.png";
        brand = cairo_image_surface_create_from_png(p);
        if (!brand || cairo_surface_status(brand) != CAIRO_STATUS_SUCCESS) {
            if (brand) cairo_surface_destroy(brand);
            brand = nullptr;
            fprintf(stderr, "shell: brand art not found at %s\n", p);
        }
    }
    // THE POSTER, WHEN WE KNOW WHAT IS COMING. A transition for a chosen film
    // shows that film's cover, the way every TV interface does: it answers
    // "did it open the right one" before a single frame decodes. Cached by the
    // Artwork table, so repaints cost nothing.
    cairo_surface_t *poster = nullptr;
    if (artPath && *artPath) {
        static Artwork *art = nullptr;
        if (!art) {
            art = new Artwork();
            art->open();
        }
        const int phh = (int)(ph * 0.52), pww = phh * 2 / 3;
        poster = art->get(artPath, pww, phh);
    }

    if (poster) {
        const int phh = (int)(ph * 0.52), pww = phh * 2 / 3;
        // Optically centred as a group: poster + wordmark + state.
        const int pxx = (int)(pw * 0.19), pyy = (ph - phh) / 2;
        cairo_set_source_surface(cr, poster, pxx, pyy);
        cairo_paint(cr);
        // Wordmark + state to the poster's right, top-aligned with it.
        const int tx = pxx + pww + (int)(pw * 0.055);
        if (brand) {
            const int bw0 = cairo_image_surface_get_width(brand);
            const int bh0 = cairo_image_surface_get_height(brand);
            if (bw0 > 0 && bh0 > 0) {
                // 0.115 of the panel height (248 px at 4K): the wordmark is the
                // identity of the whole screen, not a caption beside the poster.
                const double scale = (ph * 0.115) / bh0;
                cairo_save(cr);
                cairo_translate(cr, tx, pyy);
                cairo_scale(cr, scale, scale);
                cairo_set_source_surface(cr, brand, 0, 0);
                cairo_paint(cr);
                cairo_restore(cr);
            }
        }
        cairo_set_source_rgb(cr, 0.91, 0.33, 0.12);
        cairo_rectangle(cr, tx, pyy + ph * 0.23, 10 * k, 120 * k);
        cairo_fill(cr);
        status_text(cr, tx + 44 * k, pyy + ph * 0.23 - 6 * k, title,
                    (int)(72 * k), true, 0.96, 0.96, 0.98);
        if (detail && *detail)
            status_text(cr, tx + 48 * k, pyy + ph * 0.23 + 96 * k, detail,
                        (int)(44 * k), false, 0.66, 0.66, 0.72);
        cairo_destroy(cr);
    } else {
    if (brand) {
        const int bw0 = cairo_image_surface_get_width(brand);
        const int bh0 = cairo_image_surface_get_height(brand);
        if (bw0 > 0 && bh0 > 0) {
            const double targetW = pw * 0.52;
            const double scale = targetW / bw0;
            const double tw = targetW, th = bh0 * scale;
            cairo_save(cr);
            cairo_translate(cr, (pw - tw) / 2.0, (ph - th) / 2.0 - ph * 0.04);
            cairo_scale(cr, scale, scale);
            cairo_set_source_surface(cr, brand, 0, 0);
            cairo_paint(cr);            // full opacity
            cairo_restore(cr);
        }
    }

    // STATUS RIBBON along the bottom: accent bar, the state, then the detail.
    const double x = pw * 0.10;
    const double y = ph * 0.82;
    cairo_set_source_rgb(cr, 0.91, 0.33, 0.12);       // the product accent
    cairo_rectangle(cr, x, y - 44 * k, 10 * k, 100 * k);
    cairo_fill(cr);
    status_text(cr, x + 40 * k, y - 24 * k, title, (int)(56 * k), true, 0.96,
                0.96, 0.98);
    if (detail && *detail)
        status_text(cr, x + 40 * k, y + 44 * k, detail, (int)(30 * k), false,
                    0.66, 0.66, 0.72);
    cairo_destroy(cr);
    }
    cairo_surface_flush(surf);

    // Same pipeline as the library screen: Cairo frame -> texture -> presenter.
    static GLuint prog = 0, tex = 0, vao = 0;
    if (!prog) {
        static const char *vs =
            "#version 300 es\n"
            "out vec2 v;\n"
            "void main(){ vec2 p = vec2(float((gl_VertexID << 1) & 2),"
            " float(gl_VertexID & 2));\n"
            "  v = p; gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); }\n";
        static const char *fs =
            "#version 300 es\n"
            "precision mediump float;\n"
            "uniform sampler2D uT; in vec2 v; out vec4 f;\n"
            "void main(){ f = vec4(texture(uT, v).rgb, 1.0); }\n";
        auto mk = [](GLenum t, const char *s) {
            GLuint id = glCreateShader(t);
            glShaderSource(id, 1, &s, nullptr);
            glCompileShader(id);
            return id;
        };
        prog = glCreateProgram();
        glAttachShader(prog, mk(GL_VERTEX_SHADER, vs));
        glAttachShader(prog, mk(GL_FRAGMENT_SHADER, fs));
        glLinkProgram(prog);
        glGenTextures(1, &tex);
        glGenVertexArrays(1, &vao);
    }
    const unsigned char *src = cairo_image_surface_get_data(surf);
    const int stride = cairo_image_surface_get_stride(surf);
    std::vector<unsigned char> rgba((size_t)pw * ph * 4);
    unsigned char *o = rgba.data();
    for (int yy = 0; yy < ph; yy++) {
        const unsigned char *s = src + (size_t)yy * stride;
        for (int xx = 0; xx < pw; xx++, o += 4) {
            o[0] = s[xx * 4 + 2];
            o[1] = s[xx * 4 + 1];
            o[2] = s[xx * 4 + 0];
            o[3] = 255;
        }
    }
    glBindVertexArray(vao);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, pw, ph, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, rgba.data());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    if (!kms.beginFrame()) {
        fprintf(stderr, "shell: status presenter wait failed\n");
        cairo_surface_destroy(surf);
        return false;
    }
    glViewport(0, 0, pw, ph);
    glDisable(GL_BLEND);
    glUseProgram(prog);
    glActiveTexture(GL_TEXTURE0);
    glUniform1i(glGetUniformLocation(prog, "uT"), 0);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    // SH_STATUS_DUMP: prove what was drawn, out of the very buffer that is
    // about to be flipped (same readback rule as the library screen).
    if (getenv("SH_STATUS_DUMP")) {
        // PNG as well: the PPM is the raw proof, the PNG is what a person can
        // actually open.
        cairo_surface_write_to_png(surf, "/tmp/status.png");
        std::vector<unsigned char> px((size_t)pw * ph * 4);
        glReadPixels(0, 0, pw, ph, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
        FILE *fp = fopen("/tmp/status.ppm", "wb");
        if (fp) {
            fprintf(fp, "P6\n%d %d\n255\n", pw, ph);
            for (int yy = 0; yy < ph; yy++) {
                const unsigned char *r = &px[(size_t)yy * pw * 4];
                for (int xx = 0; xx < pw; xx++) {
                    fputc(r[xx * 4], fp);
                    fputc(r[xx * 4 + 1], fp);
                    fputc(r[xx * 4 + 2], fp);
                }
            }
            fclose(fp);
            fprintf(stderr, "shell: status dumped to /tmp/status.ppm\n");
        }
    }
    glFinish();                      // never flip ahead of the GPU
    const bool shown = kms.endFrame();
    cairo_surface_destroy(surf);
    fprintf(stderr, "shell: status '%s'%s\n", title,
            shown ? "" : " (flip refused — CRTC needs re-driving)");
    return shown;
}

// ---------------------------------------------------------------------------
// DISPLAY HOST
//
// The panel's three long-lived resources — the DRM fd, the SDL window and the
// GL context — and the KMS presenter that draws into them have ONE lifetime.
// Bringing them up is idempotent, so a phase that comes back from VP inherits
// the presenter the previous phase left on the panel rather than building a
// second one, and the presenter can never point at a context or an fd that has
// been destroyed underneath it.
// ---------------------------------------------------------------------------
static bool display_begin(ShellCtx &ctx) {
    // The fd is opened ONCE. It used to be opened (and closed by a per-phase
    // guard) while kmsCfg remembered the FIRST one: every later kms.init() ran
    // against a closed descriptor, drmModeGetResources() failed, findOutput()
    // returned false silently, and the shell fell back to the SDL swapchain —
    // the library upside down and back-to-front at 720p.
    if (ctx.cardFd < 0) {
        ctx.cardFd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
        if (ctx.cardFd < 0)
            fprintf(stderr, "shell: open card0: %s\n", strerror(errno));
        else
            // SDL must come up without insisting on master: the presenter owns
            // the CRTC in this product, the window is only a GL host.
            setenv("SDL_KMSDRM_REQUIRE_DRM_MASTER", "0", 1);
    }
    if (ctx.cardFd >= 0) {
        const int rc = drmSetMaster(ctx.cardFd);
        // Already master is success, not an error: a phase that stayed in the
        // shell never gave the display away.
        if (rc != 0) {
            fprintf(stderr, "shell: drmSetMaster: %s\n", strerror(errno));
            return false;
        } else if (!ctx.sdlUp)
            fprintf(stderr, "shell: DRM master held on card0\n");
    }
    if (ctx.sdlUp) return ctx.win && ctx.gl;
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        fprintf(stderr, "shell: SDL_Init: %s\n", SDL_GetError());
        return false;
    }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 2);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    // SDL is an event loop and a GL-context host, nothing more. The presenter
    // owns the display, and SDL is not DRM master, so it cannot touch the CRTC:
    // a small window keeps its GBM buffers cheap.
    ctx.win = SDL_CreateWindow("Unplugged", SDL_WINDOWPOS_CENTERED,
                               SDL_WINDOWPOS_CENTERED, 1280, 720,
                               SDL_WINDOW_OPENGL);
    if (!ctx.win) {
        fprintf(stderr, "shell: window: %s\n", SDL_GetError());
        SDL_Quit();
        return false;
    }
    ctx.gl = SDL_GL_CreateContext(ctx.win);
    if (!ctx.gl) {
        fprintf(stderr, "shell: gl: %s\n", SDL_GetError());
        SDL_DestroyWindow(ctx.win);
        ctx.win = nullptr;
        SDL_Quit();
        return false;
    }
    SDL_GL_MakeCurrent(ctx.win, ctx.gl);
    SDL_GL_SetSwapInterval(1);
    glDisable(GL_DITHER);
    // NO POINTER. This box is driven by the infrared remote, the phone page and
    // a keyboard; a mouse has nothing to click. Left alone, SDL's KMSDRM backend
    // keeps a hardware cursor plane latched above everything else (Esmart0,
    // AR24 64x64, zpos 23), so a stray pointer parks an arrow over the film and
    // over the library. Hiding it here is the only place that covers every
    // screen, because the window now outlives each phase.
    SDL_ShowCursor(SDL_DISABLE);
    ctx.sdlUp = true;
    fprintf(stderr, "shell: display host up (fd %d)\n", ctx.cardFd);
    return true;
}

// Give the panel away for good — the mpv child takes DRM master and brings its
// own KMS owner — or end the process. The presenter, the context, the window
// and master all go together: SDL's KMSDRM backend keeps a CRTC of its own
// while its device is open, so dropping master alone is not enough.
// HAND THE DISPLAY TO THE PLAYER CHILD. It takes DRM master, so ours has to
// go — but nothing else does. Measured: destroying SDL's window here makes its
// KMSDRM backend restore the mode it recorded at init, the console's
// 3440x1440p50, which is the one-second mode flash the panel showed between
// the click and the film. Keeping SDL, the GL context and the presenter keeps
// the panel at 3840x2160 AND keeps our status frame latched, so "Starting"
// stays up until the player's first flip replaces it.
static void display_handover(ShellCtx &ctx) {
    if (ctx.cardFd >= 0) drmDropMaster(ctx.cardFd);
}

static bool confirmed_on_glass(uq::KmsPresent &kms, int fd) {
    if (!kms.ready() || fd < 0 || !kms.crtcId()) return false;
    drmModeCrtc *crtc = drmModeGetCrtc(fd, kms.crtcId());
    if (!crtc) return false;
    const bool active = crtc->mode_valid && kms.ownsFramebuffer(crtc->buffer_id);
    drmModeFreeCrtc(crtc);
    return active;
}

static double display_mode_rate(const drmModeModeInfo &mode) {
    if (!mode.htotal || !mode.vtotal ||
        (mode.flags & (DRM_MODE_FLAG_INTERLACE | DRM_MODE_FLAG_DBLSCAN)) ||
        mode.vscan > 1) return 0.0;
    return (double)mode.clock * 1000.0 / ((double)mode.htotal * mode.vtotal);
}

// The rate the presenter is actually driving, published to the page as the
// `hz` fact so a frame's allowance (1000/hz) is never assumed. Updated by
// match_output_rate; 0 = no presenter yet.
static std::atomic<double> g_outputHz{0.0};

static double match_output_rate(ShellCtx &ctx, double sourceHz) {
    if (!ctx.kms.ready() || ctx.cardFd < 0) {
        fprintf(stderr, "shell: cannot match rate without a display presenter\n");
        return 0.0;
    }
    drmModeCrtc *crtc = drmModeGetCrtc(ctx.cardFd, ctx.kms.crtcId());
    if (!crtc || !crtc->mode_valid) {
        if (crtc) drmModeFreeCrtc(crtc);
        fprintf(stderr, "shell: cannot read active display timing\n");
        return 0.0;
    }
    const double current = display_mode_rate(crtc->mode);
    drmModeFreeCrtc(crtc);
    if (current <= 0.0) {
        fprintf(stderr, "shell: active display timing is unsupported for matching\n");
        return 0.0;
    }
    ctx.outputHz = current;
    g_outputHz.store(current);
    ctx.kmsCfg.targetHz = current;
    if (getenv("SH_NO_RATE_MATCH")) return current;

    drmModeRes *resources = drmModeGetResources(ctx.cardFd);
    if (!resources) {
        fprintf(stderr, "shell: cannot enumerate display modes: %s\n", strerror(errno));
        return current;
    }
    std::vector<uq::DisplayRate> modes;
    for (int i = 0; i < resources->count_connectors; ++i) {
        drmModeConnector *connector = drmModeGetConnector(ctx.cardFd, resources->connectors[i]);
        if (!connector) continue;
        if (connector->connection == DRM_MODE_CONNECTED && connector->count_modes > 0) {
            for (int j = 0; j < connector->count_modes; ++j) {
                const drmModeModeInfo &mode = connector->modes[j];
                const double hz = display_mode_rate(mode);
                modes.push_back({mode.hdisplay, mode.vdisplay, hz, hz > 0.0});
            }
            drmModeFreeConnector(connector);
            break;
        }
        drmModeFreeConnector(connector);
    }
    drmModeFreeResources(resources);
    double match = uq::matching_display_rate(modes, ctx.kms.width(),
                                             ctx.kms.height(), sourceHz);
    // A/B override: force the presented rate regardless of the source rate.
    // The presenter synthesises a timing at any target rate (findOutput), so
    // SH_TARGET_HZ=24 runs 23.976 content at a true 24.000 Hz output.
    {
        const char *forced = getenv("SH_TARGET_HZ");
        if (forced && *forced) {
            const double hz = atof(forced);
            if (hz > 1.0)
                match = hz;
        }
    }
    // Product setting (Device > Advanced): present fractional source rates at
    // the integer rate (23.976 -> 24.000, 29.97 -> 30, 59.94 -> 60). Some AVRs
    // drop HD audio at fractional refresh rates on this platform. The
    // presenter synthesises the timing, so no EDID mode is required.
    // SH_TARGET_HZ stays the internal test override and wins over this row.
    if (!getenv("SH_TARGET_HZ") &&
        ctx.router.get("out.integerRefresh") > 0.5) {
        const double integer = std::floor(sourceHz + 0.5);
        const double delta = std::fabs(sourceHz - integer);
        if (delta > 0.0005 && delta < 0.15) {
            match = integer;
            fprintf(stderr, "shell: integer refresh %.3f -> %.3f Hz\n",
                    sourceHz, match);
        }
    }
    if (match <= 0.0) {
        fprintf(stderr, "shell: no advertised output match for %.3f fps; keeping %.3f Hz\n",
                sourceHz, current);
        return current;
    }
    if (std::fabs(match - current) >= 0.001) {
        if (!ctx.kms.setRate(match)) {
            fprintf(stderr, "shell: display rate %.3f Hz refused: %s\n",
                    match, strerror(errno));
            if (!ctx.kms.setRate(current))
                fprintf(stderr, "shell: cannot restore display rate %.3f Hz: %s\n",
                        current, strerror(errno));
            return current;
        }
    }
    ctx.outputHz = match;
    g_outputHz.store(match);
    ctx.kmsCfg.targetHz = match;
    fprintf(stderr, "shell: source %.3f fps matched to advertised %.3f Hz\n",
            sourceHz, match);
    return match;
}

static bool handoff_owner_is_child(long owner, pid_t child) {
    if (owner <= 0) return false;
    for (int depth = 0; depth < 8 && owner > 1; ++depth) {
        if (owner == (long)child) return true;
        char path[64], line[256];
        snprintf(path, sizeof path, "/proc/%ld/status", owner);
        FILE *f = fopen(path, "r");
        if (!f) return false;
        long parent = 0;
        while (fgets(line, sizeof line, f))
            if (sscanf(line, "PPid: %ld", &parent) == 1) break;
        fclose(f);
        owner = parent;
    }
    return false;
}

// END THE PROCESS (or a phase that will never come back): everything goes.
static void display_end(ShellCtx &ctx) {
    ctx.kms.shutdown();
    if (ctx.gl) { SDL_GL_DeleteContext(ctx.gl); ctx.gl = nullptr; }
    if (ctx.win) { SDL_DestroyWindow(ctx.win); ctx.win = nullptr; }
    if (ctx.sdlUp) { SDL_Quit(); ctx.sdlUp = false; }
    if (ctx.cardFd >= 0) drmDropMaster(ctx.cardFd);
}

static InfoCard makeVpInfoCard(const EngineStatus &status,
                               const struct zion_status &renderStatus,
                               const Router &router, const char *signal,
                               int panelW, int panelH) {
    auto fmt = [](const char *pattern, double value) {
        char text[96];
        snprintf(text, sizeof text, pattern, value);
        return std::string(text);
    };
    const InputDesc &input = status.input;
    const std::string signalName = signal && *signal ? signal : "Unknown signal";
    const std::string source =
        status.fps > 0.0 ? signalName
        : input.valid() ? "No active frames · last " + signalName
                        : "No HDMI signal";
    const std::string inputDesc =
        !input.valid() ? "Waiting for HDMI signal"
        : status.fps > 0.0 ? input.describe()
                           : "Last known · " + input.describe();
    const std::string panelSize =
        std::to_string(panelW) + " x " + std::to_string(panelH);
    const char *gradeMode = router.toneMode() >= 2 ? "AUTO"
                           : router.toneMode() == 1 ? "Manual" : "Off";
    const char *gamut = renderStatus.outputGamut == 1 ? "BT.2020"
                        : renderStatus.outputGamut == 2 ? "DCI-P3"
                                                       : "BT.709";
    const std::string rate = status.fps > 0.0
                                 ? fmt("%.2f fps", status.fps)
                                 : "—";
    const std::string gpu = status.gpuMs > 0.0
                                ? fmt("%.2f ms", status.gpuMs)
                                : "—";
    const std::string outputDepth = renderStatus.dither10 ? "10-bit RGB"
                                                          : "8-bit RGB";
    const bool hdrPass = router.get("hdr.hdrPass") > 0.5;
    const bool toneMap = router.get("hdr.toneMap") > 0.5;
    const std::string tone =
        !input.valid() ? "Unknown input"
        : !input.hdr() ? "SDR · not needed"
        : hdrPass ? "HDR passthrough"
        : toneMap ? "SDR · tone mapped" : "SDR · tone map off";
    const std::string nls = renderStatus.nlsOn ? "On" : "Off";
    const std::string deband = router.get("postfx.deband") > 0.5 ? "On" : "Off";
    const std::string microContrast =
        router.get("postfx.mc") > 0.5 ? "On" : "Off";

    InfoCard card;
    card.heading = "HDMI input information";
    card.title = "HDMI input";
    card.position = status.fps > 0.0 ? "live"
                    : input.valid() ? "No active frames"
                                    : "Waiting for signal";
    card.badge = status.fps > 0.0 ? signalName : "No active frames";
    card.quick = {
        {"SOURCE", source, input.valid() ? inputDesc : "No captured frame", ""},
        {"SIGNAL", uq::matrix_name(input.matrix),
         uq::transfer_name(input.transfer),
         std::string(uq::range_name(input.range)) + " range"},
        {"RENDER", gradeMode, "Tone map " + tone, "NLS " + nls},
        {"OUTPUT", panelSize, gamut, outputDepth},
        {"PERFORMANCE", status.fps > 0.0 ? rate : "No frames",
         "GPU " + gpu, std::to_string(status.frames) + " frames"},
    };

    InfoGroup sourceGroup{"SOURCE", {}};
    sourceGroup.rows.push_back({"SIGNAL", source});
    sourceGroup.rows.push_back({"INPUT", inputDesc});
    sourceGroup.rows.push_back({"PIXEL FORMAT", uq::pixel_format_name(input.format)});
    sourceGroup.rows.push_back({"MATRIX", uq::matrix_name(input.matrix)});
    sourceGroup.rows.push_back({"TRANSFER", uq::transfer_name(input.transfer)});
    sourceGroup.rows.push_back({"RANGE", uq::range_name(input.range)});

    InfoGroup measured{"MEASURED", {}};
    measured.rows.push_back({"DELIVERED RATE", rate});
    measured.rows.push_back({"GPU", gpu});
    measured.rows.push_back({"FRAMES", std::to_string(status.frames)});
    measured.rows.push_back({"SCENE PEAK",
                             renderStatus.scenePeakNits >= 1.0f
                                 ? fmt("%.0f nits", renderStatus.scenePeakNits)
                                 : "—"});
    measured.rows.push_back({"SCENE AVERAGE",
                             renderStatus.sceneMeanNits >= 1.0f
                                 ? fmt("%.0f nits", renderStatus.sceneMeanNits)
                                 : "—"});

    InfoGroup applied{"APPLIED", {}};
    applied.rows.push_back({"TONE MAP", tone});
    applied.rows.push_back({"GRADE", renderStatus.gradeOn ? "Active" : "Off"});
    applied.rows.push_back({"GRADE MODE", gradeMode});
    applied.rows.push_back({"MICRO CONTRAST", microContrast});
    applied.rows.push_back({"DEBAND", deband});
    applied.rows.push_back({"NLS", nls});
    applied.rows.push_back({"OUTPUT", panelSize + " · " + outputDepth});
    applied.rows.push_back({"OUTPUT GAMUT", gamut});

    card.left = {sourceGroup};
    card.middle = {measured};
    card.right = {applied};
    if (renderStatus.nlsOn) {
        InfoGroup nlsGroup{"NON-LINEAR STRETCH", {}};
        const int fill = (int)(router.get("geo.nlsFillMode") + 0.5);
        const char *fillMode = fill == 1 ? "Stretch"
                               : fill == 2 ? "Crop"
                               : fill == 3 ? "Off" : "Auto";
        nlsGroup.rows.push_back(
            {"WARP H / V", fmt("%+.1f %%", (status.nlsRatio[0] - 1.0f) * 100.0f) +
                               " / " +
                               fmt("%+.1f %%", (status.nlsRatio[1] - 1.0f) * 100.0f)});
        nlsGroup.rows.push_back({"BARS REMOVED",
                                 fmt("%.0f %%", router.get("geo.nlsBars"))});
        nlsGroup.rows.push_back({"FILL MODE", fillMode});
        card.nls = {nlsGroup};
    }
    return card;
}

static unsigned uploadVpInfoCard(struct zion_render *renderer,
                                 const InfoCard &card, int level,
                                 int panelW, int panelH) {
    cairo_surface_t *surface =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, panelW, panelH);
    if (!surface || cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS) {
        fprintf(stderr, "shell: cannot create HDMI INFO card surface %dx%d\n",
                panelW, panelH);
        if (surface) cairo_surface_destroy(surface);
        return 0;
    }
    cairo_t *cr = cairo_create(surface);
    if (cairo_status(cr) != CAIRO_STATUS_SUCCESS) {
        fprintf(stderr, "shell: cannot create HDMI INFO card painter\n");
        cairo_destroy(cr);
        cairo_surface_destroy(surface);
        return 0;
    }
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    info_card_paint(cr, panelW, panelH, card, level);
    cairo_destroy(cr);
    cairo_surface_flush(surface);
    const unsigned texture = zion_render_overlay_upload_static(
        renderer, cairo_image_surface_get_data(surface), panelW, panelH,
        cairo_image_surface_get_stride(surface), 0);
    cairo_surface_destroy(surface);
    if (!texture)
        fprintf(stderr, "shell: HDMI INFO texture upload failed\n");
    return texture;
}

static int shellPhase(ShellCtx &ctx, int *outW, int *outH) {
    const char *playerFile = ctx.playerFile;
    Router &router = ctx.router;
    cfg::Presets &presets = ctx.presets;
    // DISPLAY OWNERSHIP. The shell is the single DRM master while a screen of
    // its own is up, and it presents through uq::KmsPresent — the same presenter
    // vo=zion and the DV FEL player use. SDL still supplies the GL context and
    // the keyboard, but its KMSDRM swapchain is never used: it adds a plane and
    // the CRTC scans it, yet the buffer stays black (measured 2026-11-21), while
    // the drawable holds a correct frame.
    //
    // These resources are NOT this phase's: display_begin() returns the ones
    // the process already has. Re-creating them per phase is what left the
    // presenter holding a destroyed GL context and a closed fd after a
    // Home<->Input round trip.
    if (!display_begin(ctx)) {
        // Leave master behind us: main runs the mpv child next, and the child
        // cannot SetCrtc while this process still holds it.
        if (ctx.cardFd >= 0) drmDropMaster(ctx.cardFd);
        return 1;
    }
    const int cardFd = ctx.cardFd;
    SDL_Window *const win = ctx.win;

    int W = 0, H = 0;

    // ONE presentation configuration for the whole product: the player's proven
    // 3840x2160 10-bit AFBC, two scanout buffers. Home and VP draw into this
    // presenter and flip it; the player child is handed the same numbers through
    // ZION_PRESENT_W/H. Because no screen changes the display, no screen can
    // inherit a broken sink state from another — a per-screen mode/colour-depth
    // switch was leaving the sink decoding an SDR library as black.
    uq::KmsPresent &kms = ctx.kms;   // process-wide; see ShellCtx
    // Kept, not local: the panel has to be TAKEN BACK with the same
    // configuration after the capture pipeline drops its own presenter (leaving
    // to Home, or a stall restart). Without it the plane is bare until the next
    // screen paints.
    uq::KmsPresentCfg &kmsCfg = ctx.kmsCfg;
    if (!ctx.kmsCfgSet) {
        ctx.kmsCfgSet = true;
        kmsCfg.cardFd = cardFd;
        kmsCfg.depth = getenv("SH_OUT_8BIT") ? 8 : kOutDepth;
        // THE CHOSEN MODE WINS OVER THE DEFAULT SIZE. An env override still
        // wins over both, for A/B runs.
        int cw = 0, ch = 0;
        double chz = 0.0;
        load_display_choice(&cw, &ch, &chz);
        kmsCfg.width = getenv("SH_OUT_W") ? atoi(getenv("SH_OUT_W"))
                                          : (cw > 0 ? cw : kOutW);
        kmsCfg.height = getenv("SH_OUT_H") ? atoi(getenv("SH_OUT_H"))
                                           : (ch > 0 ? ch : kOutH);
        kmsCfg.targetHz = chz;             // 0 = preferred timing
        kmsCfg.nbuf = 2;
        kmsCfg.colorspace = 7;   // opRGB: the SDR default; VP overrides for HDR
        kmsCfg.quant = -1;
        if (cw > 0)
            fprintf(stderr, "shell: display choice %dx%d @ %.3f Hz\n", cw, ch,
                    chz);
    }
    if (!kms.ready() && kms.init(kmsCfg)) {
        kms.setHdrMetadata(false);
        W = kms.width();
        H = kms.height();
        fprintf(stderr, "shell: output %dx%d %s\n", W, H, kms.formatName());
    } else if (kms.ready()) {
        W = kms.width();
        H = kms.height();
    } else {
        // Say WHY. libdrm returns NULL from drmModeGetResources on a bad fd and
        // findOutput() then just returns false, so a dead-descriptor init used
        // to produce no log line at all — the only visible sign was the library
        // appearing upside down from the SDL swapchain.
        fprintf(stderr,
                "shell: presenter FAILED (fd %d: %s), falling back to SDL\n",
                kmsCfg.cardFd, kmsCfg.cardFd < 0 ? "not open" : strerror(errno));
        SDL_GL_GetDrawableSize(win, &W, &H);
        fprintf(stderr, "shell: presenter FAILED, falling back to %dx%d\n", W, H);
    }
    fprintf(stderr, "shell: %dx%d renderer=%s\n", W, H,
            (const char *)glGetString(GL_RENDERER));

    // HOME first: the product boots to the library. Selecting a title returns
    // 1 (play); Video Processor returns 2 and falls through to the capture
    // pipeline below.
    if (ctx.screenHome) {
        // COMING BACK FROM THE PLAYER: the child has exited (that is the
        // edge — nothing timed), so say so on the panel now, before the
        // catalog, artwork and the 4K Cairo surface are built. The library's
        // first presented frame replaces this one, which is the event that
        // ends the transition.
        if (ctx.fromPlayer) {
            ctx.fromPlayer = false;
            // The child took the CRTC and left it with no framebuffer, so the
            // panel has to be re-established — but not by rebuilding the
            // presenter (that frees the buffers and blanks the glass). Draw
            // the return screen into our buffer first, then re-drive the CRTC
            // with it at the Home rate: the picture is attached in the same
            // call that re-enables the plane.
            if (kms.ready()) {
                // FLIP FIRST. If the CRTC is still running, the return screen
                // simply replaces whatever was there — no mode set, so the
                // panel never relocks and the screen is visible the whole way
                // to the library's first frame. Only a CRTC the player left
                // switched off needs re-driving, and that costs a relock.
                if (!status_frame(kms, "Returning to the library", "One moment.") &&
                    !kms.setRate(ctx.outputHz > 0.0 ? ctx.outputHz : 60.0))
                    fprintf(stderr, "shell: return display rate refused: %s\n",
                            strerror(errno));
            }
        }
        const int lr = library_screen(ctx, win, W, H, kms);
        if (lr == 0) {
            display_end(ctx);
            return 0;
        }
        if (lr == 1) {
            ctx.playerFile = ctx.playPath.c_str();
            // A Plex row is a URL, not a file. Resolve it ONCE, here, so the
            // probes below and the child's own command line all see the stream
            // that will actually be opened; the database key stays the row.
            plex_resolve(ctx.playPath, &ctx.playerUrl, &ctx.playerHdr);
            // The probe is the shell's own work between the click and the
            // handover. Run it while the "Starting" frame is still on the
            // panel and hand the rate to the child, which would otherwise
            // probe after the display was already gone.
            ctx.playerHz = probe_source_fps(
                ctx.playerUrl.empty() ? ctx.playerFile : ctx.playerUrl.c_str(),
                ctx.playerHdr.empty() ? nullptr : ctx.playerHdr.c_str());
            match_output_rate(ctx, ctx.playerHz);
            display_handover(ctx);   // the "Starting" frame stays latched
            return 1;
        }
        ctx.screenHome = false;   // 2 = Video Processor
    }

    // Shared settings (defaults match the Windows reference; the UI will bind
    // these to the 153-row model in UI-SPEC.md).
    struct zion_tone tone = {120.0f, 1.0f, 576.0f, 1.0f, 203.0f};
    struct zion_grade grade = {1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.25f, 0.85f, 0.7649f, 0.0f, 0.0f};
    struct zion_nls nls = {1, 1, 0.5f, 1.0f, 0.45f, 1.2f, 1.4f, 1.0f, 0.0f, 0.0f};
    // NLS fills the panel with the active picture. In the PLAYER that rect comes
    // from the bar detector; VP has no detector wired yet, so its active rect is
    // the whole frame and filling would DISTORT a 16:9 feed on a wider panel.
    // Off by default in this mode until the bars are wired; SH_NLS=1 forces it.
    nls.enabled = getenv("SH_NLS") ? atoi(getenv("SH_NLS")) : 0;

    // Shipped player-chain parameters: the Windows oracle at user defaults â€”
    // trim 0 (exposure 1.0), gamut cap 1.0, hi-desat 0, and on the DV path the
    // model grade with the shadow slope standing down in favour of the toe.
    // Environment overrides exist only so an A/B run needs no rebuild.
    tone.sdrNits = 120.0f;
    tone.exposure = getenv("SH_EXPOSURE") ? atof(getenv("SH_EXPOSURE")) : 1.0f;
    tone.ceilNits = 576.0f;
    tone.gamutCap = getenv("SH_GAMUTCAP") ? atof(getenv("SH_GAMUTCAP")) : 1.0f;
    tone.refWhite = 203.0f;
    grade.on = getenv("SH_GRADE_OFF") ? 0.0f : 1.0f;
    grade.S = 1.0f;        // slope stands down on the DV/Reference path
    grade.g = 1.4809f;     // gamma model
    grade.R = 0.2535f;     // highlight-rolloff model
    grade.toe = 0.0894f;   // shadow model
    grade.knee = 0.25f;
    grade.guard = 0.85f;
    grade.hiKnee = 0.7649f;
    grade.hiDesat = 0.0f;
    grade.blackFloor = 0.0f;
    double sh_seconds = 0.0;
    {
        const char *secs = getenv("SH_SECONDS");
        sh_seconds = secs ? atof(secs) : 0.0;
    }

    VpEngine vp;
    vp.setPanelSize(W, H);
    vp.setCardFd(cardFd);   // the library presents the panel in VP (see below)
    vp.setTone(tone);
    vp.setGrade(grade);
    vp.setNls(nls);

    // One router, one HTTP endpoint, created once in main(): the TV panel, the web
    // page and the player child all read/write the same values. Nothing is
    // re-seeded here — a phase rebuild must not undo what the user tuned.
    vp.setRouter(&router);
    struct VpPolicyScope {
        Router &router;
        ~VpPolicyScope() {
            for (const char *key : {"postfx.deband", "postfx.mc",
                                    "postfx.debandIter", "geo.nls"})
                router.set_policy_lock(key, false, nullptr);
        }
    } vpPolicyScope{router};
    VpProfile activeProfile = VpProfile::Acquiring;
    const auto applyProfile = [&](VpProfile profile) {
        activeProfile = profile;
        const bool safe = profile == VpProfile::Acquiring ||
                          profile == VpProfile::StrictLean;
        const bool lean = safe || profile == VpProfile::Lean;
        const bool balanced = profile == VpProfile::Balanced;
        const std::string reason = std::string("VP ") + vp_profile_name(profile);
        const auto limit = [&](const char *key, bool on, double value) {
            if (on) {
                if (router.set_policy_override(key, value, reason.c_str()) != ROUTER_OK)
                    fprintf(stderr, "shell: cannot enforce VP policy for %s\n", key);
            } else router.set_policy_lock(key, false, nullptr);
        };
        limit("postfx.deband", lean, 0);
        limit("postfx.mc", lean || balanced, 0);
        limit("postfx.debandIter", balanced, 1);
        limit("geo.nls", safe, 0);
        fprintf(stderr, "shell: VP profile: %s\n", vp_profile_name(profile));
    };
    applyProfile(VpProfile::Acquiring);

    // The player is NOT an engine in this process any more: it is mpv --vo=zion
    // in a child, started by main() once this phase has released the display.
    Engine *cur = &vp;
    bool run = true;
    bool toPlayer = false;     // the reason we left the loop
    // The status screen's state lives HERE, not in the loop-block: the stall
    // self-heal resets it (a restarted pipeline has no presenter again), so it
    // has to be visible to both places.
    bool shellHeld = true;     // the shell still owns the panel
    double splAt = -1e9;       // last status repaint
    double startedAt = -1.0;   // when this VP phase started
    const double t_start = now_ms();

    // The capture path presents the panel ITSELF: libzion_render's KMS presenter
    // (the one vo=zion uses) is initialized inside vp.start(). So once the
    // engine is up, the shell's own presenter for Home must stand down — two
    // presenters on one CRTC is exactly the flicker between a stale library
    // frame and black. If the engine fails, `kms` stays up for the no-signal
    // screen below.
    //
    // Before that handover the shell still owns the panel, so this is the moment
    // to say what is about to happen: the capture takes a second or two to come
    // up, and a silent black screen reads as a crash.
    status_frame(kms, "Switching to the HDMI input",
                 "The picture appears as soon as the source locks.");
    ctx.fromPlayer = false;
    if (!vp.start()) {
        // NO SIGNAL IS NOT A CRASH. The capture engine needs an HDMI source;
        // with none (or a transient buffer-import failure) the old code exited
        // the whole shell and took the control page with it — exactly what
        // broke an on-demand switch to VP. Stay up, tell the page "VP / no
        // signal", and let it switch back to Player.
        fprintf(stderr,
                "shell: VP start failed (no capture) — staying up, no signal\n");
        bool captureStarted = false;
        double nextRetry = 0;
        while (run) {
            presets.tick(now_ms());
            if (ctx.modeReq.load() != 0) {
                const int want = ctx.modeReq.exchange(0);
                if (want == 3) {
                    ctx.screenHome = true;
                    // Take the panel back BEFORE the engine drops its
                    // presenter — otherwise the plane has no buffer at all
                    // between here and the library's first paint.
                    if (!kms.ready() && cardFd >= 0) kms.init(kmsCfg);
                    if (kms.ready())
                        status_frame(kms, "Returning to the library",
                                     "One moment.");
                    run = false;
                    break;
                }
                if (want == 2 && playerFile) {
                    toPlayer = true;
                    run = false;
                    break;
                }
            }
            SDL_Event ev;
            while (SDL_PollEvent(&ev)) {
                if (ev.type == SDL_QUIT) run = false;
                if (ev.type == SDL_KEYDOWN &&
                    (ev.key.keysym.sym == SDLK_q ||
                     ev.key.keysym.sym == SDLK_ESCAPE))
                    run = false;
            }
            {
                HttpApi::Facts f;
                f.mode = "VP";
                f.signal = "—";
                f.fps = 0.0;
                f.drops = -1;
                f.outW = W;
                f.outH = H;
                fillHardware(f);
                ctx.http.setFacts(f);
            }
            // NO SIGNAL gets a real screen, not a black rectangle: the capture needs an
            // HDMI source, and "nothing happened" is exactly what the old blank
            // panel said. Repaint four times a second; the source can appear at
            // any moment and the next phase takes the panel back by itself.
            static double noSigAt = -1e9;
            if (now_ms() - noSigAt > 250.0) {
                noSigAt = now_ms();
                char detail[160];
                const char *in = vp.status().input.width > 0 ? "last input" : "";
                snprintf(detail, sizeof detail,
                         "Connect a source to the HDMI input%s%s. This screen "
                         "stays until one appears.", *in ? " — " : "",
                         in);
                status_frame(kms, "No HDMI signal", detail);
            }
            if (now_ms() >= nextRetry) {
                nextRetry = now_ms() + 2000.0;
                const int fd = open("/dev/video20", O_RDWR | O_CLOEXEC);
                if (fd < 0) {
                    fprintf(stderr, "shell: cannot check HDMI input: %s\n",
                            strerror(errno));
                } else {
                    v4l2_dv_timings timings{};
                    const int rc = ioctl(fd, VIDIOC_QUERY_DV_TIMINGS, &timings);
                    const int error = errno;
                    close(fd);
                    if (rc == 0) {
                        status_frame(kms, "Switching to the HDMI input",
                                     "The picture appears as soon as the source locks.");
                        if (vp.start()) {
                            captureStarted = true;
                            break;
                        }
                        fprintf(stderr, "shell: HDMI capture retry failed\n");
                    } else if (error != ENOLINK && error != ENOLCK &&
                               error != ENODATA && error != EINTR) {
                        fprintf(stderr, "shell: cannot query HDMI timing: %s\n",
                                strerror(error));
                    }
                }
            }
            usleep(250 * 1000);
        }
        // The child takes DRM master; everything else (presenter, buffers, GL
        // context, SDL's device) stays, so the status screen remains on the
        // panel until the child's first flip. A return to HOME keeps them too.
        if (!captureStarted) {
            const int rc = ctx.screenHome ? 2 : (toPlayer ? 1 : 0);
            if (rc == 1) display_handover(ctx);
            else if (rc == 0) display_end(ctx);
            return rc;
        }
    }
    fprintf(stderr, "shell: mode VP%s\n",
            playerFile ? " (player file armed)" : "");
    // The library's presenter takes the panel with its FIRST frame; until then the
    // shell's buffers are what the VOP is scanning. Destroying them here (as the
    // old order did) frees memory the CRTC is still reading — the splash turned
    // into a black rectangle. The shutdown is deferred to the first presented
    // frame, below.

    InfoPanel osd;
    osd.init(W, H);          // retained for transient action toasts only
    // INFO starts HIDDEN, exactly as in the player: press once for the quick
    // card, twice for the detailed one, three times to dismiss. out.showStats
    // is a MIRROR of that cycle, not a "start visible" flag — reading it here
    // left the card permanently on screen after a restart, which is not how
    // the player behaves.
    int infoLevel = 0;
    if (router.get("out.showStats") > 0.5)
        router.set_silent("out.showStats", 0);
    unsigned infoTexture = 0;
    double infoPaintedAt = -1e9;

    // The switch is now a HANDOVER, not a second render path: this phase ends,
// the display is released, and main() runs mpv --vo=zion (the same
// libzion_render, the same pipeline the standalone player uses) until it
// exits, then a fresh phase starts. That is the graph-rebuild model: one
// pipeline per path, never two in one process.
    bool sw1 = false;
    const char *swAt = getenv("SH_SWITCH_AT");

    // Stall self-heal. The rk_hdmirx receiver can lose its link while the
    // source is still sending (most often after the capture is stopped and
    // started a few times — every rebuild does that), and then no frames ever
    // arrive while the source looks perfectly healthy. Driving the hot-plug
    // line low, then high, makes the source re-handshake. Only the capture
    // path has a receiver to nudge, and only after a real stall.
    double lastFrameAt = now_ms();
    long long lastFrames = -1;
    double hpdDownAt = -1.0, lastHealAt = -1e9;
    int healPhase = 0;      // 0 idle, 1 HPD low, 2 HPD high (waiting)
    bool sourceRecovery = false;
    bool sourceReacquiring = false;
    bool inputRatePending = true;
    double inputFps = 0.0;
    double nextInputRateCheck = 0.0;
    double sourceRecoveryAt = 0.0, sourceRetryAt = 0.0;
    double sourceLockedAt = -1.0, sourceStartAfter = 0.0;

    while (run) {
        // Debounced autosave (300 ms after the last change, like Windows).
        presets.tick(now_ms());
        // On-demand switch from the page. In VP, only "go to player" is an
        // action; a Player request without a file is ignored (the page says
        // so from /state).
        if (ctx.modeReq.load() != 0) {
            const int want = ctx.modeReq.exchange(0);
            if (want == 3) {   // Home/library
                ctx.screenHome = true;
                // Take the panel back AFTER the engine has stopped, not before.
                // Painting the status frame here meant two presenters owned the
                // CRTC at once: the library flipped its own frame over the
                // status, then cur->stop() freed that very buffer and the VOP
                // kept scanning freed memory until the next phase painted —
                // the black section (and the green flash) between the status
                // screen and the library. Deferred, the sequence on the panel is
                // video -> status -> library, with the status frame SetCrtc'd
                // once the capture presenter is gone and the CMA it held is
                // free again.
                run = false;
            } else if (want == 2 && playerFile) {
                toPlayer = true;
                run = false;
            }
        }
        // Unattended measurement: stop after SH_SECONDS so the run ends with a
        // clean teardown instead of a kill.
        if (sh_seconds > 0.0 && (now_ms() - t_start) / 1000.0 >= sh_seconds)
            run = false;
        {
            const double tnow = (now_ms() - t_start) / 1000.0;
            if (swAt && !sw1 && tnow >= atof(swAt)) {
                sw1 = true;
                toPlayer = true;
                run = false;
            }
        }
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) run = false;
            if (ev.type != SDL_KEYDOWN) continue;
            const SDL_Keycode k = ev.key.keysym.sym;
            if (k == SDLK_q || k == SDLK_ESCAPE) {
                run = false;
            } else if (k == SDLK_m) {
                toPlayer = true;
                run = false;
            }
        }
        // INFO is queued into libzion_render's existing overlay pass before
        // tick(), so it is composited with the captured frame before the flip.
        glViewport(0, 0, W, H);
        if (inputRatePending && shellHeld && !sourceRecovery &&
            now_ms() >= nextInputRateCheck) {
            nextInputRateCheck = now_ms() + 200.0;
            double inputHz = 0.0;
            if (vp.inputRate(&inputHz)) {
                inputFps = inputHz;
                const auto input = vp.status().input;
                applyProfile(vp_profile(input.width, input.height, inputHz));
                const double outputHz = match_output_rate(ctx, inputHz);
                vp.setPresentRate(outputHz);
                inputRatePending = false;
            }
        }
        // INFO OSD: REMOVED. No card is painted, uploaded or composited in VP
        // mode either; the state row cannot raise one.
        (void)ctx.vpInfoReq.exchange(0);
        router.set_silent("out.showStats", 0);
        struct zion_render *const renderer = vp.renderer();
        const bool presented = !sourceRecovery && cur->tick(now_ms());
        if (!sourceRecovery && vp.sourceChanged()) {
            applyProfile(VpProfile::Acquiring);
            vp.suspend();
            if (!kms.ready() && cardFd >= 0 && !kms.init(kmsCfg))
                fprintf(stderr, "shell: cannot prepare HDMI change presenter\n");
            const bool shown = kms.ready() &&
                status_frame(kms, "Re-negotiating HDMI",
                             "The source changed its signal — waiting for it to lock again.");
            const double deadline = now_ms() + 1000.0;
            while (shown && !confirmed_on_glass(kms, cardFd) && now_ms() < deadline)
                usleep(1000);
            if (shown && confirmed_on_glass(kms, cardFd)) {
                if (healPhase == 1 && !vp.setHpd(1))
                    fprintf(stderr, "shell: failed to restore HDMI hot-plug\n");
                // The INFO card texture lives in the renderer that is about to
                // die. Drop the handle with it, or the restarted pipeline sees a
                // non-zero (stale) handle, skips the upload branch, and draws
                // nothing until the next 3 s repaint.
                if (infoTexture) {
                    zion_render_overlay_release_static(vp.renderer());
                    infoTexture = 0;
                }
                infoPaintedAt = -1e9;
                router.bind(nullptr);
                vp.stop();
                sourceRecovery = true;
                sourceReacquiring = true;
                sourceRecoveryAt = now_ms();
                sourceRetryAt = sourceRecoveryAt;
                sourceLockedAt = -1.0;
                sourceStartAfter = sourceRecoveryAt;
                shellHeld = true;
                inputRatePending = true;
                nextInputRateCheck = 0.0;
                startedAt = sourceRecoveryAt;
                splAt = sourceRecoveryAt;
                healPhase = 0;
                fprintf(stderr, "shell: HDMI change banner on scanout; waiting for lock\n");
            } else {
                fprintf(stderr, "shell: HDMI change banner did not reach scanout\n");
            }
        }
        if (sourceRecovery && now_ms() >= sourceRetryAt) {
            const double t = now_ms();
            sourceRetryAt = t + 200.0;
            const int fd = open("/dev/video20", O_RDWR | O_CLOEXEC);
            bool locked = false;
            if (fd < 0) {
                fprintf(stderr, "shell: cannot check HDMI input: %s\n", strerror(errno));
            } else {
                v4l2_dv_timings timings{};
                locked = ioctl(fd, VIDIOC_QUERY_DV_TIMINGS, &timings) == 0;
                const int error = errno;
                close(fd);
                if (!locked && error != ENOLINK && error != ENOLCK &&
                    error != ENODATA && error != EINTR)
                    fprintf(stderr, "shell: cannot query HDMI timing: %s\n", strerror(error));
            }
            if (!locked) sourceLockedAt = -1.0;
            else if (sourceLockedAt < 0.0) sourceLockedAt = t;
            // The receiver can briefly report lock while it is still changing
            // formats. Starting capture in that window leaves a dead stream.
            const bool stableLock = sourceLockedAt >= 0.0 &&
                                    t - sourceLockedAt >= 1200.0;
            // If lock never returns, restart anyway so the existing HPD stall
            // recovery can still repair a disconnected or wedged receiver.
            if (t >= sourceStartAfter &&
                (stableLock || t - sourceRecoveryAt >= 8000.0)) {
                if (vp.start()) {
                    sourceRecovery = false;
                    lastFrames = -1;
                    lastFrameAt = now_ms();
                    fprintf(stderr, "shell: HDMI capture restarted after source change\n");
                } else {
                    fprintf(stderr, "shell: HDMI source-change restart failed; retrying\n");
                    sourceStartAfter = now_ms() + 2000.0;
                    sourceLockedAt = -1.0;
                }
            }
        }
        // The library has now put its OWN frame on the CRTC (and flipped it), so
        // the shell's buffers are no longer being scanned: only now is it safe
        // to destroy them. Doing it before the first frame freed memory the VOP
        // was still reading — which is why the splash showed as pure black.
        {
            const double nowW = now_ms();
            if (startedAt < 0.0) startedAt = nowW;
            if (shellHeld) {
                if (presented && cur->status().frames > 0 && kms.ready() &&
                    !kms.onGlass()) {
                    shellHeld = false;
                    sourceReacquiring = false;
                    // The library is presenting now, so the shell's buffers are
                    // not being scanned: keep the PRESENTER (reused on the way
                    // back to Home) but release its buffers for the duration of
                    // the capture, which is the CMA-hungry part of the product.
                    glFinish();
                    // SH_KEEP_KMS=1 A/B: hold the shell's scanout buffers for
                    // the whole VP phase instead of freeing them mid-session.
                    if (!getenv("SH_KEEP_KMS")) kms.shutdown();
                } else if (!presented && kms.ready() &&
                           nowW - startedAt > 4000.0 &&
                           splAt < startedAt + 4000.0) {
                    // The static status framebuffer stays visible without a
                    // repaint. Only upload again when the message changes.
                    splAt = nowW;
                    const bool longWait = nowW - startedAt > 4000.0;
                    status_frame(
                        kms,
                        sourceReacquiring ? "Re-negotiating HDMI"
                        : longWait ? "Waiting for the HDMI signal"
                                 : "Switching to the HDMI input",
                        sourceReacquiring
                            ? "The source changed its signal — waiting for it to lock again."
                        : longWait
                            ? "The source is connected but not sending yet — "
                              "check it is switched on and awake."
                            : "The picture appears as soon as the source "
                              "locks.");
                }
            }
        }
        {
            const long long f = cur->status().frames;
            const double t = now_ms();
            if (f != lastFrames) {
                lastFrames = f;
                lastFrameAt = t;
                if (healPhase) {
                    fprintf(stderr, "shell: capture recovered after HPD cycle\n");
                    // The source came back (often at a different mode, which is
                    // what made the link drop). Say so over the picture: the
                    // OSD draws on the frame that just resumed.
                    osd.toast("HDMI link restored", 1.0f);
                    healPhase = 0;
                }
            } else if (!sourceRecovery && cur->kind() == EngineKind::CaptureVp) {
                const double stalled = (t - lastFrameAt) / 1000.0;
                if (healPhase == 0 && stalled > 8.0 && t - lastHealAt > 30000.0) {
                    fprintf(stderr,
                            "shell: no frames for %.0fs — cycling HDMI hot-plug\n",
                            stalled);
                    vp.setHpd(0);
                    hpdDownAt = t;
                    lastHealAt = t;
                    healPhase = 1;
                } else if (healPhase == 1 && t - hpdDownAt > 2000.0) {
                    vp.setHpd(1);
                    healPhase = 2;
                } else if (healPhase == 2 && t - lastHealAt > 8000.0) {
                    // HPD came back but the stream did not: when the link is
                    // pulled out from under a running capture, the driver
                    // stops streaming and never resumes it for us (measured:
                    // frames stay frozen at the last count). Rebuild the
                    // capture pipeline in place — the same teardown the mode
                    // switch does, without leaving the process.
                    fprintf(stderr,
                            "shell: capture still stalled — restarting the "
                            "pipeline\n");
                    vp.suspend();
                    // Stopping the engine also drops the library's presenter,
                    // which leaves the plane with no buffer at all: the panel
                    // MUST NOT be bare between the teardown and the new
                    // presenter's first flip. Put the shell's presenter back and
                    // say what is happening.
                    if (!kms.ready() && cardFd >= 0) {
                        if (!kms.init(kmsCfg))
                            fprintf(stderr, "shell: no presenter for the "
                                            "renegotiation screen\n");
                    }
                    status_frame(kms, "Re-negotiating HDMI",
                                 "The source changed its signal — waiting for "
                                 "it to lock again.");
                    shellHeld = true;      // keep the status up until video
                    applyProfile(VpProfile::Acquiring);
                    inputRatePending = true;
                    nextInputRateCheck = 0.0;
                    splAt = -1e9;
                    if (infoTexture) {
                        zion_render_overlay_release_static(vp.renderer());
                        infoTexture = 0;
                    }
                    infoPaintedAt = -1e9;
                    router.bind(nullptr);
                    vp.stop();
                    if (!vp.start())
                        fprintf(stderr, "shell: capture restart FAILED\n");
                    healPhase = 0;
                    lastFrameAt = t;    // give the new pipeline its own 8 s
                }
            }
        }
        // The page must not freeze when the picture does: with no frames (the
        // HDMI source asleep, "link severed") the facts used to stop updating
        // entirely, so the DEVICE tab went blank instead of saying so. Present
        // per frame, otherwise 4 Hz.
        static double factsAt = -1e9;
        if (presented || now_ms() - factsAt > 250.0) {
            factsAt = now_ms();
            {
                HttpApi::Facts f;
                const EngineStatus s = cur->status();
                f.mode = cur->kind() == EngineKind::CaptureVp ? "VP" : "Player";
                f.fps = s.fps;
                f.nlsOn = router.post().nlsOn;
                f.nlsRatio[0] = s.nlsRatio[0];
                f.nlsRatio[1] = s.nlsRatio[1];
                for (int i = 0; i < 4; i++) f.grade[i] = s.grade[i];
                f.gradeOn = s.gradeOn;
                // FULL label here ("Dolby Vision LLDV", "HDR10", …). The compact
                // status line on the page shortens it; every other surface
                // prints it whole.
                f.signal = vp.signalLabel();
                // Hardware Info: the SAME numbers the TV overlay prints. The
                // strings must outlive the call, so they are static.
                static char inputBuf[96], urlBuf[64];
                if (cur->kind() == EngineKind::CaptureVp)
                    snprintf(inputBuf, sizeof inputBuf, "%dx%d · %s",
                             s.input.width, s.input.height,
                             pixel_format_name(s.input.format));
                // (no input yet is reported by the page from fps == 0)
                else
                    snprintf(inputBuf, sizeof inputBuf, "%s",
                             playerFile ? playerFile : "internal");
                f.input = inputBuf;
                f.inputFps = inputRatePending ? 0.0 : inputFps;
                f.performanceProfile = vp_profile_name(activeProfile);
                if (cur->kind() == EngineKind::CaptureVp) {
                    auto &si = f.sourceSignal;
                    si.transport = "HDMI";
                    si.container = "N/A (live)";
                    si.hdr = vp.signalLabel();
                    si.width = s.input.width; si.height = s.input.height;
                    si.frameRate = f.inputFps;
                    switch (s.input.format) {
                        case PixelFormat::NV20_10_422: signal_pixel_format(si, "nv20"); break;
                        case PixelFormat::NV16_8_422: signal_pixel_format(si, "nv16"); break;
                        case PixelFormat::NV24_8_444: signal_pixel_format(si, "nv24"); break;
                        case PixelFormat::NV12_8_420: signal_pixel_format(si, "nv12"); break;
                        default: break;
                    }
                    if (s.input.matrix != Matrix::Unknown)
                        si.primaries = matrix_name(s.input.matrix);
                    si.matrix = s.input.matrix == Matrix::BT2020_NCL ?
                        "BT.2020 NCL" : s.input.matrix == Matrix::BT709 ? "BT.709" : "";
                    if (s.input.transfer != Transfer::Unknown) {
                        si.transfer = transfer_name(s.input.transfer);
                        if (!vp.transferReported()) si.transfer += " (inferred)";
                    }
                    if (s.input.range != Range::Unknown)
                        si.range = range_name(s.input.range);
                    si.note = "HDMI capture format. The receiver does not expose "
                        "HDR10+ dynamic metadata or the source file's DV profile.";
                }
                f.outW = W;
                f.outH = H;
                f.frames = s.frames;
                f.drops = s.drops;
                if (cur->kind() == EngineKind::CaptureVp) {
                    f.audioOut = "N/A";
                    const auto capture = vp.captureCounters();
                    f.dropsEstimated = !capture.exact;
                    if (capture.exact) {
                        f.drops = capture.starved;
                        f.captureDmaErrors = capture.dmaErrors;
                    }
                }
                for (int i = 0; i < 4; i++) f.active[i] = s.active[i];
                f.barsArmed = s.barsArmed;
                // THE ACTIVE LIST for an IN-PROCESS engine. It used to be filled
                // from the renderer's facts FILE, which only the mpv child
                // writes — so in VP every layer read "off" no matter what was
                // running. Build it from what this process is actually doing.
                if (cur->kind() == EngineKind::CaptureVp && vp.renderer()) {
                    struct zion_status zs;
                    zion_render_status(vp.renderer(), &zs);
                    f.gpuWorkMs = zs.gpuWorkMs;
                    struct zion_present_stats delivery{};
                    if (zion_render_present_stats(vp.renderer(), &delivery)) {
                        f.displayRepeats = delivery.repeats;
                        f.displayFlipErrors = delivery.failures;
                        f.displayTimeouts = delivery.timeouts;
                    }
                    f.pipe[0] = 1;                     // zero-copy dmabuf import
                    f.pipe[1] = zion_render_present_active(vp.renderer());
                    f.pipe[2] = zion_render_present_depth(vp.renderer());
                    if (f.pipe[1])
                        zion_render_present_size(vp.renderer(), &f.outW, &f.outH);
                    f.pipe[3] = vp.signal() != 1 &&
                                router.get("hdr.toneMap") > 0.5 &&
                                router.get("hdr.hdrPass") <= 0.5 ? 1 : 0;
                    f.pipe[4] = (router.get("zion.enabled") > 0.5 &&
                                 router.get("zion.toneMode") > 1.5) ? 1 : 0;
                    f.pipe[5] = 0;    // HDMI has no RPU/EL to compose locally
                    f.pipe[6] = zs.nlsOn && zs.nlsRatio[0] != 1.0f ? 1 : 0;
                    f.pipe[7] = router.get("postfx.deband") > 0.5 ? 1 : 0;
                    f.pipe[8] = zs.dither10 ? 1 : 0;
                    f.pipe[9] = router.get("postfx.mc") > 0.5 ? 1 : 0;
                    static char vpPipe[192];
                    int at = 0;
                    at += snprintf(vpPipe + at, sizeof vpPipe - at, "%d-bit out",
                                   f.pipe[2]);
                    const struct { int on; const char *name; } stages[] = {
                        {f.pipe[0], "zero-copy"},  {f.pipe[1], "kms presenter"},
                        {f.pipe[3], "tone map"},   {f.pipe[4], "AUTO ML grade"},
                        {f.pipe[5], "DV FEL"},     {f.pipe[6], "NLS fused"},
                        {f.pipe[7], "deband"},     {f.pipe[8], "dither"},
                        {f.pipe[9], "micro-contrast"},
                    };
                    for (const auto &st : stages)
                        if (st.on && at < (int)sizeof vpPipe)
                            at += snprintf(vpPipe + at, sizeof vpPipe - at,
                                           " · %s", st.name);
                    f.pipeline = vpPipe;
                }
                // sysfs + /proc once a second, not per frame.
                fillHardware(f);
                if (cur->kind() == EngineKind::CaptureVp && vp.renderer()) {
                    struct zion_status zs;
                    zion_render_status(vp.renderer(), &zs);
                    renderer_signal(f, router, zs.outputGamut);
                }
                ctx.http.setFacts(f);
            }
        }
        if (presented) {
            // Every web/remote action is acknowledged on screen — the Windows
            // toast, bottom-centre — even when the info panel is hidden.
            {
                char msg[160];
                double age = 0;
                if (ctx.http.lastAction(msg, sizeof msg, &age) && age < 3000.0) {
                    const double a = age < 2200.0 ? 1.0
                                    : 1.0 - (age - 2200.0) / 800.0;
                    osd.toast(msg, a);
                }
            }
            // SH_OSD_SNAP: one-shot PPM instrument alongside the requested PNG.
            {
                static const char *osdSnap = getenv("SH_OSD_SNAP");
                static int osdFrame = -2;      // -2 = not read yet
                if (osdFrame == -2) {
                    const char *f = getenv("SH_OSD_SNAP_FRAME");
                    osdFrame = f ? atoi(f) : 0;
                }
                if (osdSnap && osdFrame > 0 &&
                    (int)cur->status().frames == osdFrame) {
                    unsigned char *buf = (unsigned char *)malloc(
                        (size_t)W * H * 4);
                    if (buf) {
                        // Read the buffer the library just drew and left bound
                        // (its scanout FBO); the shell no longer owns one here.
                        glPixelStorei(GL_PACK_ALIGNMENT, 1);
                        glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, buf);
                        FILE *f = fopen(osdSnap, "wb");
                        if (f) {
                            fprintf(f, "P6\n%d %d\n255\n", W, H);
                            for (int y = H - 1; y >= 0; y--) {
                                const unsigned char *row = buf + (size_t)y * W * 4;
                                for (int x = 0; x < W; x++) {
                                    fputc(row[x * 4 + 0], f);
                                    fputc(row[x * 4 + 1], f);
                                    fputc(row[x * 4 + 2], f);
                                }
                            }
                            fclose(f);
                            fprintf(stderr, "shell: osd snapshot -> %s\n",
                                    osdSnap);
                        }
                        free(buf);
                    }
                    osdFrame = -1;      // one shot
                }
            }
            glFinish();
            const int request = ctx.vpSnapReq.exchange(0);
            if (request > 0) {
                const char *path = getenv("SH_SNAP_PATH");
                if (!path || !*path) path = "/tmp/zion_snap.png";
                const bool ok = zion_render_snapshot_latch(vp.renderer(), W, H) &&
                    zion_render_snapshot_write_png(vp.renderer(), path);
                ctx.vpSnapDone.store(ok ? request : -request);
                if (!ok) fprintf(stderr, "shell: HDMI snapshot failed\n");
            }
            // The library presented this frame itself (its KMS presenter flips
            // inside tick). SDL must NOT swap here: its 1280x720 window surface
            // would be flipped onto the CRTC over the capture, which is the
            // "media player / black" flicker on the panel.
            cur->afterSwap();
        } else {
            // Nothing to present (no source, or the capture is between
            // rebuilds): don't spin a core while waiting.
            usleep(2000);
        }
    }

    // The router outlives this phase: unbind before the renderer is freed, or a
    // later `set` would push into a dangling pointer.
    router.bind(nullptr);
    // Replace the capture's scanout before freeing the buffers it owns.
    // RmFB on the live framebuffer blanks the CRTC immediately.
    if (ctx.screenHome || toPlayer) {
        if (!kms.ready() && cardFd >= 0 && !kms.init(kmsCfg))
            fprintf(stderr, "shell: cannot prepare transition presenter: %s\n",
                    strerror(errno));
        if (kms.ready()) {
            const bool shown = status_frame(
                kms, toPlayer ? "Starting" : "Returning to the library",
                toPlayer ? ctx.playTitle.c_str() : "One moment.",
                toPlayer ? ctx.playPath.c_str() : nullptr);
            const double deadline = now_ms() + 1000.0;
            while (shown && !confirmed_on_glass(kms, cardFd) && now_ms() < deadline)
                usleep(1000);
            if (!shown || !confirmed_on_glass(kms, cardFd))
                fprintf(stderr, "shell: transition did not reach scanout before capture stop\n");
        }
    }
    cur->stop();
    osd.shutdown();
    // The capture presenter has released the CRTC and freed its buffers, so
    // this is the first moment the shell can own the panel again without a
    // second presenter flipping over it — and the moment its own 4K buffers
    // are cheapest to allocate. This frame is what the panel shows while the
    // library screen sets itself up in the next phase.
    if (ctx.screenHome && !toPlayer && !kms.onGlass()) {
        if (!kms.ready() && cardFd >= 0 && !kms.init(kmsCfg))
            fprintf(stderr, "shell: cannot take the panel back (%s)\n",
                    strerror(errno));
        if (kms.ready())
            status_frame(kms, "Returning to the library", "One moment.");
    }
    // Leaving to the PLAYER child gives up only master: the presenter, its GL
    // context and the fd stay, so the "Returning to the library" frame is on
    // the panel when the phase ends and the same buffer set is drawn into
    // next. Quitting tears everything down.
    {
        const int rc = ctx.screenHome ? 2 : (toPlayer ? 1 : 0);
        if (rc == 1) display_handover(ctx);
        else if (rc == 0) display_end(ctx);
        if (outW) *outW = W;
        if (outH) *outH = H;
        return rc;
    }
}

// ---------------------------------------------------------------------------
// The player path IS the standalone player: mpv with --vo=zion, which links the
// same libzion_render and is the configuration measured at 0 drops. The shell
// released the display before we get here, so mpv can take DRM master.
// Read the playing file's streams from mpv and publish them. The audio/sub
// lists are properties of the FILE, so they are rebuilt whenever the list
// changes — the Playback rows have no static options to offer.
struct PlayerState {
    int audioCount = 0, subCount = 0;
    HttpApi::Facts::Track audio[16], subs[16];
    double delay = 0.0;
    int mode = 0;              // 0 PCM, 1 bitstream
    char labels[32][64] = {{0}};
    int labelNext = 0;
    const char *label(const std::string &s) {
        char *slot = labels[labelNext++ % 32];
        snprintf(slot, 64, "%s", s.c_str());
        return slot;
    }
};

// What an audio stream actually IS, as a person would say it: "Dolby Atmos",
// "Dolby Digital Plus", "DTS-HD MA", plus its layout. mpv only knows the
// codec id ("truehd", "eac3"), while the profile string that distinguishes
// Atmos from plain TrueHD comes from ffprobe's view of the same file — read
// once when the player starts, keyed by PID.
struct AudioMeta {
    int index = -1;        // ffprobe stream index, for dedupe
    std::string name;      // "Dolby Atmos"
    std::string layout;    // "7.1", "5.1(side)", "stereo"
    std::string codec;     // ffprobe codec_name: "ac3", "dts", "truehd"…
    std::string lang;      // stream tag language, "eng"…
};
// In stream order. ORDER IS NOT A KEY: this list is ffprobe's view of the raw
// stream, while the page's tracks come from mpv's track-list — and for a disc
// played through libbluray those are two different lists (the PLAYLIST's
// stream numbering, not the .m2ts's). Matching by position showed an AC-3 row
// where the DTS-HD MA track was. Entries are matched on (language, codec).
static std::vector<AudioMeta> g_audioMeta;

static std::string audio_brand(const std::string &codec,
                               const std::string &profile) {
    if (profile.find("Atmos") != std::string::npos) return "Dolby Atmos";
    if (codec == "truehd") return "Dolby TrueHD";
    if (codec == "eac3") return "Dolby Digital Plus";
    if (codec == "ac3") return "Dolby Digital";
    if (codec.rfind("dts", 0) == 0) {
        if (profile.find("DTS:X") != std::string::npos) return "DTS:X";
        if (profile.find("MA") != std::string::npos) return "DTS-HD MA";
        if (profile.find("HRA") != std::string::npos) return "DTS-HD HR";
        return "DTS";
    }
    if (codec.rfind("pcm", 0) == 0 || codec == "pcm_bluray") return "PCM";
    if (codec == "aac") return "AAC";
    if (codec == "flac") return "FLAC";
    if (codec == "mlp") return "MLP";
    return std::string();
}

// One ffprobe at player start. It reads headers, not the film.
static void probe_audio_meta(const char *file, const char *hdr = nullptr) {
    g_audioMeta.clear();
    const char *ffprobe = getenv("SH_FFPROBE");
    if (!ffprobe) ffprobe = "/opt/unplugged-sdk/arm64/bin/ffprobe";
    char hb[512] = "";
    if (hdr && *hdr) snprintf(hb, sizeof hb, "-headers \"%s\" ", hdr);
    char cmd[1200];
    snprintf(cmd, sizeof cmd,
             "LD_LIBRARY_PATH=/opt/unplugged-sdk/arm64/lib:"
             "/opt/unplugged-sdk/arm64/lib/aarch64-linux-gnu "
             "%s -v error %s-select_streams a -show_entries "
             "stream=index,codec_name,profile,channel_layout"
             ":stream_tags=language -of compact=p=0 \"%s\"",
             ffprobe, hb, file);
    FILE *p = popen(cmd, "r");
    if (!p) return;
    char line[512];
    while (fgets(line, sizeof line, p)) {
        std::string s(line);
        std::string codec, profile, layout, slang;
        int index = -1;
        size_t at = 0;
        while (at < s.size()) {
            const size_t bar = s.find('|', at);
            const std::string field =
                s.substr(at, (bar == std::string::npos ? s.size() : bar) - at);
            const size_t eq = field.find('=');
            if (eq != std::string::npos) {
                const std::string k = field.substr(0, eq);
                const std::string v = field.substr(eq + 1);
                if (k == "index") index = atoi(v.c_str());
                else if (k == "codec_name") codec = v;
                else if (k == "profile") profile = v;
                else if (k == "channel_layout") layout = v;
                else if (k == "tag:language") slang = v;
            }
            if (bar == std::string::npos) break;
            at = bar + 1;
        }
        // compact=p=0 prints the program section AND the stream section; keep the
// first occurrence of each index only.
        if (index < 0) continue;
        bool seen = false;
        for (const auto &e : g_audioMeta)
            if (e.index == index) seen = true;
        if (seen) continue;
        AudioMeta m;
        m.index = index;
        m.name = audio_brand(codec, profile);
        m.codec = codec;
        m.lang = slang;
        while (!layout.empty() && (layout.back() == ' ' || layout.back() == '\n' ||
                                   layout.back() == '\r'))
            layout.pop_back();
        m.layout = layout;
        g_audioMeta.push_back(m);
    }
    pclose(p);
    if (!g_audioMeta.empty())
        fprintf(stderr, "shell: ffprobe described %zu audio stream(s)\n",
                g_audioMeta.size());
}

// A row's label has to read like a person: "English · TrueHD · 7.1 ch", not
// "hdmv_pgs_subtitle". Language comes from mpv when the container has it
// (.mkv), otherwise from the disc's playlist by PID (BDMV .m2ts).
// `langIndex` indexes the playlist's stream list (unique pids for audio);
// `metaIndex` indexes ffprobe's stream list (every track, AC3 cores included).
static void buildTrackLabel(MpvIpc &ipc, int i, const char *type,
                            const std::vector<std::string> *bdmvLangs,
                            int langIndex, int metaIndex, char *out,
                            size_t n) {
    char prop[96];
    std::string lang, title, codec, channels;
    snprintf(prop, sizeof prop, "track-list/%d/lang", i);
    ipc.get_string(prop, &lang);
    if (lang.empty() && bdmvLangs && langIndex >= 0 &&
        langIndex < (int)bdmvLangs->size())
        lang = (*bdmvLangs)[langIndex];
    snprintf(prop, sizeof prop, "track-list/%d/title", i);
    ipc.get_string(prop, &title);
    snprintf(prop, sizeof prop, "track-list/%d/codec", i);
    ipc.get_string(prop, &codec);
    snprintf(prop, sizeof prop, "track-list/%d/demux-channels", i);
    ipc.get_string(prop, &channels);
    std::string s;
    const char *langName = lang.empty() ? nullptr : language_name(lang);
    if (langName) s += langName;
    else if (!lang.empty()) s += lang;          // "und" and friends, as-is
    if (!title.empty()) {
        if (!s.empty()) s += " · ";
        s += title;
    }
    // Audio prefers ffprobe's description (it can say "Dolby Atmos"), but ONLY
    // the entry that describes THIS track: matched on language and codec. A
    // position match put an AC-3 row where the DTS-HD MA track was, because a
    // disc's playlist numbering is not the .m2ts's (libbluray renumbers).
    std::string codecText;
    if (!strcmp(type, "audio") && !g_audioMeta.empty()) {
        int pick = -1, matches = 0;
        for (int i = 0; i < (int)g_audioMeta.size(); i++) {
            const AudioMeta &e = g_audioMeta[i];
            if (!e.lang.empty() && !lang.empty() && e.lang != lang) continue;
            if (!e.codec.empty() && !codec.empty() && e.codec != codec) continue;
            pick = i;
            matches++;
        }
        if (matches == 1) {
            codecText = g_audioMeta[pick].name;
            if (!g_audioMeta[pick].layout.empty())
                channels = g_audioMeta[pick].layout;
        }
    }
    if (codecText.empty()) {
        const char *pretty = codec.empty() ? nullptr : codec_display_name(codec);
        codecText = pretty ? pretty : codec;
    }
    if (!codecText.empty()) {
        if (!s.empty()) s += " · ";
        s += codecText;
    }
    if (!strcmp(type, "audio") && !channels.empty()) {
        // mpv gives a layout ("7.1") or a bare count ("unknown6"); either way
        // the row should read "7.1 ch" / "6 ch", never "unknown6ch".
        if (channels.rfind("unknown", 0) == 0) channels = channels.substr(7);
        s += " · " + channels;
        if (channels.find("stereo") == std::string::npos &&
            channels.find("mono") == std::string::npos)
            s += " ch";
    }
    if (s.empty()) s = type;
    // A disc can carry TWO graphics streams for one language: the first is the
    // full dialogue track, the second is the forced ("signs & songs") set.
    // Romulus declares eng, fra, spa, jpn, fra, spa, jpn — 7 PGS streams — so
    // without this the list shows two identical rows per language and reads as a
    // defect. Say what the second one is; picking it expecting full subtitles is
    // otherwise a surprise.
    if (!strcmp(type, "sub") && bdmvLangs && langIndex > 0 &&
        langIndex < (int)bdmvLangs->size()) {
        int same = 0;
        for (int k = 0; k < langIndex; k++)
            if ((*bdmvLangs)[k] == (*bdmvLangs)[langIndex]) same++;
        if (same > 0) s += " · forced";
    }
    snprintf(out, n, "%s", s.c_str());
}

// ---- subtitle placement ----------------------------------------------------
//
// The player's renderer lives in the child (mpv --vo=zion), so the shell cannot
// see the frame: the VO publishes the geometry to ZION_FACTS and this side turns
// it into mpv's sub-pos. See sub_place.h for the rule and vo_zion.c for the
// publisher.
struct ZionFacts {
    int srcH = 0;        // source frame height, rows
    int picBot = 0;      // picture's bottom edge (block excluded), rows
    int subValid = 0, subTop = 0, subBot = 0;
    unsigned subFrame = 0;   // statistics frame the block was measured on
    int nls = 0;         // the warp is running (requested AND bars armed)
    int dovi = 0;        // the frame carries a Dolby Vision RPU
    int dvEl = 0;        // ...with the enhancement layer composed
    int dvNlq = 0;       // ...and a residual in it
    unsigned dvLvMask = 0;   // RPU levels carried (bit n = level n)
    int dvL1Ok = 0;          // the RPU's Level-1 statistics were readable
    float dvL1Min = 0, dvL1Avg = 0, dvL1Max = 0;   // nits
    int armed = 0;       // the bar detector has a picture rect
    float active[4] = {0, 0, 1, 1};   // that rect, bottom-up UV
    float ratio[2] = {1, 1};          // the warp actually applied
    float grade[4] = {0, 0, 0, 0};    // g / R / toe / guard actually applied
    int gradeOn = 0;
    // What the pipeline is running: zero-copy, presenter, depth, tone map,
    // AUTO grade, DV compose, NLS, deband, dither, micro-contrast.
    int pipe[10] = {0};
    // The same flags individually, so the page's rows mirror the RUNNING
    // state. `mc` folds in the cheap deband-MC; `fullmc` is the 9-tap pass.
    int tone = 1, deband = 0, dither = 0, mc = 0, fullmc = 0, autoOn = 0;
    int mmrLut = 0;     // active DV MMR reshape grid (0 = exact)
    int dither10 = 0;   // output TPDF dither active
    int infoOverlay = 0;  // VO can composite the shell's Cairo INFO card
    int infoPlane = 0;    // ...on a hardware plane (patches); else whole cards
    int outGamut = 0;     // resolved output primaries (0 709, 1 2020, 2 P3)
    int gradeLutN = 0;    // baked grade LUT grid in force (0 = exact chain)
    float scenePeakNits = 0, sceneMeanNits = 0;   // AUTO grade's scene reading
    float gpuMs = -1.0f;
    float gpuWorkMs = -1.0f;   // work window, excludes the flip wait
    bool ok = false;
};

static bool readZionFacts(ZionFacts *out) {
    *out = ZionFacts();
    static const char *path = nullptr;
    if (!path) {
        const char *e = getenv("SH_ZION_FACTS");
        // tmpfs: the VO republishes this file through tmp+rename every frame,
        // and a disk-backed path made the VO block on writeback (see the child
        // env in the player launch).
        path = (e && *e) ? e : "/dev/shm/zion_facts";
    }
    FILE *f = fopen(path, "r");
    if (!f) return false;
    char line[128];
    int version = 0;
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "zionfacts %d", &version) == 1) {
            if (version != 1) break;
        } else if (!strncmp(line, "srch ", 5)) {
            sscanf(line + 5, "%d", &out->srcH);
        } else if (!strncmp(line, "picbot ", 7)) {
            sscanf(line + 7, "%d", &out->picBot);
        } else if (!strncmp(line, "sub ", 4)) {
            int fr = 0;
            if (sscanf(line + 4, "%d %d %d %d", &out->subValid, &out->subTop,
                       &out->subBot, &fr) == 4)
                out->subFrame = (unsigned)(fr > 0 ? fr : 0);
        } else if (!strncmp(line, "nls ", 4)) {
            sscanf(line + 4, "%d", &out->nls);
        } else if (!strncmp(line, "infoov ", 7)) {
            sscanf(line + 7, "%d", &out->infoOverlay);
        } else if (!strncmp(line, "infoplan ", 9)) {
            sscanf(line + 9, "%d", &out->infoPlane);
        } else if (!strncmp(line, "scene ", 6)) {
            sscanf(line + 6, "%f %f", &out->scenePeakNits, &out->sceneMeanNits);
        } else if (!strncmp(line, "gout ", 5)) {
            sscanf(line + 5, "%d", &out->outGamut);
        } else if (!strncmp(line, "glut ", 5)) {
            sscanf(line + 5, "%d", &out->gradeLutN);
        } else if (!strncmp(line, "dvlev ", 6)) {
            unsigned m = 0;
            if (sscanf(line + 6, "%u", &m) == 1) out->dvLvMask = m;
        } else if (!strncmp(line, "dvl1 ", 5)) {
            if (sscanf(line + 5, "%f %f %f", &out->dvL1Min, &out->dvL1Avg,
                       &out->dvL1Max) == 3)
                out->dvL1Ok = 1;
        } else if (!strncmp(line, "dovi ", 5)) {
            sscanf(line + 5, "%d %d %d", &out->dovi, &out->dvEl, &out->dvNlq);
        } else if (!strncmp(line, "armed ", 6)) {
            sscanf(line + 6, "%d", &out->armed);
        } else if (!strncmp(line, "active ", 7)) {
            sscanf(line + 7, "%f %f %f %f", &out->active[0], &out->active[1],
                   &out->active[2], &out->active[3]);
        } else if (!strncmp(line, "ratio ", 6)) {
            sscanf(line + 6, "%f %f", &out->ratio[0], &out->ratio[1]);
        } else if (!strncmp(line, "grade ", 6)) {
            sscanf(line + 6, "%f %f %f %f %d", &out->grade[0], &out->grade[1],
                   &out->grade[2], &out->grade[3], &out->gradeOn);
        } else if (!strncmp(line, "pipe ", 5)) {
            sscanf(line + 5, "%d %d %d %d %d %d %d %d %d %d", &out->pipe[0],
                   &out->pipe[1], &out->pipe[2], &out->pipe[3], &out->pipe[4],
                   &out->pipe[5], &out->pipe[6], &out->pipe[7], &out->pipe[8],
                   &out->pipe[9]);
        } else if (!strncmp(line, "tone ", 5)) {
            sscanf(line + 5, "%d", &out->tone);
        } else if (!strncmp(line, "deband ", 7)) {
            sscanf(line + 7, "%d", &out->deband);
        } else if (!strncmp(line, "dither ", 7)) {
            sscanf(line + 7, "%d", &out->dither);
        } else if (!strncmp(line, "mc ", 3)) {
            sscanf(line + 3, "%d", &out->mc);
        } else if (!strncmp(line, "fullmc ", 7)) {
            sscanf(line + 7, "%d", &out->fullmc);
        } else if (!strncmp(line, "auto ", 5)) {
            sscanf(line + 5, "%d", &out->autoOn);
        } else if (!strncmp(line, "mmrlut ", 7)) {
            sscanf(line + 7, "%d", &out->mmrLut);
        } else if (!strncmp(line, "dither10 ", 9)) {
            sscanf(line + 9, "%d", &out->dither10);
        } else if (!strncmp(line, "gpums ", 6)) {
            sscanf(line + 6, "%f", &out->gpuMs);
        } else if (!strncmp(line, "gpuwork ", 8)) {
            sscanf(line + 8, "%f", &out->gpuWorkMs);
        }
    }
    fclose(f);
    out->ok = version == 1 && out->srcH > 0;
    return out->ok;
}

// Bitmap subtitle codecs take sub-pos as a SHIFT of the drawn block. Text
// subtitles take it as a line position, and libass lays the block out with its
// own bottom margin — the two need different anchors (see sub_place.h).
static bool is_bitmap_sub(const std::string &codec) {
    return codec.find("pgs") != std::string::npos ||
           codec.find("dvb_sub") != std::string::npos ||
           codec.find("dvd_sub") != std::string::npos ||
           codec.find("xsub") != std::string::npos ||
           codec.find("vobsub") != std::string::npos;
}

static void applySubPlacement(ShellCtx &ctx) {
    if (!ctx.subPlace || !ctx.subSelected || !ctx.ipc.ok()) return;
    ZionFacts z;
    if (!readZionFacts(&z)) return;
    SubPlaceInput in;
    in.srcH = z.srcH;
    in.picBot = z.picBot;
    in.bandValid = z.subValid != 0;
    in.subTop = z.subTop;
    in.subBot = z.subBot;
    in.nlsOn = z.nls != 0;
    in.bitmap = ctx.subBitmap;
    in.curPos = ctx.subPos;
    in.haveAuthored = ctx.subAuthored > 0;
    in.authoredBot = ctx.subAuthored;
    // Two gates on this reading, because mpv re-renders a PGS cue lazily: after
    // a sub-pos change the renderer keeps seeing the OLD block (measured: the
    // pinned rows for seconds), and the last such detection carries a frame id
    // well past any fixed margin. So require both a frame after the write AND a
    // block position that differs from the one in force at that write — a stale
    // render repeats it exactly.
    const bool afterWrite = (int)z.subFrame >= ctx.subFrameGate;
    const bool movedSinceWrite =
        !ctx.subHaveRef || z.subTop != ctx.subRefTop || z.subBot != ctx.subRefBot;
    in.bandTrusted = afterWrite && movedSinceWrite;
    const SubPlaceOutput res = ComputeSubPlacement(in);
    if (res.learned) {
        ctx.subAuthored = res.authoredBot;
        fprintf(stderr, "shell: subtitle authored bottom is row %d (pic %d, h %d)\n",
                ctx.subAuthored, z.picBot, z.srcH);
    }
    if (!res.set) return;
    if (!ctx.ipc.set_number("sub-pos", res.pos)) {
        fprintf(stderr, "shell: sub-pos %.2f refused by mpv\n", res.pos);
        return;
    }
    fprintf(stderr,
            "shell: sub-pos %.2f -> %.2f (%s; nls=%d pic %d authored %d h %d "
            "%s)\n", ctx.subPos, res.pos, res.why, z.nls, z.picBot,
            ctx.subAuthored, z.srcH, ctx.subBitmap ? "bitmap" : "text");
    ctx.subPos = res.pos;
    // Remember the block that was in force at this write, and demand evidence
    // from past a few frames: the move lands within a couple of them.
    ctx.subRefTop = z.subTop;
    ctx.subRefBot = z.subBot;
    ctx.subHaveRef = z.subValid != 0;
    ctx.subFrameGate = (int)z.subFrame + 8;
}

// Wi-Fi state is asked of NetworkManager, and every question is a process
// launch. This runs on its own thread: fillHardware() is called from the frame
// loop, and a 100-300 ms nmcli launch there is a visible one-frame freeze in
// live capture (measured: connecting Wi-Fi made it worse, because NM is busy
// while activating). The loop reads the snapshot; it never runs the command.
namespace {
std::mutex g_wifiMu;
WifiStatus g_wifiSnap;
std::once_flag g_wifiOnce;

std::atomic<int> g_ntpSynced{-1};   // -1 = not asked yet

void wifi_poll_loop() {
    for (;;) {
        WifiStatus ws;
        if (wifi_status(&ws)) {
            std::lock_guard<std::mutex> lk(g_wifiMu);
            g_wifiSnap = ws;
        }
        // timedatectl is another process launch: same rule as nmcli, so it is
        // asked here and not on the frame loop.
        const std::string ntp =
            run_capture("timedatectl show -p NTPSynchronized --value 2>/dev/null");
        g_ntpSynced = ntp.find("yes") != std::string::npos ? 1 : 0;
        sleep(2);
    }
}
}  // namespace

// Device health for the page: thermals, clocks, uptime, the URL it is served
// on. sysfs + /proc, so once a second at most, and shared by both backends —
// in player mode this was simply never called, which is why the Device panel
// showed a GPU at -1 °C and an uptime of 0 while a file played.
static void fillHardware(HttpApi::Facts &f) {
    static double hwAt = -1e9;
    static HwStats hw;
    static long long uptime = 0;
    static char urlBuf[64];
    static char ipBuf[32];
    static char hostBuf[64];
    static char nameBuf[64];
    static char prevBuf[32];
    static char tzBuf[64];
    static char timeBuf[16];
    static char dateBuf[32];
    static const char *url = "";
    // Read the background snapshot; start the poller on first use.
    std::call_once(g_wifiOnce, [] { std::thread(wifi_poll_loop).detach(); });
    static std::string wState, wSsid, wIp, wSec, wPend;
    static int wPresent = 0, wSignal = 0;
    {
        std::lock_guard<std::mutex> lk(g_wifiMu);
        wPresent = g_wifiSnap.present ? 1 : 0;
        wState = g_wifiSnap.state;
        wSsid = g_wifiSnap.ssid;
        wIp = g_wifiSnap.ip;
        wSec = g_wifiSnap.sec;
        wPend = g_wifiSnap.pending;
        wSignal = g_wifiSnap.signal;
    }
    if (now_ms() - hwAt > 1000.0) {
        hwAt = now_ms();
        hardware_stats(&hw);
        uptime = system_uptime_s();
        local_ipv4(ipBuf, sizeof ipBuf);
        const char *portEnv = getenv("SH_HTTP_PORT");
        snprintf(urlBuf, sizeof urlBuf, "http://%s:%d/", ipBuf,
                 portEnv ? atoi(portEnv) : 8080);
        url = urlBuf;
        if (gethostname(hostBuf, sizeof hostBuf - 1) != 0) hostBuf[0] = '\0';
        hostBuf[sizeof hostBuf - 1] = '\0';

        // The version Revert would return to, from the updater's marker.
        prevBuf[0] = '\0';
        {
            FILE *pf = fopen("/opt/unplugged/app/previous", "r");
            if (pf) {
                if (fgets(prevBuf, sizeof prevBuf, pf)) {
                    size_t k = strlen(prevBuf);
                    while (k && (prevBuf[k - 1] == '\n' || prevBuf[k - 1] == '\r'))
                        prevBuf[--k] = '\0';
                }
                fclose(pf);
            }
        }
        // The user's name for this board. A small one-line file read is cheap
        // enough to stay inline (unlike nmcli, see the poller above).
        nameBuf[0] = '\0';
        {
            char path[256];
            const char *home = getenv("HOME");
            snprintf(path, sizeof path, "%s/.unplugged/board.name",
                     home && *home ? home : "/home/pi");
            FILE *nf = fopen(path, "r");
            if (nf) {
                if (fgets(nameBuf, sizeof nameBuf, nf)) {
                    size_t k = strlen(nameBuf);
                    while (k && (nameBuf[k - 1] == '\n' || nameBuf[k - 1] == '\r'))
                        nameBuf[--k] = '\0';
                }
                fclose(nf);
            }
        }
        // The zone is the /etc/localtime symlink's tail.
        tzBuf[0] = '\0';
        {
            char link[256];
            const ssize_t n = readlink("/etc/localtime", link, sizeof link - 1);
            if (n > 0) {
                link[n] = '\0';
                const char *mark = strstr(link, "zoneinfo/");
                snprintf(tzBuf, sizeof tzBuf, "%s", mark ? mark + 9 : link);
            }
        }
        {
            const time_t nowT = time(nullptr);
            struct tm lt;
            localtime_r(&nowT, &lt);
            strftime(timeBuf, sizeof timeBuf, "%H:%M", &lt);
            strftime(dateBuf, sizeof dateBuf, "%a %d %b", &lt);
        }
    }
    f.ip = ipBuf;
    f.host = hostBuf;
    f.name = nameBuf;
    f.tz = tzBuf;
    f.localTime = timeBuf;
    f.localDate = dateBuf;
    f.ntpSynced = g_ntpSynced.load();
    f.wifiPresent = wPresent;
    f.wifiState = wState.c_str();
    f.wifiSsid = wSsid.c_str();
    f.wifiIp = wIp.c_str();
    f.wifiSec = wSec.c_str();
    f.wifiPending = wPend.c_str();
    f.wifiSignal = wSignal;
    f.gpuTempC = hw.gpuTempC;
    f.cpuTempC = hw.cpuTempC;
    f.gpuPct = hw.gpuPct;
    f.cpuPct = hw.cpuPct;
    f.hz = g_outputHz.load();
    f.previous = prevBuf;
    f.gpuHz = hw.gpuHz;
    f.cpuHz = hw.cpuHz;
    f.uptimeSec = uptime;
    f.url = url;
    // Two versions, both read, never guessed (see BUILD SIGNATURE above).
    const BuildTag &tag = build_tag();
    f.app = app_version();
    f.fw = tag.token.c_str();
    f.fwShort = tag.shortForm.c_str();
    {
        std::lock_guard<std::mutex> lk(g_updMu);
        static std::string held;
        held = g_updJson;
        f.update = held.c_str();
    }
}

// THE ONE SPELLING OF A DOLBY VISION SOURCE. Every surface (page banner,
// INFO card, library facts, device panel) must use this, because "Dolby
// Vision" alone hides the thing that decides what the renderer does:
//
//   Profile 5   IPTPQc2 in the plane, no enhancement layer
//   Profile 7   dual layer; FEL carries an NLQ residual, MEL does not
//   Profile 8   HDR10-compatible base layer, no enhancement layer
//
// LLDV is a TRANSPORT (player-led over HDMI), not a profile, so the capture
// path keeps its own spelling ("Dolby Vision LLDV") — the HDMI wire does not
// carry a profile and we must not invent one.
static std::string dv_display_name(int profile, bool elBound, bool residual) {
    switch (profile) {
        case 5: return "Dolby Vision Profile 5";
        case 7:
            return elBound ? (residual ? "Dolby Vision Profile 7 FEL"
                                       : "Dolby Vision Profile 7 MEL")
                           : "Dolby Vision Profile 7";
        case 8: return "Dolby Vision Profile 8";
        default: break;
    }
    // No profile from ffprobe: say only what the renderer can prove.
    return elBound ? (residual ? "Dolby Vision FEL" : "Dolby Vision MEL")
                   : "Dolby Vision";
}

static std::string human_primaries(const std::string &p);
static std::string human_transfer(const std::string &t);

static bool read_player_signal(MpvIpc &ipc, SignalInfo *out) {
    std::string text;
    if (!ipc.expand_text(
            "${video-params/w:}|${video-params/h:}|"
            "${video-params/hw-pixelformat:}|${video-params/pixelformat:}|"
            "${video-params/primaries:}|${video-params/colormatrix:}|"
            "${video-params/gamma:}|${video-params/colorlevels:}|"
            "${container-fps:}|${file-format:}|${video-format:}|${path:}",
            &text))
        return false;
    std::vector<std::string> part;
    size_t at = 0, end;
    while ((end = text.find('|', at)) != std::string::npos) {
        part.push_back(text.substr(at, end - at));
        at = end + 1;
    }
    part.push_back(text.substr(at));
    if (part.size() != 12) {
        fprintf(stderr, "shell: invalid source signal metadata expansion\n");
        return false;
    }
    SignalInfo s;
    s.width = atoi(part[0].c_str()); s.height = atoi(part[1].c_str());
    signal_pixel_format(s, part[2].empty() ? part[3] : part[2]);
    if (!part[4].empty()) s.primaries = human_primaries(part[4]);
    s.matrix = part[5] == "bt.2020-ncl" ? "BT.2020 NCL" :
               part[5] == "bt.709" ? "BT.709" : part[5];
    if (!part[6].empty()) s.transfer = human_transfer(part[6]);
    s.hdr = part[6] == "pq" ? "HDR10" :
            part[6] == "hlg" ? "HLG" : part[6].empty() ? "" : "SDR";
    s.range = part[7];
    s.frameRate = atof(part[8].c_str());
    s.container = part[9] == "disc" ? "BDMV" :
                  part[9].find("matroska") != std::string::npos ? "Matroska" :
                  part[9].find("mp4") != std::string::npos ? "MP4 / MOV" :
                  part[9];
    s.codec = part[10] == "hevc" ? "HEVC" : part[10];
    s.transport = part[11].compare(0, 5, "bd://") == 0 ? "Blu-ray" :
                  part[11].find("://") != std::string::npos ? "Network" : "File";
    *out = s;
    return true;
}

static void publishPlayer(ShellCtx &ctx, MpvIpc &ipc, bool alive, int outW,
                          int outH) {
    HttpApi::Facts f;
    int outputGamut = -1;
    f.mode = "Player";
    f.url = "";
    f.outW = outW;
    f.outH = outH;
    facts_output_now(f, outW, outH);
    if (ctx.playerFile) f.file = ctx.playerFile;
    if (!alive) {
        f.note = "no file";
        fillHardware(f);
        ctx.http.setFacts(f);
        return;
    }
    double v = 0;
    if (ipc.get_number("estimated-vf-fps", &v)) f.fps = v;
    else if (ipc.get_number("container-fps", &v)) f.fps = v;
    f.inputFps = f.fps;
    // One expansion per second, not a blocking property request per column.
    if (now_ms() - ctx.playerSignalAt >= 1000.0) {
        ctx.playerSignalAt = now_ms();
        static bool warned = false;
        if (!read_player_signal(ipc, &ctx.playerSignal)) {
            ctx.playerSignal = SignalInfo();
            if (!warned) fprintf(stderr, "shell: source signal metadata unavailable\n");
            warned = true;
        } else {
            warned = false;
        }
    }
    f.sourceSignal = ctx.playerSignal;
    if (ctx.dvProfile > 0)
        f.sourceSignal.hdr = signal_dv_name(ctx.dvProfile, false, false);
    if (ipc.get_number("audio-delay", &v)) f.audioDelay = v * 1000.0;   // ms
    // Keep the requested mode in the router; the output format is a separate
    // fact and may temporarily differ while mpv reopens the audio device.
    {
        std::string fmt;
        if (ipc.get_string("audio-out-params/format", &fmt))
            f.audioMode = fmt.compare(0, 6, "spdif-") == 0 ? 1 : 0;
        else
            f.audioMode = -1;
        f.note = ctx.getAudioNote();
    }
    if (ipc.get_number("estimated-frame-number", &v)) f.frames = (long long)v;
    if (ipc.get_number("frame-drop-count", &v)) f.drops = (long long)v;
    // WHAT GOES OUT TO THE SINK — the user is choosing this, so the label must
    // describe the output, not the file. In PCM the sink is fed decoded audio
    // whatever the file holds; in Bitstream it is fed the file's codec, and only
    // then is the codec name the right label. f.audioMode is already "what the
    // output actually accepted", so a refused bitstream reads PCM, not Atmos.
    {
        static char audioOut[64];
        const std::string brand =
            g_audioMeta.empty() ? std::string() : g_audioMeta[0].name;
        if (f.audioMode < 0) {
            snprintf(audioOut, sizeof audioOut, "Audio unavailable");
        } else if (f.audioMode == 1 && !brand.empty()) {
            snprintf(audioOut, sizeof audioOut, "%s", brand.c_str());
        } else {
            double ch = 0.0;
            ipc.get_number("audio-out-params/channel-count", &ch);
            const int n = (int)(ch + 0.5);
            if (n >= 6) snprintf(audioOut, sizeof audioOut, "PCM %d.%d", n - 1, 1);
            else if (n > 0) snprintf(audioOut, sizeof audioOut, "PCM %d.0", n);
            else snprintf(audioOut, sizeof audioOut, "PCM");
        }
        f.audioOut = audioOut;
    }
    // Transport: the page's seek bar, play/pause and chapter strip read these.
    {
        std::string s;
        if (ipc.get_string("pause", &s))
            f.paused = (s == "yes" || s == "true") ? 1 : 0;
        if (ipc.get_number("time-pos", &v)) f.timePos = v;
        if (ipc.get_number("duration", &v)) f.duration = v;
        int ch = -1, n = 0;
        if (ipc.get_number("chapter", &v)) ch = (int)v;
        if (ipc.get_number("chapter-list/count", &v)) n = (int)v;
        f.chapter = ch;
        f.chapterCount = n;
        if (ch >= 0) {
            char prop[64];
            snprintf(prop, sizeof prop, "chapter-list/%d/title", ch);
            if (ipc.get_string(prop, &s))
                snprintf(f.chapterTitle, sizeof f.chapterTitle, "%s",
                         s.c_str());
        }
    }
    // What the file is: DV, HDR10 or SDR.
    //
    // DV is NOT detectable from mpv here: this build has no
    // video-params/dolby-vision-profile at all ("property not found"), so the
    // old check never fired and every DV title fell through to HDR10 on
    // gamma=pq. The renderer knows — it composes the RPU — and publishes that in
    // ZION_FACTS. gamma still classifies everything else, and the two panels
    // (the facts rail and the device line) both read this one field.
    {
        std::string gamma;
        ipc.get_string("video-params/gamma", &gamma);
        ZionFacts zf;
        // A static buffer: Facts holds a `const char *`, and the label is built
        // from what the renderer is composing. mpv cannot supply the profile
        // here — current-tracks/video/dolby-vision-profile is `unavailable` on
        // this decode path — but the renderer knows whether the enhancement
        // layer is bound and whether it carries a residual, which is exactly
        // the distinction between a full and a minimal enhancement layer.
        static char sigBuf[64];
        if (readZionFacts(&zf)) {
            outputGamut = zf.outGamut;
            if (zf.dovi) {
                // PROFILE FROM THE FILE, LAYER FROM THE RENDERER: ffprobe says
                // 5/7/8 (captured at launch), and only the renderer knows
                // whether the enhancement layer is bound and carries a residual
                // — which is the FEL/MEL split inside Profile 7.
                const std::string name = dv_display_name(
                    ctx.dvProfile, zf.dvEl != 0, zf.dvNlq != 0);
                snprintf(sigBuf, sizeof sigBuf, "%s", name.c_str());
                f.signal = sigBuf;
                f.sourceSignal.hdr = signal_dv_name(
                    ctx.dvProfile, zf.dvEl != 0, zf.dvNlq != 0);
            }
            if (!zf.dovi && ctx.sourceHdr10Plus) {
                f.sourceSignal.hdr = "HDR10+";
                f.signal = "HDR10+";
            }
            if (ctx.sourceHdr10Plus)
                f.sourceSignal.note = "HDR10+ registered metadata detected. "
                    "The renderer tone-maps the PQ base; HDR10+ dynamic "
                    "metadata is not applied.";
            else if (f.sourceSignal.hdr == "HDR10")
                f.sourceSignal.note = ctx.sourceHdrProbeOk ?
                    "No HDR10+ metadata in the initial header sample; "
                    "not an entire-title certification." :
                    "PQ base detected; HDR10+ dynamic metadata is unconfirmed.";
            // The warp state is the renderer's, not the router's: the row can
            // ask for NLS while the bar detector has not armed, and then
            // nothing is being warped. Report what is running — and the same
            // for the rect and the grade, which the Device panel shows.
            f.nlsOn = zf.nls;
            f.barsArmed = zf.armed;
            for (int i = 0; i < 4; i++) f.active[i] = zf.active[i];
            for (int i = 0; i < 2; i++) f.nlsRatio[i] = zf.ratio[i];
            for (int i = 0; i < 4; i++) f.grade[i] = zf.grade[i];
            f.gradeOn = zf.gradeOn;
            f.gpuMs = zf.gpuMs;
            f.gpuWorkMs = zf.gpuWorkMs;
            // The rows mirror the RUNNING pipeline. Skip for 1.5 s after a set:
            // the VO polls the control file at 5 Hz, so until it has applied
            // the change the facts still describe the old state and would stamp
            // it back over the row the user just moved.
            if (now_ms() - ctx.liveSetAt > 1500.0) {
                if (!ctx.router.policy_locked("postfx.deband", nullptr))
                    ctx.router.set_silent("postfx.deband", zf.deband ? 1 : 0);
                if (!ctx.router.policy_locked("postfx.mc", nullptr))
                    ctx.router.set_silent("postfx.mc", zf.mc ? 1 : 0);
                ctx.router.set_silent("hdr.toneMap", zf.tone ? 1 : 0);
                ctx.router.set_silent("zion.mmrLut", zf.mmrLut);
                ctx.router.set_silent("out.dither10", zf.dither10 ? 1 : 0);
                ctx.router.set_silent("zion.enabled", zf.gradeOn ? 1 : 0);
                // Deliberately NOT syncing zion.toneMode: it is the user's
                // mode choice (Auto/Manual/Off), and stamping it from the
                // grade state destroyed Auto whenever grade was toggled off.
                // The Mode row stays where the user put it; the Enable row
                // and the live pipeline say what is actually running.
            }
            // The pipeline, in the order it runs. A flag that is off is simply
            // absent from the line, so what the Device panel shows IS what is
            // active: no setting, no row text.
            static char pipeBuf[192];
            int at = 0;
            at += snprintf(pipeBuf + at, sizeof pipeBuf - at, "%d-bit out",
                           zf.pipe[2] > 0 ? zf.pipe[2] : 8);
            const struct {
                int on;
                const char *name;
            } stages[] = {
                {zf.pipe[0], "zero-copy"}, {zf.pipe[1], "kms presenter"},
                {zf.pipe[3], "tone map"},   {zf.pipe[4], "AUTO ML grade"},
                {zf.pipe[5], "DV FEL"},     {zf.pipe[6], "NLS fused"},
                {zf.pipe[7], "deband"},     {zf.pipe[8], "dither"},
                {zf.pipe[9], "micro-contrast"},
            };
            for (const auto &s : stages)
                if (s.on && at < (int)sizeof pipeBuf)
                    at += snprintf(pipeBuf + at, sizeof pipeBuf - at, " · %s",
                                   s.name);
            f.pipeline = pipeBuf;
            for (int i = 0; i < 10; i++) f.pipe[i] = zf.pipe[i];
            // The Device panel's DITHER row is the "10-bit dither" setting; the
            // VO's pipe[8] (post.ditherOn) is the DEBAND pass's grain dither,
            // a different thing. The status file carries dither10 explicitly.
            f.pipe[8] = zf.dither10 ? 1 : 0;
        }
        if (!f.signal || !f.signal[0]) {
            if (gamma == "pq") f.signal = "HDR10";
            else if (gamma == "hlg") f.signal = "HLG";
            else f.signal = "SDR";
        }
    }

    // The disc's stream languages, read once per file (a playlist parse, not
    // something to do ten times a second).
    static std::string langFile;
    static std::vector<std::string> pgLangs, audioLangs;
    if (ctx.playerFile && langFile != ctx.playerFile) {
        langFile = ctx.playerFile ? ctx.playerFile : "";
        pgLangs.clear();
        audioLangs.clear();
        uq::bdmv_languages(ctx.playerFile, &pgLangs, &audioLangs);
    }

    static PlayerState ps;
    ps.audioCount = ps.subCount = 0;
    ps.labelNext = 0;
    ctx.subSelected = false;
    ctx.subBitmap = true;
    double count = 0;
    int nAudio = 0, nSub = 0;
    // The playlist describes STREAMS (one entry per pid), while mpv shows
    // TRACKS: a TrueHD track and its AC3 core are two tracks on one pid. The
    // language list therefore lines up with the unique pids, in order.
    std::vector<int> audioPids;
    if (ipc.get_number("track-list/count", &count)) {
        const int n = (int)count;
        for (int i = 0; i < n && i < 64; i++) {
            char prop[96];
            std::string type;
            snprintf(prop, sizeof prop, "track-list/%d/type", i);
            if (!ipc.get_string(prop, &type)) continue;
            if (type == "audio") {
                nAudio++;
                double src = 0;
                snprintf(prop, sizeof prop, "track-list/%d/src-id", i);
                if (ipc.get_number(prop, &src)) {
                    const int pid = (int)src;
                    bool seen = false;
                    for (int p : audioPids)
                        if (p == pid) seen = true;
                    if (!seen) audioPids.push_back(pid);
                }
            } else if (type == "sub") {
                nSub++;
            }
        }
        // The language list is only usable when it describes exactly what mpv
        // is showing; a short list would mislabel every stream after the gap.
        const bool audioLangsOk = audioLangs.size() == audioPids.size();
        const bool pgLangsOk = pgLangs.size() == (size_t)nSub;
        for (int i = 0; i < n && i < 64; i++) {
            char prop[96];
            std::string type;
            snprintf(prop, sizeof prop, "track-list/%d/type", i);
            if (!ipc.get_string(prop, &type)) continue;
            if (strcmp(type.c_str(), "audio") && strcmp(type.c_str(), "sub"))
                continue;
            double id = 0;
            snprintf(prop, sizeof prop, "track-list/%d/id", i);
            if (!ipc.get_number(prop, &id)) continue;
            // `selected` is a JSON bool: as a number it would read 0 for
            // "true" and every track would look unselected.
            std::string selStr;
            snprintf(prop, sizeof prop, "track-list/%d/selected", i);
            ipc.get_string(prop, &selStr);
            const double sel = (selStr == "true") ? 1.0 : 0.0;
            char label[64];
            // Language lists are in STN order, which is the order the tracks
            // arrive in — the nth audio/sub track is the nth declared stream.
            const bool isAudio = (type == "audio");
            const std::vector<std::string> *langs =
                isAudio ? (audioLangsOk ? &audioLangs : nullptr)
                        : (pgLangsOk ? &pgLangs : nullptr);
            int langIndex = ps.subCount;
            if (isAudio) {
                // Position of this track's pid among the unique audio pids.
                double src = 0;
                snprintf(prop, sizeof prop, "track-list/%d/src-id", i);
                if (ipc.get_number(prop, &src)) {
                    for (size_t k = 0; k < audioPids.size(); k++)
                        if (audioPids[k] == (int)src) langIndex = (int)k;
                }
            }
            buildTrackLabel(ipc, i, type.c_str(), langs, langIndex,
                            isAudio ? ps.audioCount : ps.subCount, label,
                            sizeof label);
            HttpApi::Facts::Track &t =
                (type == "audio") ? ps.audio[ps.audioCount < 16 ? ps.audioCount : 15]
                                  : ps.subs[ps.subCount < 16 ? ps.subCount : 15];
            if ((type == "audio" && ps.audioCount >= 16) ||
                (type != "audio" && ps.subCount >= 16))
                continue;
            t.id = (int)id;
            t.label = ps.label(label);
            t.selected = sel != 0 ? 1 : 0;
            if (type == "audio") {
                ps.audioCount++;
                if (sel != 0) ctx.router.set_silent("pb.audioTrack", id);
            } else {
                ps.subCount++;
                if (sel != 0) {
                    ctx.router.set_silent("pb.subTrack", id);
                    ctx.subSelected = true;
                    // A different track authors its captions somewhere else, so
                    // what was learned about the previous one is worthless —
                    // and sub-pos is a SHIFT, not a position: start it from the
                    // neutral 100 so the model and the player agree again.
                    if (ctx.subTrackId != (int)id) {
                        ctx.subTrackId = (int)id;
                        ctx.subAuthored = -1;
                        ctx.subFrameGate = 0;
                        if (ipc.set_number("sub-pos", 100.0)) ctx.subPos = 100.0;
                        fprintf(stderr,
                                "shell: subtitle track %d selected, sub-pos "
                                "back to 100\n", (int)id);
                    }
                    // Which codec decides how sub-pos moves the block (see
                    // sub_place.h). buildTrackLabel reads the same property
                    // again; one scalar read is cheaper than plumbing it back.
                    std::string subCodec;
                    snprintf(prop, sizeof prop, "track-list/%d/codec", i);
                    if (ipc.get_string(prop, &subCodec))
                        ctx.subBitmap = is_bitmap_sub(subCodec);
                }
            }
        }
    }
    for (int i = 0; i < ps.audioCount; i++) f.audio[i] = ps.audio[i];
    for (int i = 0; i < ps.subCount; i++) f.subs[i] = ps.subs[i];
    f.audioCount = ps.audioCount;
    f.subCount = ps.subCount;
    fillHardware(f);
    renderer_signal(f, ctx.router, outputGamut);
    ctx.http.setFacts(f);
    ctx.router.set_silent("pb.audioDelay", f.audioDelay);
    // Last, so it sees this cycle's selected track: the placement rule needs to
    // know whether NLS is warping and where the block is (both from the VO).
    applySubPlacement(ctx);
}

// The VO polls a control file at 5 Hz (ZION_CTL, default /tmp/zion_ctl); this
// is the only channel into a running player. The page toggles several settings,
// so the file carries the WHOLE live state: writing one key per call erased the
// others, which is why a second toggle could undo the first. Rewritten via
// rename so a poll never sees a partial file.
struct CtlEntry {
    const char *key;
    // double, not int: the chroma tuner's four dials are real-valued (1.20,
    // 1.35, 0.55, 0.95). The VO reads integer keys with %d, which stops at the
    // '.', so writing every value with %g leaves those parsers unchanged.
    double value;
};
static std::vector<CtlEntry> g_ctl;
static std::mutex g_ctlMu;

static const char *ctl_path() {
    static const char *path = nullptr;
    if (!path) {
        const char *env = getenv("SH_ZION_CTL");
        // tmpfs: the VO polls this file and the shell rewrites it through
        // tmp+rename on every live change; on ext4 the rename forces writeback
        // (see the status-file note in the player launch).
        path = (env && *env) ? env : "/dev/shm/zion_ctl";
    }
    return path;
}

// Round to nearest, symmetric about zero. The old `(int)(v + 0.5)` truncates
// toward zero, so a rail value of -2 became -1 — every negative trim was off
// by one step on the way into the player.
static int ctl_round(double v) {
    return (int)(v >= 0.0 ? v + 0.5 : v - 0.5);
}

static bool ctl_set(const char *key, double value) {
    std::lock_guard<std::mutex> lk(g_ctlMu);
    auto it = std::find_if(g_ctl.begin(), g_ctl.end(),
                          [key](const CtlEntry &e) { return !strcmp(e.key, key); });
    if (it == g_ctl.end()) {
        g_ctl.push_back({key, value});
    } else {
        it->value = value;
    }
    const char *path = ctl_path();
    char tmp[160];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) {
        fprintf(stderr, "shell: cannot write controls %s: %s\n", tmp, strerror(errno));
        return false;
    }
    bool ok = true;
    for (const auto &entry : g_ctl)
        if (fprintf(f, "%s %g\n", entry.key, entry.value) < 0) ok = false;
    if (fclose(f) != 0) ok = false;
    if (!ok || rename(tmp, path) != 0) {
        fprintf(stderr, "shell: cannot save controls %s: %s\n", path, strerror(errno));
        return false;
    }
    return true;
}

// No shell-side wake is needed: the VO watches its control file and calls
// vo_redraw() itself (so a live setting applies while paused). Kept as the
// one place the hook branches acknowledge that, rather than a seek workaround.
static void wake_vo_if_paused(ShellCtx *c) { (void)c; }

// A DEBUG passthrough is an A/B instrument, never a way to lose the grade. The
// row persists in the store, so an operator who left "Tone curve passthrough"
// on got a picture whose grade was computed and thrown away while "Enable ML
// grade" read ON — and the toggle appeared to snap back, because the VO
// reported the grade as bypassed. Asking for a grade clears the bypass.
static void clear_grade_bypass(ShellCtx *c) {
    if (c->router.get("zion.debugCopyShaders") <= 0.5) return;
    c->router.set("zion.debugCopyShaders", 0);
    ctl_set("gradepass", 0);
    fprintf(stderr,
            "shell: grade wanted -> debug tone-curve passthrough cleared\n");
}

static const char *player_detail_control(const char *key) {
    static const struct { const char *key; const char *control; } details[] = {
        {"zion.gamma", "gamma"}, {"zion.highlight", "highlight"},
        {"zion.shadowToe", "toe"},
        {"postfx.debandThresh", "debthresh"}, {"postfx.debandRange", "debrange"},
        {"postfx.debandGrain", "debgrain"}, {"postfx.debandIter", "debiter"},
        {"geo.nlsAxis", "nlsaxis"}, {"geo.nlsStrength", "nlsstrength"},
        {"geo.nlsCenter", "nlscenter"}, {"geo.nlsCurve", "nlscurve"},
        {"geo.nlsSplit", "nlssplit"}, {"geo.nlsMax", "nlsmax"},
        {"geo.nlsBars", "nlsbars"}, {"geo.nlsCropX", "nlscropx"},
        {"geo.nlsCropY", "nlscropy"},
    };
    for (const auto &setting : details)
        if (!strcmp(key, setting.key)) return setting.control;
    return nullptr;
}

// The shell's path into the player child: Playback rows are mpv properties.
static bool playerHook(void *ctxRaw, const char *key, double value) {
    ShellCtx *c = (ShellCtx *)ctxRaw;
    // The hook outlives the child. VP setters hold the renderer lock: trying
    // to reconnect to an exited player here stalls capture for 1.5 seconds.
    if (!c->playerAlive.load()) return true;
    if (!strcmp(key, "hdr.toneMapCurve")) return value == 7;
    // TV episode chaining: the shell reads it when an episode ends. Stored,
    // nothing live to do — accepted so the row never reads "not wired".
    if (!strcmp(key, "pb.prefAutoNextEpisode")) return true;
    if (!strcmp(key, "out.showStats")) {
        c->playerInfoReq.store(value > 0.5 ? 1 : 0);
        return true;
    }
    if (const char *control = player_detail_control(key)) {
        const bool ok = ctl_set(control, value);
        c->liveSetAt = now_ms();
        wake_vo_if_paused(c);
        return ok;
    }
    // The publish loop reconnects too, but a web request may arrive first:
    // one quick attempt here keeps a transient drop from reporting "not wired".
    if (!c->ipc.ok()) c->ipc.open(c->sockPath, 1500);
    if (!c->ipc.ok()) {
        if (!strcmp(key, "audio.mode") && c->playerAlive.load()) {
            c->setAudioNote("player audio control is unavailable");
            fprintf(stderr, "shell: player IPC unavailable for audio switch\n");
            return false;
        }
        return true;       // stored for the next file
    }
    if (!strcmp(key, "pb.audioTrack")) {
        c->userAudioPick.store(true);
        c->audioStuckChecks = 0;
        c->audioRescueStage = 0;                // a fresh attempt, stages reset
        // A RESCUE MUST NOT BE PERMANENT FOR THE FILE. If an earlier track left
        // the chain decoded (audio-spdif cleared), selecting another track would
        // keep decoding it — the user had to toggle PCM->Bitstream to get
        // DTS-HD back. Re-apply what the sink can take, every selection, unless
        // the user's mode says PCM.
        if (c->router.get("audio.mode") > 0.5) {
            const std::string list = spdif_list(c->sinkFormats);
            c->ipc.set_string("audio-spdif", list.c_str());
        }
        char v[32];
        snprintf(v, sizeof v, "%d", (int)value);
        const bool ok = c->ipc.set_string("aid", v);
        // Switching the audio stream leaves the new decoder waiting for a
        // sync point the demuxer has ALREADY passed: the reader runs ahead of
        // playback by the forward cache, and the packets it read for the
        // previously unselected stream are not available at the playback
        // position. Sound then stays silent until playback catches up (~10 s
        // on a 4K file). A zero-distance exact seek re-primes the chain at the
        // current position in ~0.3 s and moves nothing. It must be DEFERRED:
        // sent immediately, the audio chain's own reinit swallows it. ao-reload
        // does not help; audio-reload does not exist in this mpv.
        c->audioSeekAt = now_ms() + 500.0;
        return ok;
    }
    if (!strcmp(key, "pb.subTrack")) {
        char v[32];
        if (value <= 0) snprintf(v, sizeof v, "no");
        else snprintf(v, sizeof v, "%d", (int)value);
        return c->ipc.set_string("sid", v);
    }
    // Playback preferences, applied live: re-run mpv's track selection with the
    // new language. Audio goes through aid=auto, which is also a track switch,
    // so it needs the same deferred re-prime as pb.audioTrack.
    if (!strcmp(key, "pb.prefAudioLang")) {
        const int al = (int)value;
        c->ipc.set_string("alang",
                          (al > 0 && al < kLangCount) ? kLangCodes[al] : "");
        // mpv treats auto -> auto as a no-op, so force a transition; otherwise
        // the new language preference never reaches the selected track.
        c->ipc.set_string("aid", "no");
        const bool ok = c->ipc.set_string("aid", "auto");
        c->audioSeekAt = now_ms() + 500.0;
        return ok;
    }
    if (!strcmp(key, "pb.prefSubs") || !strcmp(key, "pb.prefSubLang")) {
        const int mode = (int)c->router.get("pb.prefSubs");   // 0 auto 1 on 2 off
        const int sl = (int)c->router.get("pb.prefSubLang");
        const bool haveLang = sl > 0 && sl < kLangCount;
        if (mode == 2) return c->ipc.set_string("sid", "no");
        // Default "yes": on mpv 0.42 setting "no" SUPPRESSES same-language
        // subtitles, so "Always" must leave this at yes (see the launch path).
        c->ipc.set_string("subs-with-matching-audio", "yes");
        c->ipc.set_string("subs-fallback", mode == 1 ? "yes" : "default");
        c->ipc.set_string("slang",
                          haveLang ? kLangCodes[sl] : (mode == 1 ? "*" : ""));
        // Same auto -> auto no-op: force the subtitle selection to re-run.
        c->ipc.set_string("sid", "no");
        return c->ipc.set_string("sid", "auto");
    }
    // The row is MILLISECONDS (UI-SPEC 5.2, -500…+500); mpv wants seconds.
    if (!strcmp(key, "pb.audioDelay"))
        return c->ipc.set_number("audio-delay", value / 1000.0);
    // The renderer's live rows: the VO owns all of these, so they go through
    // its control file. Each one changes the PICTURE within one poll.
    if (!strcmp(key, "geo.nls")) {
        const bool ok = ctl_set("nls", value > 0.5 ? 1 : 0);
        c->liveSetAt = now_ms();
        wake_vo_if_paused(c);
        return ok;
    }
    if (!strcmp(key, "postfx.deband")) {
        ctl_set("deband", value > 0.5 ? 1 : 0);
        c->liveSetAt = now_ms();
        wake_vo_if_paused(c);
        return true;
    }
    if (!strcmp(key, "postfx.mc")) {
        // The cheap micro-contrast fused into deband (MPC-BE's own). The full
        // 9-tap pass is a different row (zion.contrast) and stays gated.
        ctl_set("mc", value > 0.5 ? 1 : 0);
        c->liveSetAt = now_ms();
        wake_vo_if_paused(c);
        return true;
    }
    if (!strcmp(key, "hdr.toneMap")) {
        ctl_set("tone", value > 0.5 ? 1 : 0);
        c->liveSetAt = now_ms();
        wake_vo_if_paused(c);
        return true;
    }
    if (!strcmp(key, "zion.enabled")) {
        const bool on = value > 0.5;
        ctl_set("grade", on ? 1 : 0);
        if (!on) ctl_set("auto", 0);
        else ctl_set("auto", c->router.get("zion.toneMode") > 1.5 ? 1 : 0);
        if (on) clear_grade_bypass(c);
        c->liveSetAt = now_ms();
        wake_vo_if_paused(c);
        return true;
    }
    if (!strcmp(key, "out.dither10")) {
        ctl_set("dith10", value > 0.5 ? 1 : 0);
        c->liveSetAt = now_ms();
        wake_vo_if_paused(c);
        return true;
    }
    if (!strcmp(key, "zion.mmrLut")) {
        // Live DV MMR reshape grid: 0 exact, 64/96/128 LUT. The VO recreates
        // the atlas; the row mirrors the value the renderer reports back.
        ctl_set("mmr", ctl_round(value));
        c->liveSetAt = now_ms();
        wake_vo_if_paused(c);
        return true;
    }
    // TONE MAPPING trims and the CHROMA tuner: the user's own axis, applied
    // after the automatic grade. The VO owns them; every one changes the
    // picture within a poll.
    if (!strcmp(key, "hdr.exposureTrim")) {
        ctl_set("exp", ctl_round(value));
        c->liveSetAt = now_ms();
        wake_vo_if_paused(c);
        return true;
    }
    // SDR DISPLAY NITS. This is the display white the curve maps against
    // (m = nits / sdrNits): a HIGHER value makes the rendered picture darker,
    // and the ceiling fallback is 4.8 x sdrNits. It reaches the VO's renderer
    // through the control file; without the hook the slider only moved the
    // Home/VP renderer and the playing picture never changed.
    if (!strcmp(key, "hdr.sdrNits")) {
        ctl_set("nits", value);
        c->liveSetAt = now_ms();
        wake_vo_if_paused(c);
        return true;
    }
    if (!strcmp(key, "hdr.shadowLift")) {
        ctl_set("shadow", ctl_round(value));
        c->liveSetAt = now_ms();
        wake_vo_if_paused(c);
        return true;
    }
    if (!strcmp(key, "hdr.punch")) {
        ctl_set("punch", ctl_round(value));
        c->liveSetAt = now_ms();
        wake_vo_if_paused(c);
        return true;
    }
    if (!strcmp(key, "hdr.hiDesat")) {
        ctl_set("hidesat", value);
        c->liveSetAt = now_ms();
        wake_vo_if_paused(c);
        return true;
    }
    if (!strcmp(key, "hdr.gamutCap")) {
        // The 709 capacity target the chain and the LUT bake actually use.
        // 1.0 = no mapping; below it compresses out-of-triangle colour.
        ctl_set("gamut", value);
        c->liveSetAt = now_ms();
        wake_vo_if_paused(c);
        return true;
    }
    if (!strcmp(key, "hdr.outputGamut")) {
        // 0 = BT.709, 1 = BT.2020, 2 = DCI-P3 (D65), 3 = follow source.
        // The VO switches the converter matrix, the 709 capacity gate and the
        // connector Colorspace together.
        ctl_set("gout", ctl_round(value));
        c->liveSetAt = now_ms();
        wake_vo_if_paused(c);
        return true;
    }
    // DISPLAY TARGET (Windows hdr.transfer / hdr.blackNits). The VO cannot be
    // rebuilt here to call zion_render_set_display(), so libzion_render reads
    // these two keys from this same control file (ZION_CTL_DISPLAY, set for
    // the player child only).
    if (!strcmp(key, "hdr.transfer")) {
        ctl_set("disptransfer", ctl_round(value));
        c->liveSetAt = now_ms();
        wake_vo_if_paused(c);
        return true;
    }
    if (!strcmp(key, "hdr.blackNits")) {
        ctl_set("dispblack", value);
        c->liveSetAt = now_ms();
        wake_vo_if_paused(c);
        return true;
    }
    if (!strcmp(key, "zion.chromaMode")) {
        // Windows: Default (0) and Manual (1) both run the tuner; Off (2) is
        // the master gate. The four dials are separate rows.
        ctl_set("chroma", (int)(value + 0.5) == 2 ? 0 : 1);
        c->liveSetAt = now_ms();
        wake_vo_if_paused(c);
        return true;
    }
    if (!strcmp(key, "zion.chN")) {
        ctl_set("cneutral", value);
        c->liveSetAt = now_ms();
        wake_vo_if_paused(c);
        return true;
    }
    if (!strcmp(key, "zion.chF")) {
        ctl_set("cfire", value);
        c->liveSetAt = now_ms();
        wake_vo_if_paused(c);
        return true;
    }
    if (!strcmp(key, "zion.chromaKnee")) {
        ctl_set("cknee", value);
        c->liveSetAt = now_ms();
        wake_vo_if_paused(c);
        return true;
    }
    if (!strcmp(key, "zion.skin")) {
        ctl_set("cskin", value);
        c->liveSetAt = now_ms();
        wake_vo_if_paused(c);
        return true;
    }
    if (!strcmp(key, "zion.gradeLut")) {
        ctl_set("glut", (int)(value + 0.5));
        c->liveSetAt = now_ms();
        wake_vo_if_paused(c);
        return true;
    }
    if (!strcmp(key, "zion.toneMode")) {
        // Auto (2) = model curve + grade; Manual (1) = the dials; Off (0) =
        // no grade. The VO needs both facts: `auto` and `grade`, and the
        // enable row still gates the whole thing.
        const int m = (int)(value + 0.5);
        const bool enabled = c->router.get("zion.enabled") > 0.5;
        ctl_set("auto", (enabled && m == 2) ? 1 : 0);
        ctl_set("grade", (enabled && m != 0) ? 1 : 0);
        if (enabled && m != 0) clear_grade_bypass(c);
        c->liveSetAt = now_ms();
        wake_vo_if_paused(c);
        return true;
    }
    if (!strcmp(key, "audio.mode")) {
        // Bitstream sends the encoded stream to the sink; PCM decodes first.
        // The AO only picks the new format up when it re-opens, so reload it —
        // without this the option changes and the sound does not.
        //
        // The LIST comes from the sink's EDID: an AVR that advertises MLP gets
        // TrueHD/Atmos, one that lists only AC-3 gets AC-3, and anything not
        // listed is decoded rather than passed. The kernel side (ELD rules)
        // no longer caps IEC958 streams to the speaker layout, so an 8-channel
        // TrueHD carrier can actually open when the sink advertises it.
        const bool want = value > 0.5;
        // The EDID can appear LATE — an AVR waking up, an HDMI switch settling.
        // The boot-time probe cached "no" for the whole session, so a user who
        // turned the AVR on after boot was refused bitstream all evening.
        // Re-read both directions: the board may have moved from an AVR to
        // an LPCM-only monitor since the previous request.
        c->refreshSinkAudio();
        if (want && !c->sinkBitstream) {
            c->setAudioNote("display decodes LPCM only — bitstream would be noise");
            fprintf(stderr,
                    "shell: bitstream refused: sink decodes LPCM only\n");
            return false;
        }
        const std::string list = spdif_list(c->sinkFormats);
        std::string oldDevice, oldSpdif, oldChannels;
        if (!c->ipc.get_string("audio-device", &oldDevice) ||
            !c->ipc.get_string("audio-spdif", &oldSpdif) ||
            !c->ipc.get_string("audio-channels", &oldChannels)) {
            c->setAudioNote("could not read player audio settings");
            fprintf(stderr, "shell: cannot read audio settings for mode switch\n");
            return false;
        }
        // Never reopen the PCM device while passthrough is still enabled.
        const std::string device = "alsa/" + audio_play_device(want);
        const std::string channels = sink_pcm_layouts(
            c->sinkPcmChannels, getenv("SH_AUDIO_CHANNELS"));
        const bool ok =
            c->ipc.set_string("audio-spdif", "") &&
            c->ipc.set_string("audio-channels", channels.c_str()) &&
            c->ipc.set_string("audio-device", device.c_str()) &&
            (!want || c->ipc.set_string("audio-spdif", list.c_str())) &&
            c->ipc.command("ao-reload");
        if (!ok) {
            const bool restored =
                c->ipc.set_string("audio-spdif", "") &&
                c->ipc.set_string("audio-channels", oldChannels.c_str()) &&
                c->ipc.set_string("audio-device", oldDevice.c_str()) &&
                c->ipc.set_string("audio-spdif", oldSpdif.c_str()) &&
                c->ipc.command("ao-reload");
            c->setAudioNote(restored ? "audio switch failed; previous mode restored"
                                     : "audio switch failed; check player output");
            fprintf(stderr, "shell: audio mode switch failed; restore %s\n",
                    restored ? "succeeded" : "failed");
            return false;
        }
        c->setAudioNote("");
        return true;
    }
    // DEBUG comparison modes (Windows): the raw source signal, and the tone
    // curve with the Zion grade bypassed. Both are meant to be used on a
    // paused frame; the wake above makes that work.
    if (!strcmp(key, "hdr.hdrPass")) {
        ctl_set("srcpass", value > 0.5 ? 1 : 0);
        c->liveSetAt = now_ms();
        wake_vo_if_paused(c);
        return true;
    }
    if (!strcmp(key, "zion.debugCopyShaders")) {
        ctl_set("gradepass", value > 0.5 ? 1 : 0);
        c->liveSetAt = now_ms();
        wake_vo_if_paused(c);
        return true;
    }
    return true;
}

// Ask the HOME loop for a PNG of the dashboard. The frame is this process's
// Cairo surface, so the request is a counter bump consumed by library_screen;
// the file appears at the same path the player's snapshots use, which is what
// /snapshot.png serves. Unlinks first so a stale image cannot pass for a new
// one, then waits for the loop to write it.
static bool snapshotHome(ShellCtx *c, std::string *extra) {
    const char *p = getenv("SH_SNAP_PATH");
    if (!p || !*p) p = "/tmp/zion_snap.png";
    ::unlink(p);
    c->homeSnap.fetch_add(1);
    struct stat st;
    bool ok = false;
    for (int i = 0; i < 60; i++) {          // up to ~3 s, like the player path
        if (stat(p, &st) == 0 && st.st_size > 0) {
            ok = true;
            break;
        }
        usleep(50 * 1000);
    }
    if (!ok) {
        fprintf(stderr, "shell: dashboard snapshot not produced at %s\n", p);
        return false;
    }
    char url[96];
    snprintf(url, sizeof url, "\"url\":\"/snapshot.png?t=%lld\"",
             (long long)time(nullptr));
    extra->assign(url);
    return true;
}

// Ask the player child for a PNG of the current frame. The renderer lives in
// that process, so the request crosses by the control file; the file itself is
// written by the VO after its next draw. Pauses first (the user asked for
// "pause if playing"), unlinks the old file so a stale image cannot be served,
// and wakes the VO with a same-position exact seek.
static bool snapshotNow(ShellCtx *c, std::string *extra) {
    if (!c->ipc.ok()) return false;
    // Freeze first: the frame on screen is the one the user wants. The VO's
    // control-file watcher then redraws the current frame on the snap request,
    // so no seek is involved and the paused picture does not move.
    c->ipc.set_string("pause", "yes");
    usleep(120 * 1000);
    const char *p = getenv("SH_SNAP_PATH");
    if (!p || !*p) p = "/tmp/zion_snap.png";
    ::unlink(p);
    ctl_set("snap", (double)++c->snapSeq);
    struct stat st;
    bool ok = false;
    for (int i = 0; i < 60; i++) {          // up to ~3 s
        if (stat(p, &st) == 0 && st.st_size > 0) {
            ok = true;
            break;
        }
        usleep(50 * 1000);
    }
    if (!ok) {
        fprintf(stderr, "shell: snapshot not produced at %s\n", p);
        return false;
    }
    char url[96];
    snprintf(url, sizeof url, "\"url\":\"/snapshot.png?t=%lld\"",
             (long long)time(nullptr));
    extra->assign(url);
    return true;
}

// The page's /control endpoint: transport plus the snapshot.
static bool controlHook(void *ctxRaw, const char *action, double value,
                        std::string *extra) {
    ShellCtx *c = (ShellCtx *)ctxRaw;
    if (!strcmp(action, "home")) {
        c->modeReq.store(3);
        return true;
    }
    // INFO OSD: REMOVED as a feature. The action is accepted and does nothing,
    // so an old remote/page keeps working without raising a card.
    if (!strcmp(action, "info")) return true;
    // MODE SWITCHING does not need the player's IPC socket: in VP (and with
    // the child not running) that socket does not exist, and the old ordering
    // rejected "mode 1" before ever reaching the branch below.
    if (!strcmp(action, "mode")) {
        // 0 = Video Processor, 1 = Home/library. The player is entered from
        // the library, never from the mode bar.
        c->modeReq.store(value > 0.5 ? 3 : 1);
        return true;
    }
    // The page's Home confirmation. The page shows the warning and only then
    // sends this; the shell closes the player and returns to HOME.
    if (!strcmp(action, "home_confirm")) {
        c->modeReq.store(3);
        return true;
    }
    // Library navigation: queued, consumed by the shell thread.
    if (!strcmp(action, "up") || !strcmp(action, "down") ||
        !strcmp(action, "left") || !strcmp(action, "right") ||
        !strcmp(action, "ok") || !strcmp(action, "back") ||
        !strcmp(action, "home") || !strcmp(action, "info") ||
        !strcmp(action, "hide_item") || !strcmp(action, "unhide_all")) {
        if (!c->screenHome && !c->playerAlive.load()) return false;
        if ((!strcmp(action, "hide_item") || !strcmp(action, "unhide_all")) &&
           !c->screenHome) return false;
        {
            std::lock_guard<std::mutex> lk(c->navMu);
            // The library screen knows what is selected; these are queued like
            // every other key so the UI is only ever touched by its own thread.
            c->navQ.push_back(!strcmp(action, "hide_item") ? "hide"
                             : !strcmp(action, "unhide_all") ? "restore"
                                                             : action);
        }
        return true;
    }
    // SOFTWARE UPDATE: ask the release channel, off the UI thread.
    if (!strcmp(action, "update_check")) {
        update_check_begin();
        return true;
    }
    // REVERT. No signature: both trees were installed by signed updates; this
    // only selects between them. The request file carries the verb.
    if (!strcmp(action, "update_revert")) {
        const char *home = getenv("HOME");
        const std::string dir =
            std::string(home && *home ? home : "/home/pi") + "/.unplugged/run";
        mkdir(dir.c_str(), 0755);
        FILE *rf = fopen((dir + "/update_request").c_str(), "w");
        if (!rf) return false;
        fprintf(rf, "revert\n");
        fclose(rf);
        system("sudo -n systemctl start unplugged-update.service >/dev/null 2>&1");
        return true;
    }
    // APPLY. The root helper does the verification; this process only asks.
    // On success the helper restarts the service and this process is gone.
    if (!strcmp(action, "update_now")) {
        static std::atomic<bool> busy{false};
        if (busy.exchange(true)) return true;
        std::thread([] {
            // A SEPARATE UNIT on purpose: the helper restarts this service to
            // apply the release, and a child of this cgroup would die with it
            // before the health gate. The channel URL comes from
            // /etc/unplugged/update_url / update.conf, one source for both the
            // check and the apply.
            system("sudo -n systemctl start unplugged-update.service >/dev/null 2>&1");
            busy.store(false);      // still here = the helper refused/failed
        }).detach();
        return true;
    }
    if (!strcmp(action, "stop")) {
        // STOP ends the file and goes HOME — the same place Home goes, without
        // the confirmation (stopping is already the explicit request). It used
        // to send the user to the Video Processor instead.
        c->modeReq.store(3);
        return true;
    }
    // The PNG button must work on the DASHBOARD too. There is no player child
    // on HOME, so this used to answer "failed" and leave the previous player
    // frame being served as if it were new. Home owns its own frame; ask it.
    if (!strcmp(action, "snapshot") && c->screenHome)
        return snapshotHome(c, extra);
    if (!strcmp(action, "snapshot") && !c->playerAlive.load()) {
        const char *path = getenv("SH_SNAP_PATH");
        if (!path || !*path) path = "/tmp/zion_snap.png";
        ::unlink(path);
        const int request = ++c->snapSeq;
        c->vpSnapDone.store(0);
        c->vpSnapReq.store(request);
        for (int i = 0; i < 60; ++i) {
            const int done = c->vpSnapDone.load();
            if (done == request) {
                if (extra) *extra = "\"url\":\"/snapshot.png?t=" +
                    std::to_string(request) + "\"";
                return true;
            }
            if (done == -request) return false;
            usleep(50 * 1000);
        }
        int pending = request;
        c->vpSnapReq.compare_exchange_strong(pending, 0);
        fprintf(stderr, "shell: HDMI snapshot timed out\n");
        return false;
    }
    if (!c->ipc.ok()) c->ipc.open(c->sockPath, 1500);
    if (!c->ipc.ok()) return false;
    // TRANSPORT IS FIRE-AND-FORGET. Every one of these used to be a synchronous
    // round-trip through one socket, one mutex and a 12 s read timeout, issued
    // on the request thread: a seek on a 4K file, an audio reopen or a busy
    // demuxer delayed mpv's reply, and every later press waited behind it. The
    // user experiences that as "the remote is stuck". The reply the user cares
    // about is the picture; the page paints its state from /state.
    if (!strcmp(action, "vol")) {
        // mpv's own `add volume N` clamps to 0..max-volume, so no read first.
        return c->ipc.add_async("volume", value);
    }
    if (!strcmp(action, "mute")) {
        // `cycle mute` — the player owns the toggle. No read-back: the page
        // shows the state on its next poll, and the OSD would need the value
        // we are deliberately not waiting for.
        return c->ipc.command_async_args("cycle", {"mute"});
    }
    if (!strcmp(action, "pause") || !strcmp(action, "play")) {
        // ABSOLUTE, not a toggle: a duplicate request is harmless, which is
        // what lets the page coalesce a burst of presses into one command.
        const bool wantPause = !strcmp(action, "play") ? false : value > 0.5;
        if (!c->ipc.set_string_async("pause", wantPause ? "yes" : "no"))
            return false;
        // The frame itself acknowledges the input; the page also gets the
        // APPLIED state so it never has to guess. Both are deterministic
        // because the command is absolute.
        c->ipc.command_async_args("show-text",
                                  {wantPause ? "Pause" : "Play", "1200"});
        if (extra) *extra = wantPause ? "\"paused\":true" : "\"paused\":false";
        return true;
    }
    if (!strcmp(action, "seek")) {
        // Absolute (the seek bar): drop whatever a burst still owed, so the
        // bar is not fought over by a pending relative seek.
        {
            std::lock_guard<std::mutex> lk(c->seekMu);
            c->seekAccum = 0.0;
        }
        c->audioReprimeAt = now_ms();
        c->audioReprimeAfterSeek = true;
        return c->ipc.seek_async(value);
    }
    if (!strcmp(action, "seekrel")) {
        // Accumulate; the player loop turns the burst into ONE absolute seek.
        // Returning here (instead of seeking per press) is what makes five
        // presses mean +25 s rather than +5 s.
        std::lock_guard<std::mutex> lk(c->seekMu);
        c->seekAccum += value;
        c->seekAskedAt = now_ms();
        return true;
    }
    if (!strcmp(action, "chapter")) {
        if (!c->ipc.command_async_args("add", {"chapter",
                                               value >= 0 ? "1" : "-1"}))
            return false;
        c->audioReprimeAt = now_ms();
        c->audioReprimeAfterSeek = true;
        // mpv expands properties in show-text, and it runs these two commands
        // in order, so the line names the chapter we just moved to — no
        // read-back, and more accurate than the old read-modify-write.
        c->ipc.command_async_args("show-text",
                                  {"Chapter ${chapter} / ${chapters}", "1200"});
        return true;
    }
    if (!strcmp(action, "snapshot"))
        return snapshotNow(c, extra);
    return false;
}

// 8-BIT SOURCES MUST NOT TAKE THE ZERO-COPY PATH. The dmabuf import in
// libzion_render is NV15 packed 10-bit — Y at one offset, interleaved chroma at
// another, two bytes per sample. Feeding it an 8-bit NV12 frame reads the luma
// as 10-bit pairs and the chroma out of phase: the picture comes out as
// vertical stripes with purple and green blocks (measured on a 1080p H.264 SDR
// title). Ten-bit sources — every DV/HDR disc — are exactly what that path was
// written for and keep it.
// A PLEX TITLE IS A URL, NOT A FILE. The sync stores
//   plex:<source name>:<Plex part key, without its leading slash>
// so the database key never contains the server's token. This resolves that row
// to a direct-play URL plus the header mpv and ffprobe need. Direct play only:
// the box streams exactly what Plex serves (byte ranges verified on this board:
// 206 with Content-Range), so seeking behaves like a local file.
static bool plex_resolve(const std::string &path, std::string *url,
                         std::string *hdr) {
    if (url) url->clear();
    if (hdr) hdr->clear();
    if (path.rfind("plex:", 0) != 0) return false;
    const size_t colon = path.find(':', 5);
    if (colon == std::string::npos) return false;
    const std::string name = path.substr(5, colon - 5);
    const std::string rest = path.substr(colon + 1);
    if (name.empty() || rest.empty()) return false;
    const char *home = getenv("HOME");
    const std::string conf =
        std::string(home && *home ? home : "/home/pi") +
        "/.unplugged/sources.conf";
    FILE *f = fopen(conf.c_str(), "r");
    if (!f) return false;
    std::string query;
    const std::string prefix = "plex|" + name + "|";
    char line[4096];
    while (fgets(line, sizeof line, f)) {
        const std::string s(line);
        if (s.rfind(prefix, 0) == 0) {
            query = s.substr(prefix.size());
            // The LINE ends with a newline, and the token is the last field: a
            // trailing "\n" in a header makes the request malformed and Plex
            // answers 400 Bad Request. Trim the line terminator here, once.
            while (!query.empty() &&
                   (query.back() == '\n' || query.back() == '\r'))
                query.pop_back();
            break;
        }
    }
    fclose(f);
    if (query.empty()) return false;
    auto param = [&](const char *key) {
        const std::string k = std::string(key) + "=";
        size_t p = 0;
        while (p < query.size()) {
            size_t e = query.find('&', p);
            if (e == std::string::npos) e = query.size();
            if (query.compare(p, k.size(), k) == 0)
                return query.substr(p + k.size(), e - p - k.size());
            p = e + 1;
        }
        return std::string();
    };
    const std::string server = uq::url_decode(param("server"));
    const std::string token = uq::url_decode(param("token"));
    if (server.empty() || token.empty()) return false;
    if (url) *url = "http://" + server + "/" + rest + "?download=1";
    if (hdr) *hdr = "X-Plex-Token: " + token;
    return true;
}

static bool source_is_8bit(const char *file, const char *hdr = nullptr) {
    if (!file || !*file) return false;
    char hb[512] = "";
    if (hdr && *hdr) snprintf(hb, sizeof hb, "-headers \"%s\" ", hdr);
    char cmd[1200];
    snprintf(cmd, sizeof cmd,
             "ffprobe -v error %s-select_streams v:0 -show_entries stream=pix_fmt "
             "-of csv=p=0 '%s' 2>/dev/null", hb, file);
    FILE *p = popen(cmd, "r");
    if (!p) return false;
    char buf[64] = {0};
    const bool got = fgets(buf, sizeof buf, p) != nullptr;
    pclose(p);
    if (!got) return false;
    // 10-bit markers only; "nv12" contains a 12 and is still 8-bit.
    const bool ten = strstr(buf, "10le") || strstr(buf, "10be") ||
                     strstr(buf, "p010") || strstr(buf, "p016") ||
                     strstr(buf, "nv15") || strstr(buf, "y210");
    fprintf(stderr, "shell: source pix_fmt %s -> %s\n", buf,
            ten ? "10-bit (zero-copy)" : "8-bit (P010 copy)");
    return !ten;
}

// The file's Dolby Vision profile (0 = none). P5 keeps IPTPQc2 in the plane,
// so the renderer must compose before it measures the scene for the AUTO grade;
// HDR10/P7/P8 planes are already PQ. ffprobe reads the container header only.
static int probe_dv_profile(const char *file, const char *hdr = nullptr,
                            bool *pqHevc = nullptr) {
    if (pqHevc) *pqHevc = false;
    if (!file || !*file) return 0;
    char hb[512] = "";
    if (hdr && *hdr) snprintf(hb, sizeof hb, "-headers \"%s\" ", hdr);
    char cmd[1200];
    snprintf(cmd, sizeof cmd,
             "/opt/unplugged-sdk/arm64/bin/ffprobe -v error %s-of flat "
             "-show_streams '%s' 2>/dev/null", hb, file);
    FILE *p = popen(cmd, "r");
    if (!p) return 0;
    char line[1024];
    int prof = 0;
    bool hevc = false, pq = false;
    while (fgets(line, sizeof line, p)) {
        if (strstr(line, ".codec_name=\"hevc\"")) hevc = true;
        if (strstr(line, ".color_transfer=\"smpte2084\"")) pq = true;
        const char *k = strstr(line, ".dv_profile=");
        if (!k) continue;
        const char *v = k + 12;
        while (*v == '"' || *v == ' ') v++;
        prof = atoi(v);
        break;
    }
    pclose(p);
    if (pqHevc) *pqHevc = pq && hevc;
    if (prof > 0) fprintf(stderr, "shell: source DV profile %d\n", prof);
    return prof;
}

static bool probe_hdr10plus(const char *file, const char *hdr, bool *known) {
    *known = false;
    const auto quote = [](const char *value) {
        std::string s = "'";
        for (const char *p = value; p && *p; ++p)
            s += *p == '\'' ? "'\\''" : std::string(1, *p);
        return s + "'";
    };
    // Packet-copy only: do not decode a second 4K stream. Run before playback,
    // never from the facts poll or while the title owns the decoder/display.
    const std::string command =
        "timeout 8s /opt/unplugged-sdk/arm64/bin/ffmpeg -nostdin -v error " +
        (hdr && *hdr ? "-headers " + quote(hdr) + " " : "") +
        "-i " + quote(file) + " -map 0:v:0 -c:v copy -frames:v 64 "
        "-bsf:v 'filter_units=pass_types=39|40' -f hevc - "
        "2>/dev/shm/unplugged-hdr-probe.log";
    FILE *p = popen(command.c_str(), "r");
    if (!p) {
        perror("shell: HDR10+ header probe");
        return false;
    }
    std::vector<uint8_t> data;
    uint8_t block[4096];
    size_t n;
    while ((n = fread(block, 1, sizeof block, p)) > 0) {
        data.insert(data.end(), block, block + n);
        if (data.size() >= 2 * 1024 * 1024) break;
    }
    const bool readError = ferror(p) != 0;
    const int status = pclose(p);
    *known = !readError && status == 0 && data.size() < 2 * 1024 * 1024;
    const bool found = hevc_hdr10plus_sei(data);
    if (!*known)
        fprintf(stderr, "shell: HDR10+ header probe incomplete (status %d); "
                "details in /dev/shm/unplugged-hdr-probe.log\n", status);
    fprintf(stderr, "shell: HDR10+ header sample: %s\n",
            found ? "metadata present" : *known ? "not detected" : "unknown");
    return found;
}

// The source's frame rate, for the presenter and for mpv's pacing. The
// product drives 3840x2160 at the SOURCE rate: the presenter needs
// ZION_PRESENT_HZ and mpv needs the same number as --override-display-fps, or
// it paces against a display it cannot see (there is no swapchain in presenter
// mode). ffprobe is in the image; a folder, a probe failure or a missing
// binary leaves the rate at 0, i.e. the connector's preferred mode.
// REMEMBERED SUBTITLE CHOICE.
//
// mpv runs with --no-config, so it starts a file with its own default subtitle
// and the choice a person made last time is gone — noticeable the moment you
// press CONTINUE on an episode. The shell keeps one line per title:
//
//   <path> TAB <lang> TAB <on|off>
//
// Keyed by the media path and matched back by LANGUAGE, because mpv's track
// ids are per-file: id 2 of one episode is a different stream in the next.
static std::string sub_choice_file() {
    const char *home = getenv("HOME");
    return std::string(home ? home : ".") + "/.unplugged_mpv/subchoice.txt";
}

static bool sub_choice_load(const std::string &path, std::string *lang,
                            bool *off) {
    FILE *f = fopen(sub_choice_file().c_str(), "r");
    if (!f) return false;
    char line[4096];
    bool found = false;
    while (!found && fgets(line, sizeof line, f)) {
        std::string s(line);
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r'))
            s.pop_back();
        const size_t t1 = s.find('\t');
        if (t1 == std::string::npos) continue;
        const size_t t2 = s.find('\t', t1 + 1);
        if (t2 == std::string::npos) continue;
        if (s.substr(0, t1) != path) continue;
        *lang = s.substr(t1 + 1, t2 - t1 - 1);
        *off = s.substr(t2 + 1) == "off";
        found = true;
    }
    fclose(f);
    return found;
}

static void sub_choice_save(const std::string &path, const std::string &lang,
                            bool off) {
    const std::string file = sub_choice_file();
    std::string out;
    FILE *f = fopen(file.c_str(), "r");
    if (f) {
        char line[4096];
        while (fgets(line, sizeof line, f)) {
            std::string s(line);
            while (!s.empty() && (s.back() == '\n' || s.back() == '\r'))
                s.pop_back();
            const size_t t1 = s.find('\t');
            if (!s.empty() && !(t1 != std::string::npos &&
                                s.substr(0, t1) == path)) {
                out += s;
                out += '\n';
            }
        }
        fclose(f);
    }
    out += path;
    out += '\t';
    out += lang;
    out += '\t';
    out += off ? "off" : "on";
    out += '\n';
    FILE *w = fopen(file.c_str(), "w");
    if (!w) return;
    fwrite(out.data(), 1, out.size(), w);
    fclose(w);
}

// What is on screen right now, read from the PLAYER (not from our own rows, so
// a change made from the remote is captured too).
static void sub_choice_capture(MpvIpc &ipc, const std::string &path) {
    std::string sid;
    if (!ipc.get_string("sid", &sid)) return;
    if (sid.empty() || sid == "no") {
        sub_choice_save(path, "none", true);
        return;
    }
    double count = 0;
    if (!ipc.get_number("track-list/count", &count)) return;
    for (int i = 0; i < (int)count && i < 64; i++) {
        char prop[96];
        std::string type, id;
        snprintf(prop, sizeof prop, "track-list/%d/type", i);
        if (!ipc.get_string(prop, &type) || type != "sub") continue;
        snprintf(prop, sizeof prop, "track-list/%d/id", i);
        if (!ipc.get_string(prop, &id) || id != sid) continue;
        std::string lang;
        snprintf(prop, sizeof prop, "track-list/%d/lang", i);
        ipc.get_string(prop, &lang);
        if (!lang.empty()) sub_choice_save(path, lang, false);
        return;
    }
}

static double probe_source_fps(const char *file, const char *hdr) {
    int fds[2];
    if (pipe(fds) != 0) return 0.0;
    const pid_t pid = fork();
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        return 0.0;
    }
    if (pid == 0) {
        dup2(fds[1], STDOUT_FILENO);
        close(fds[0]);
        close(fds[1]);
        if (hdr && *hdr)
            execlp("ffprobe", "ffprobe", "-v", "error", "-headers", hdr,
                   "-select_streams", "v:0", "-show_entries",
                   "stream=r_frame_rate", "-of", "csv=p=0", file,
                   (char *)nullptr);
        else
            execlp("ffprobe", "ffprobe", "-v", "error", "-select_streams", "v:0",
                   "-show_entries", "stream=r_frame_rate", "-of", "csv=p=0", file,
                   (char *)nullptr);
        _exit(127);
    }
    close(fds[1]);
    char buf[64] = {0};
    const ssize_t n = read(fds[0], buf, sizeof buf - 1);
    close(fds[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    if (n <= 0) return 0.0;
    double a = 0.0, b = 0.0;
    if (sscanf(buf, "%lf/%lf", &a, &b) == 2 && b > 0.0) return a / b;
    if (sscanf(buf, "%lf", &a) == 1) return a;
    return 0.0;
}

// What the SINK says it decodes decides which codec is "best". With the ELD
// driver rules no longer capping IEC958 streams to the speaker layout, an
// 8-channel TrueHD/MLP carrier is allowed; whether the AVR can decode it is
// the EDID's answer (CEA format code 12 for MAT/TrueHD, 11 for DTS-HD). A codec the sink
// does not advertise is not listed for pass-through, so mpv decodes it — and
// then a lossless track is still the better default. With PCM everything is
// decoded anyway, so lossless wins.
static int audio_codec_rank(const std::string &codec, bool bitstream,
                            unsigned mask) {
    if (bitstream) {
        if (codec == "truehd") return (mask & (1u << 12)) ? 70 : -1;
        if (codec == "dts-hd") return (mask & (1u << 11)) ? 65 : -1;
        if (codec == "eac3")   return (mask & (1u << 10)) ? 50 : -1;
        if (codec == "dts")    return (mask & (1u << 7)) ? 40 : -1;
        if (codec == "ac3")    return (mask & (1u << 2)) ? 30 : -1;
        return 20;                       // decodes to LPCM (always allowed)
    }
    if (codec == "truehd") return 70;
    if (codec == "dts-hd") return 65;
    if (codec == "eac3")   return 50;
    if (codec == "dts")    return 40;
    if (codec == "ac3")    return 30;
    if (codec == "flac" || codec == "alac" || codec == "aac" ||
        codec == "opus" || codec == "vorbis")
        return 20;
    return 10;
}

static bool lang_any(const std::vector<std::string> &want, std::string lang) {
    if (want.empty()) return true;
    for (auto &c : lang) c = (char)tolower((unsigned char)c);
    for (const auto &w : want)
        if (lang == w) return true;
    return false;
}

// THE DEFAULT AUDIO TRACK. mpv's own choice is the file's first audio track —
// on a disc, almost always the TrueHD/Atmos one. That is the report that
// started this: "Atmos failed, Dolby Digital worked": the app selected the one
// track the output cannot carry. The rule here is the user's: preferred
// language first, then the highest-bitrate track whose codec this output can
// pass. Ties go to the bitrate, then the channel count.
static void auto_pick_audio(ShellCtx &ctx, MpvIpc &ipc) {
    if (ctx.userAudioPick.load()) return;         // the page's choice wins
    double count = 0;
    if (!ipc.get_number("track-list/count", &count)) return;
    const bool bitstream =
        ctx.router.get("audio.mode") > 0.5 && ctx.sinkBitstream;
    // A bitstream run means there is no standing "refused" note; whatever this
    // file says about its own tracks replaces it.
    if (bitstream) ctx.setAudioNote("");
    // The preference row carries comma-separated ISO 639-1/639-2 codes.
    std::vector<std::string> want;
    const int al = (int)ctx.router.get("pb.prefAudioLang");
    if (al > 0 && al < kLangCount) {
        const std::string s = kLangCodes[al];
        size_t p = 0;
        while (p <= s.size()) {
            const size_t e = s.find(',', p);
            const std::string c =
                s.substr(p, e == std::string::npos ? std::string::npos : e - p);
            if (!c.empty()) want.push_back(c);
            if (e == std::string::npos) break;
            p = e + 1;
        }
    }
    struct Cand {
        int id, rank;
        double br, ch;
        bool sel;
        std::string codec, lang;
    };
    std::vector<Cand> all, matched;
    for (int i = 0; i < (int)count && i < 64; i++) {
        char prop[96];
        std::string type, codec, lang, selS;
        snprintf(prop, sizeof prop, "track-list/%d/type", i);
        if (!ipc.get_string(prop, &type) || type != "audio") continue;
        double id = 0, br = 0, ch = 0;
        snprintf(prop, sizeof prop, "track-list/%d/id", i);
        if (!ipc.get_number(prop, &id)) continue;
        snprintf(prop, sizeof prop, "track-list/%d/codec", i);
        ipc.get_string(prop, &codec);
        snprintf(prop, sizeof prop, "track-list/%d/lang", i);
        ipc.get_string(prop, &lang);
        snprintf(prop, sizeof prop, "track-list/%d/demux-bitrate", i);
        ipc.get_number(prop, &br);
        snprintf(prop, sizeof prop, "track-list/%d/demux-channels", i);
        ipc.get_number(prop, &ch);
        snprintf(prop, sizeof prop, "track-list/%d/selected", i);
        ipc.get_string(prop, &selS);
        const Cand c{(int)id,
                     audio_codec_rank(codec, bitstream, ctx.sinkFormats), br,
                     ch, selS == "true", codec, lang};
        all.push_back(c);
        if (lang_any(want, lang)) matched.push_back(c);
    }
    if (matched.empty()) matched = all;   // no track in the wanted language
    const Cand *best = nullptr;
    for (const auto &c : matched) {
        if (c.rank < 0) continue;         // cannot pass through on this output
        if (!best ||
            c.rank * 1e6 + std::min(c.br, 900000.0) >
                best->rank * 1e6 + std::min(best->br, 900000.0))
            best = &c;
    }
    if (!best) {
        fprintf(stderr,
                "shell: default audio: no pass-through track (%s); mpv's "
                "choice stays and will decode to PCM\n",
                bitstream ? "bitstream" : "PCM");
        return;
    }
    // Say WHY the disc's headline track was not chosen: the AVR will show
    // "Dolby Digital", not "Atmos", and without a line that reads as a bug.
    // The reason is in the SINK's EDID: it did not advertise MLP/DTS-HD.
    if (bitstream) {
        std::string hd;
        for (const auto &c : matched)
            if (c.rank < 0 && hd.empty()) hd = c.codec;
        if (!hd.empty())
            ctx.setAudioNote(
                hd == "truehd"
                ? "the display does not advertise TrueHD/Atmos — using the "
                  "best AC-3/E-AC-3 track"
                : "the display does not advertise DTS-HD — using the DTS core");
    }
    if (best->sel) {
        fprintf(stderr, "shell: default audio already aid=%d %s %s\n",
                best->id, best->codec.c_str(), best->lang.c_str());
        return;
    }
    char v[32];
    snprintf(v, sizeof v, "%d", best->id);
    if (ipc.set_string("aid", v)) {
        ctx.audioSeekAt = now_ms() + 500.0;   // same deferred re-prime
        fprintf(stderr,
                "shell: default audio -> aid=%d %s [%s] %.0f kbps %.0fch (%s)\n",
                best->id, best->codec.c_str(), best->lang.c_str(),
                best->br / 1000.0, best->ch, bitstream ? "bitstream" : "PCM");
    }
}

// Player Info: the FULL card. Every section the mockup carries is populated
// from a real owner — mpv's properties, the library's ffprobe cache, the
// router's applied state, and the renderer's own status (scene nits, DV flags,
// NLS geometry). A value with no owner is omitted rather than invented.
static std::string ipc_str(MpvIpc &ipc, const char *prop) {
    std::string s;
    ipc.get_string(prop, &s);
    return s;
}

// ---- human labels for the INFO card --------------------------------------
// The card is a product surface, not a log line. mpv and libavcodec hand over
// tokens ("hevc", "truehd", "drm_prime", "bt.2020-ncl"); every one of them is
// mapped here so neither panel ever shows one. Unknown values are upper-cased
// rather than passed through raw.
static std::string upper_words(std::string s) {
    for (auto &ch : s) {
        if (ch == '_') ch = ' ';
        else ch = (char)toupper((unsigned char)ch);
    }
    return s;
}

static std::string human_vcodec(const std::string &c) {
    if (c.empty()) return "";
    if (c == "hevc") return "HEVC (H.265)";
    if (c == "h264") return "H.264 (AVC)";
    if (c == "av1") return "AV1";
    if (c == "vp9") return "VP9";
    if (c == "mpeg2video") return "MPEG-2";
    if (c == "mpeg4") return "MPEG-4";
    if (c == "vc1") return "VC-1";
    if (c == "dvvideo") return "DV";
    if (c == "prores") return "ProRes";
    return upper_words(c);
}

static std::string human_acodec(const std::string &c) {
    if (c.empty()) return "";
    if (c == "truehd") return "Dolby TrueHD";
    if (c == "eac3") return "Dolby Digital Plus";
    if (c == "ac3") return "Dolby Digital";
    if (c == "dts" || c == "dca") return "DTS";
    if (c == "dts-hd" || c == "dtshd") return "DTS-HD";
    if (c == "aac") return "AAC";
    if (c == "flac") return "FLAC";
    if (c == "alac") return "ALAC";
    if (c == "opus") return "Opus";
    if (c == "vorbis") return "Vorbis";
    if (c == "mp3") return "MP3";
    if (c.rfind("mp2", 0) == 0 || c.rfind("mp1", 0) == 0) return "MPEG audio";
    if (c.rfind("pcm", 0) == 0) return "PCM";
    if (c == "wmapro") return "WMA Pro";
    return upper_words(c);
}

// Transfer/primaries: mpv's names ("bt.2020-ncl", "smpte2084") describe the
// SOURCE signal, ours describe what is on the panel, so both go through here
// and read in the same vocabulary.
static std::string human_pixfmt(const std::string &pf) {
    if (pf.empty()) return "\xe2\x80\x94";
    auto has = [&](const char *s) { return pf.find(s) != std::string::npos; };
    if (has("drm_prime") || has("vaapi")) return "Hardware frame";
    if (has("p010") || has("nv15")) return "10-bit 4:2:0";
    if (has("p210") || has("nv20")) return "10-bit 4:2:2";
    if (has("p016")) return "16-bit 4:2:0";
    if (has("yuv420p10")) return "10-bit 4:2:0";
    if (has("yuv422p10")) return "10-bit 4:2:2";
    if (has("nv12") || has("yuv420p")) return "8-bit 4:2:0";
    if (has("yuv422")) return "8-bit 4:2:2";
    if (has("rgb") || has("gbr")) return "RGB";
    return upper_words(pf);
}

static std::string human_primaries(const std::string &p) {
    if (p.empty()) return "\xe2\x80\x94";
    if (p.find("2020") != std::string::npos) return "BT.2020";
    if (p.find("709") != std::string::npos) return "BT.709";
    if (p.find("p3") != std::string::npos) return "DCI-P3";
    return upper_words(p);
}

static std::string human_transfer(const std::string &t) {
    if (t.empty()) return "\xe2\x80\x94";
    if (t == "pq" || t == "smpte2084") return "PQ (ST 2084)";
    if (t == "hlg" || t == "arib-std-b67") return "HLG";
    if (t.find("1886") != std::string::npos) return "Gamma 2.4 (BT.1886)";
    if (t == "srgb") return "sRGB";
    if (t == "linear") return "Linear";
    return upper_words(t);
}

// The sink's pass-through capability, in the same names as the audio rows.
static std::string spdif_human(unsigned mask) {
    std::string s;
    auto add = [&](const char *n) {
        if (!s.empty()) s += " \xc2\xb7 ";
        s += n;
    };
    if (mask & (1u << 2)) add("Dolby Digital");
    if (mask & (1u << 10)) add("Dolby Digital Plus");
    if (mask & (1u << 7)) add("DTS");
    if (mask & (1u << 11)) add("DTS-HD");
    if (mask & (1u << 12)) add("Dolby TrueHD");
    return s;
}

// What the audio actually leaves by: the bitstream codec, or PCM.
static std::string human_aout(const std::string &aout) {
    if (aout.rfind("spdif-", 0) == 0)
        return "Bitstream \xc2\xb7 " + human_acodec(aout.substr(6));
    return "PCM";
}

static void writePlayerInfo(ShellCtx &ctx, MpvIpc &ipc, int level) {
    // INSTRUMENTATION. Building a live card is suspected of stalling the player
    // (every property read is a round-trip through mpv's core thread) or of
    // starving the decoder (a 4K Pango paint). One line per card, with the
    // split, answers it instead of guessing.
    const double tCard0 = now_ms();
    int ipcCalls = 0;
    auto sf = [](const char *f, ...) {
        char t[192];
        va_list a;
        va_start(a, f);
        vsnprintf(t, sizeof t, f, a);
        va_end(a);
        return std::string(t);
    };
    InfoCard c;
    c.heading = "Player information";
    // One property read, timed: if the data phase is dominated by IPC, this
    // shows the cost of a single round-trip through mpv's core thread.
    double probePos = 0;
    const double tIpc0 = now_ms();
    ipc.get_number("time-pos", &probePos);
    const double ipcOneMs = now_ms() - tIpc0;

    // ---- source ----------------------------------------------------------
    double w = 0, h = 0, fps = 0, vbr = 0, abr = 0, pos = 0, dur = 0;
    double drops = 0, cache = 0, ach = 0;
    ipc.get_number("video-params/w", &w);
    ipc.get_number("video-params/h", &h);
    ipc.get_number("container-fps", &fps);
    ipc.get_number("video-bitrate", &vbr);
    ipc.get_number("audio-bitrate", &abr);
    ipc.get_number("audio-params/channel-count", &ach);
    ipc.get_number("time-pos", &pos);
    ipc.get_number("duration", &dur);
    ipc.get_number("frame-drop-count", &drops);
    ipc.get_number("demuxer-cache-duration", &cache);
    std::string pf = ipc_str(ipc, "video-params/pixelformat");
    if (pf.find("drm_prime") != std::string::npos ||
        pf.find("vaapi") != std::string::npos)
        pf = ipc_str(ipc, "video-params/hw-pixelformat");
    std::string gamma = ipc_str(ipc, "video-params/gamma");
    std::string prim = ipc_str(ipc, "video-params/primaries");
    std::string vcodec = ipc_str(ipc, "video-format");
    std::string acodec = ipc_str(ipc, "audio-codec-name");
    std::string aout = ipc_str(ipc, "audio-out-params/format");

    // The library's ffprobe cache owns the static HDR metadata and DV profile.
    FactsStore fs;
    fs.open();
    Facts ff;
    fs.load(ctx.playerFile ? ctx.playerFile : "", ff);

    ZionFacts zf;
    readZionFacts(&zf);
    const bool dv = zf.dovi > 0 || ff.dv_profile > 0;
    const int dvp = ff.dv_profile > 0 ? ff.dv_profile : ctx.dvProfile;
    // The SAME spelling as the page banner: profile from the file, FEL/MEL from
    // the renderer's live layer state.
    const std::string hdrFmt =
        dv ? dv_display_name(dvp, zf.dvEl != 0, zf.dvNlq != 0)
           : gamma == "pq" ? "HDR10"
           : gamma == "hlg" ? "HLG" : "SDR";
    const std::string pfs = human_pixfmt(pf);
    const std::string prims = human_primaries(prim);
    const std::string xfer = human_transfer(gamma);
    const std::string files = human_aout(aout);
    const std::string fmts = spdif_human(ctx.sinkFormats);
    const std::string vcodecS = human_vcodec(vcodec);
    const std::string acodecS = human_acodec(acodec);
    // The panel, not the source: the presenter always drives kOutW x kOutH.
    const int outW = getenv("SH_OUT_W") ? atoi(getenv("SH_OUT_W")) : kOutW;
    const int outH = getenv("SH_OUT_H") ? atoi(getenv("SH_OUT_H")) : kOutH;

    // Audio track: language + position, from the track list mpv owns.
    int aCount = 0, aTrack = 0;
    std::string aLang;
    {
        double n = 0;
        if (ipc.get_number("track-list/count", &n)) {
            for (int i = 0; i < (int)n && i < 64; i++) {
                char p[96];
                std::string type;
                snprintf(p, sizeof p, "track-list/%d/type", i);
                if (!ipc.get_string(p, &type) || type != "audio") continue;
                aCount++;
                std::string sel;
                snprintf(p, sizeof p, "track-list/%d/selected", i);
                ipc.get_string(p, &sel);
                if (sel == "true") {
                    aTrack = aCount;
                    snprintf(p, sizeof p, "track-list/%d/lang", i);
                    aLang = ipc_str(ipc, p);
                }
            }
        }
    }

    // ---- system facts the diagnostics band needs ------------------------
    double tempC = 0;
    if (FILE *f = fopen("/sys/class/thermal/thermal_zone0/temp", "r")) {
        int t = 0;
        if (fscanf(f, "%d", &t) == 1) tempC = t / 1000.0;
        fclose(f);
    }
    long cmaKb = -1;
    if (FILE *f = fopen("/proc/meminfo", "r")) {
        char line[128];
        while (fgets(line, sizeof line, f))
            if (sscanf(line, "CmaFree: %ld kB", &cmaKb) == 1) break;
        fclose(f);
    }

    c.title = ctx.playTitle.empty() ? std::string("\xe2\x80\x94") : ctx.playTitle;
    {
        auto mmss = [](double t) {
            char t2[32];
            snprintf(t2, sizeof t2, "%d:%02d:%02d", (int)(t / 3600),
                     (int)((int)t % 3600) / 60, (int)t % 60);
            return std::string(t2);
        };
        c.position = dur > 0 ? mmss(pos) + " / " + mmss(dur) : "live";
    }
    const std::string audioTag = acodecS.empty() ? "no audio" : acodecS;
    // The profile is already in hdrFmt ("Dolby Vision Profile 7 FEL"); a
    // " P7" suffix on top of it was the old, ambiguous form.
    c.badge = hdrFmt + " \xc2\xb7 " + audioTag;

    // ---- quick strip -----------------------------------------------------
    const std::string curve = "Unplugged";
    const std::string gradeS = zf.gradeOn ? "Active" : "Off";
    const std::string mcS = ctx.router.get("postfx.mc") > 0.5 ? "on" : "off";
    const std::string nlsS = zf.nls ? "on" : "off";
    const std::string gpuS = zf.gpuMs > 0 ? sf("GPU %.1f ms", zf.gpuMs) : "\xe2\x80\x94";
    const std::string depthS = zf.dither10 ? "10-bit RGB" : "8-bit RGB";
    c.quick = {
        {"SOURCE", hdrFmt,
         vcodecS.empty() ? pfs : vcodecS + " \xc2\xb7 " + pfs,
         vbr > 0 ? sf("%.1f Mb/s \xc2\xb7 %s", vbr / 1e6, prims.c_str())
                 : prims},
        {"USER TRIM", curve + " \xc2\xb7 " + gradeS,
         sf("Exposure %+.0f \xc2\xb7 Shadow %+.0f",
            ctx.router.get("hdr.exposureTrim"),
            ctx.router.get("hdr.shadowLift")),
         "Micro contrast " + mcS + " \xc2\xb7 NLS " + nlsS},
        {"AUDIO", acodecS.empty()
                      ? "no audio"
                      : acodecS + (ach > 0 ? sf(" \xc2\xb7 %.0f ch", ach) : ""),
         files, fmts.empty() ? "Sink: PCM only" : fmts},
        {"OUTPUT", sf("%d x %d \xc2\xb7 %.3f fps", outW, outH, fps), depthS,
         sf("%.0f dropped \xc2\xb7 %.0f s buffer", drops, cache)},
        {"PERFORMANCE", gpuS,
         zf.gpuMs > 0 ? sf("%.0f frames/s", 1000.0 / zf.gpuMs) : "\xe2\x80\x94",
         tempC > 0 ? sf("%.0f C", tempC) : "\xe2\x80\x94"},
    };
    {
        // One readable line: curve, the three trims, and the three grading
        // constants. No keys — the strip is the summary a viewer reads.
        c.trims = sf("%s \xc2\xb7 Exposure %+.0f \xc2\xb7 Shadow %+.0f "
                     "\xc2\xb7 Contrast %+.0f \xc2\xb7 %.0f nits "
                     "\xc2\xb7 Gamut %.2f \xc2\xb7 Desaturate %.2f",
                     curve.c_str(), ctx.router.get("hdr.exposureTrim"),
                     ctx.router.get("hdr.shadowLift"),
                     ctx.router.get("hdr.punch"), ctx.router.get("hdr.sdrNits"),
                     ctx.router.get("hdr.gamutCap"),
                     ctx.router.get("hdr.hiDesat"));
    }

    // ---- detail columns ---------------------------------------------------
    InfoGroup src{"SOURCE", {}};
    src.rows.push_back({"CODEC", vcodecS.empty() ? "\xe2\x80\x94" : vcodecS});
    src.rows.push_back({"RESOLUTION", sf("%.0f x %.0f", w, h)});
    src.rows.push_back({"PIXEL FORMAT", pfs});
    src.rows.push_back({"SOURCE FPS", sf("%.3f fps", fps)});
    src.rows.push_back({"COLORSPACE", prims});
    src.rows.push_back({"BITRATE", vbr > 5e6 ? sf("%.1f Mb/s", vbr / 1e6)
                           : ff.bitrate > 0 ? sf("%.1f Mb/s", ff.bitrate / 1e6)
                                           : "\xe2\x80\x94"});
    if (!ff.ar.empty()) src.rows.push_back({"ASPECT", ff.ar});

    InfoGroup aud{"AUDIO", {}};
    aud.rows.push_back({"CODEC", acodecS.empty() ? "\xe2\x80\x94"
                           : acodecS + (ach > 0 ? sf(" \xc2\xb7 %.0f ch", ach) : "")});
    aud.rows.push_back({"PATH", files});
    if (aCount > 0)
        aud.rows.push_back({"TRACK", sf("%d of %d", aTrack, aCount) +
                                        (aLang.empty() ? "" : " \xc2\xb7 " + aLang)});
    if (abr > 0) aud.rows.push_back({"BITRATE", sf("%.0f kb/s", abr / 1000)});
    aud.rows.push_back({"SINK", fmts.empty() ? "LPCM only" : fmts});

    // The metadata group changes SHAPE with the signal.
    InfoGroup meta;
    if (dv) {
        meta.h = "DOLBY VISION";
        meta.rows.push_back({"COLORSPACE", "Dolby Vision"});
        meta.rows.push_back({"SOURCE TRANSFER", "Dolby Vision"});
        // Profile. The library probe can miss it on a disc image (bd:// is a
        // container, not a plain stream), which silently removed the PROFILE
        // and EL rows the mockup has. The VO's own facts settle it: an
        // enhancement layer carrying a residual IS profile 7 FEL.
        int prof = ff.dv_profile;
        if (prof == 0 && zf.dvEl) prof = 7;
        if (zf.dvNlq && prof == 0) prof = 7;
        if (prof) {
            std::string ps = sf("%d%s", prof,
                                prof == 7 ? " (FEL)"
                                : prof == 5 ? " (P5)" : "");
            // Level 6 is the static HDR10 block the RPU also carries, which is
            // what makes the profile row read like the mockup.
            if (zf.dvLvMask & (1u << 6)) ps += " \xc2\xb7 Level 6";
            meta.rows.push_back({"PROFILE", ps});
        } else {
            meta.rows.push_back({"PROFILE", "not reported by the stream"});
        }
        // The levels the stream actually carries, then whether the mapping is
        // being applied — the ext blocks list, not a guess. Empty when the RPU
        // is compressed (its ext blocks are not exposed).
        {
            std::string lv;
            for (int i = 1; i < 16; i++)
                if (zf.dvLvMask & (1u << i)) {
                    if (!lv.empty()) lv += " ";
                    lv += sf("L%d", i);
                }
            std::string rpuS = zf.dovi ? "applied" : "not applied";
            if (!lv.empty())
                rpuS = lv + " \xc2\xb7 " + rpuS;
            else if (zf.dovi)
                // Say why the list is missing instead of looking broken: the
                // RPU is there and being applied, its ext blocks (levels, L1)
                // are simply not exposed on this decode path (measured on
                // bd:// discs; MKV gives the full list).
                rpuS += " \xc2\xb7 levels not exposed";
            meta.rows.push_back({"RPU", rpuS});
        }
        if (prof == 7)
            meta.rows.push_back({"EL", zf.dvEl ? "merged" : "absent"});
        if (zf.dvL1Ok)
            meta.rows.push_back({"L1 PEAK",
                                 sf("%.0f \xe2\x80\x93 %.0f nits",
                                    zf.dvL1Min, zf.dvL1Max)});
        if (ff.cll > 0) meta.rows.push_back({"MAXCLL", sf("%d nits", ff.cll)});
        if (ff.fall > 0) meta.rows.push_back({"MAXFALL", sf("%d nits", ff.fall)});
        if (ff.master_max > 0)
            meta.rows.push_back({"MASTERING MAX", sf("%d nits", ff.master_max)});
        if (ff.master_min > 0)
            meta.rows.push_back({"MASTERING MIN", sf("%.4f nits", ff.master_min / 10000.0)});
    } else if (hdrFmt == "HDR10" || hdrFmt == "HLG") {
        meta.h = hdrFmt == "HDR10" ? "HDR10" : "HLG";
        meta.rows.push_back({"COLORSPACE", prims});
        meta.rows.push_back({"SOURCE TRANSFER", xfer});
        if (ff.cll > 0) meta.rows.push_back({"MAXCLL", sf("%d nits", ff.cll)});
        if (ff.fall > 0) meta.rows.push_back({"MAXFALL", sf("%d nits", ff.fall)});
        if (ff.master_max > 0)
            meta.rows.push_back({"MASTERING MAX", sf("%d nits", ff.master_max)});
        if (ff.master_min > 0)
            meta.rows.push_back({"MASTERING MIN", sf("%.4f nits", ff.master_min / 10000.0)});
    } else {
        meta.h = "SDR";
        meta.rows.push_back({"COLORSPACE", prims});
        meta.rows.push_back({"SOURCE TRANSFER", xfer});
        meta.rows.push_back({"REFERENCE", "100 nits"});
    }

    InfoGroup measured{"MEASURED", {}};
    measured.rows.push_back({"FRAME PEAK", zf.scenePeakNits >= 1.0f
                                             ? sf("%.0f nits", zf.scenePeakNits)
                                             : "\xe2\x80\x94"});
    measured.rows.push_back({"APL (AVG)", zf.sceneMeanNits >= 1.0f
                                           ? sf("%.0f nits", zf.sceneMeanNits)
                                           : "\xe2\x80\x94"});
    measured.rows.push_back({"GPU", gpuS});

    const int lut = (int)(ctx.router.get("zion.gradeLut") + 0.5);
    const int tm = (int)(ctx.router.get("zion.toneMode") + 0.5);
    InfoGroup appl{"APPLIED", {}};
    appl.rows.push_back({"TONE CURVE", curve});
    appl.rows.push_back({"GRADE", gradeS});
    appl.rows.push_back({"ML MODE", tm >= 2 ? "AUTO" : tm == 1 ? "Grade only" : "Off"});
    appl.rows.push_back({"MICRO CONTRAST", mcS});
    appl.rows.push_back({"NLS", nlsS});
    appl.rows.push_back({"DITHER", depthS});
    appl.rows.push_back({"3D LUT", zf.gradeLutN > 0
                                     ? sf("%d^3 baked", zf.gradeLutN)
                                     : lut == 2 ? "Greyscale"
                                     : lut == 1 ? "Gamma only"
                                                : "Off (per pixel)"});
    // The OUTPUT rows describe the panel, not the disc: the tone map delivers
    // SDR unless the passthrough row is deliberately on.
    const bool hdrPass = ctx.router.get("hdr.hdrPass") > 0.5;
    appl.rows.push_back({"OUTPUT TRANSFER",
                         hdrPass ? xfer : "SDR (tone mapped)"});
    appl.rows.push_back({"OUTPUT PRIMARIES",
                         zf.outGamut == 1 ? "BT.2020"
                         : zf.outGamut == 2 ? "DCI-P3"
                                               : "BT.709"});
    InfoGroup trims_g{"USER TRIM", {}};
    trims_g.rows.push_back({"EXPOSURE", sf("%+.0f", ctx.router.get("hdr.exposureTrim"))});
    trims_g.rows.push_back({"SHADOW DETAIL", sf("%+.0f", ctx.router.get("hdr.shadowLift"))});
    trims_g.rows.push_back({"CONTRAST", sf("%+.0f", ctx.router.get("hdr.punch"))});
    trims_g.rows.push_back({"SDR DISPLAY NITS", sf("%.0f", ctx.router.get("hdr.sdrNits"))});
    trims_g.rows.push_back({"GAMUT CAPACITY (709)", sf("%.2f", ctx.router.get("hdr.gamutCap"))});
    trims_g.rows.push_back({"HIGHLIGHT DESAT", sf("%.2f", ctx.router.get("hdr.hiDesat"))});

    // One APPLIED list, trims first (the mockup's final shape): the dials and
    // the modes answer the same question — what is in force.
    for (auto it = trims_g.rows.rbegin(); it != trims_g.rows.rend(); ++it)
        appl.rows.insert(appl.rows.begin(), *it);
    c.left = {src, aud};
    c.middle = {meta, measured};
    c.right = {appl};

    // ---- NLS band (only while the feature is on) -------------------------
    if (zf.nls) {
        InfoGroup nls{"NON-LINEAR STRETCH", {}};
        nls.rows.push_back({"BARS REMOVED", sf("%.0f %%", ctx.router.get("geo.nlsBars"))});
        nls.rows.push_back({"MAX DISTORTION", sf("%.0f %%", ctx.router.get("geo.nlsMax"))});
        const double wh = (zf.ratio[0] - 1.0) * 100.0;
        const double wv = (zf.ratio[1] - 1.0) * 100.0;
        nls.rows.push_back({"WARP H / V", sf("%+.1f %% / %+.1f %%", wh, wv)});
        if (zf.srcH > 0 && zf.active[3] > zf.active[1]) {
            const double ar = ((zf.active[2] - zf.active[0]) * w) /
                              ((zf.active[3] - zf.active[1]) * h);
            nls.rows.push_back({"DETECTED ASPECT", sf("%.2f", ar)});
            const double t1 = ctx.router.get("geo.nlsAspectNativeMax");
            const double t2 = ctx.router.get("geo.nlsAspectScopeMin");
            nls.rows.push_back({"ASPECT WINDOW",
                                t1 > 0 && ar <= t1 ? "Native"
                                : t2 > 0 && ar >= t2 ? "Scope"
                                                     : "Small bars"});
        }
        const int fill = (int)(ctx.router.get("geo.nlsFillMode") + 0.5);
        nls.rows.push_back({"FILL MODE", fill == 1 ? "Stretch" : fill == 2 ? "Crop"
                                         : fill == 3 ? "Off" : "Auto"});
        nls.rows.push_back({"POST-NLS X-CROP", sf("%.0f %%", ctx.router.get("geo.nlsCropX"))});
        nls.rows.push_back({"POST-NLS Y-CROP", sf("%.0f %%", ctx.router.get("geo.nlsCropY"))});
        c.nls = {nls};
    }

    // ---- diagnostics band ------------------------------------------------
    InfoGroup perf{"PERFORMANCE", {}};
    perf.rows.push_back({"SOURCE RATE", sf("%.3f fps", fps)});
    perf.rows.push_back({"DELIVERED",
                         zf.gpuMs > 0 ? sf("%.1f fps", 1000.0 / zf.gpuMs)
                                      : "\xe2\x80\x94"});
    perf.rows.push_back({"DROPPED", sf("%.0f frames", drops)});
    perf.rows.push_back({"BUFFER", sf("%.0f s", cache)});
    InfoGroup stages{"STAGES", {}};
    stages.rows.push_back({"TONE MAP", zf.tone ? "on" : "off"});
    stages.rows.push_back({"DEBAND", zf.deband ? "on" : "off"});
    stages.rows.push_back({"DITHER", zf.dither10 ? "10-bit TPDF" : "off"});
    // The deband pass carries a second, unrelated dither (8-bit banding grain).
    // It is off at the 10-bit presenter by design, so it only gets a row when
    // it is actually running — one word must never answer two questions.
    if (zf.dither) stages.rows.push_back({"DEBAND GRAIN", "on"});
    stages.rows.push_back({"GPU", gpuS});
    InfoGroup sys{"SYSTEM", {}};
    sys.rows.push_back({"BUILD", build_tag().shortForm});
    sys.rows.push_back({"OUTPUT", sf("%d x %d \xc2\xb7 %s", outW, outH,
                                     depthS.c_str())});
    sys.rows.push_back({"TEMPERATURE", tempC > 0 ? sf("%.0f C", tempC)
                                                  : "\xe2\x80\x94"});
    if (cmaKb >= 0)
        sys.rows.push_back({"CMA FREE", sf("%ld MB", cmaKb / 1024)});
    sys.rows.push_back({"STATE", "PLAYING"});
    c.diag = {perf, stages, sys};

    // ---- emit ------------------------------------------------------------
    double tData1 = now_ms(), tPaint = 0, tWrite = 0;
    if (zf.infoOverlay > 0) {
        // Rasterise at the PANEL's resolution. The card is one full-screen
        // texture; a 1920x1080 card stretched to a 3840x2160 scanout is
        // bilinearly resampled, which is exactly what made the card text read
        // soft next to the picture. info_card_paint() scales its design space
        // by w/1920, so glyphs are hinted at the size they are displayed at.
        cairo_surface_t *s =
            cairo_image_surface_create(CAIRO_FORMAT_ARGB32, outW, outH);
        if (s && cairo_surface_status(s) == CAIRO_STATUS_SUCCESS) {
            cairo_t *cr = cairo_create(s);
            cairo_set_source_rgba(cr, 0, 0, 0, 0);
            cairo_paint(cr);
            info_card_paint(cr, outW, outH, c, level);
            cairo_destroy(cr);
            cairo_surface_flush(s);
            tPaint = now_ms() - tData1;
            const double tW0 = now_ms();
            // ATOMIC PUBLISH: the card is ~33 MB at 4K and the player polls for
            // it. Writing in place let the player open the file mid-write, read
            // a short buffer and drop the card it was already showing — the
            // panel vanished after the first repaint. Written to .tmp and
            // renamed, so a reader either sees the previous card or this one.
            // PATCH, NOT A CARD. Only ~1% of this image changes per tick — a handful of
            // value rows — so after the first paint the update is the changed
            // bands, not 33 MB. The player copies them into the plane's live
            // buffer; nothing is committed and nothing is re-read.
            static cairo_surface_t *prevCard = nullptr;
            static int prevLevel = -1;
            const int stride = cairo_image_surface_get_stride(s);
            bool published = false;
            if (zf.infoOverlay < 2 && zf.infoPlane > 0 &&
                prevCard && prevLevel == level &&
                cairo_image_surface_get_width(prevCard) == outW &&
                cairo_image_surface_get_height(prevCard) == outH) {
                const unsigned char *pa = cairo_image_surface_get_data(prevCard);
                const unsigned char *pb = cairo_image_surface_get_data(s);
                struct Band { int y, h; };
                std::vector<Band> bands;
                int y0 = -1, y1 = -1;
                for (int y = 0; y < outH; y++) {
                    const bool diff =
                        memcmp(pa + (size_t)y * stride, pb + (size_t)y * stride,
                               (size_t)outW * 4) != 0;
                    if (diff) {
                        if (y0 < 0) y0 = y;
                        y1 = y;
                    } else if (y0 >= 0) {
                        bands.push_back({y0, y1 - y0 + 1});
                        y0 = -1;
                    }
                }
                if (y0 >= 0) bands.push_back({y0, y1 - y0 + 1});
                if (!bands.empty() &&
                    (int)bands.size() <= 64) {   // pathological frame: send full
                    if (FILE *f = fopen("/tmp/zion_info.pat.tmp", "wb")) {
                        int n = (int)bands.size();
                        fwrite("ZPAT", 1, 4, f);
                        fwrite(&n, 4, 1, f);
                        for (auto &bd : bands) {
                            int xywh[4] = {0, bd.y, outW, bd.h};
                            fwrite(xywh, 4, 4, f);
                            fwrite(pb + (size_t)bd.y * stride, 1,
                                   (size_t)outW * 4 * (size_t)bd.h, f);
                        }
                        fclose(f);
                        if (rename("/tmp/zion_info.pat.tmp",
                                   "/tmp/zion_info.rgba") == 0)
                            published = true;
                    }
                } else if (bands.empty()) {
                    published = true;   // identical: nothing to publish at all
                }
            }
            if (!published) {
                if (FILE *f = fopen("/tmp/zion_info.rgba.tmp", "wb")) {
                    const size_t bytes = (size_t)stride * outH;
                    bool ok = fwrite(zf.infoOverlay >= 2 ? "ZIN2" : "ZINF",
                                     1, 4, f) == 4 &&
                              fwrite(&outW, 4, 1, f) == 1 &&
                              fwrite(&outH, 4, 1, f) == 1 &&
                              fwrite(&stride, 4, 1, f) == 1;
                    if (ok && zf.infoOverlay >= 2)
                        ok = fwrite(&level, 4, 1, f) == 1;
                    if (ok)
                        ok = fwrite(cairo_image_surface_get_data(s),
                                    1, bytes, f) == bytes;
                    if (fclose(f) != 0) ok = false;
                    if (!ok || rename("/tmp/zion_info.rgba.tmp",
                                      "/tmp/zion_info.rgba") != 0)
                        fprintf(stderr, "shell: info card publication failed: %s\n",
                                strerror(errno));
                } else {
                    fprintf(stderr, "shell: cannot create info card: %s\n",
                            strerror(errno));
                }
            }
            // This card becomes the reference the next update diffs against.
            if (prevCard) cairo_surface_destroy(prevCard);
            prevCard = zf.infoOverlay < 2 && zf.infoPlane > 0 ? s : nullptr;
            prevLevel = level;
            if (prevCard) s = nullptr;
            tWrite = now_ms() - tW0;
        } else {
            fprintf(stderr, "shell: info card surface %dx%d failed\n", outW,
                    outH);
        }
        if (s) cairo_surface_destroy(s);
    }
    if (zf.infoOverlay <= 0) {
        const std::string ass = info_card_ass(c, level);
        if (FILE *f = fopen("/tmp/zion_info.ass", "wb")) {
            fwrite(ass.data(), 1, ass.size(), f);
            fclose(f);
        }
    }
    fprintf(stderr, "shell: info card (level %d) -> %s\n", level,
            zf.infoOverlay > 0 ? "/tmp/zion_info.rgba" : "/tmp/zion_info.ass");
    fprintf(stderr,
            "shell: card timing L%d: data %.1f ms (one IPC round-trip %.1f ms), "
            "paint %.1f ms, write %.1f ms\n",
            level, tData1 - tCard0, ipcOneMs, tPaint, tWrite);
}

static int runPlayerChild(ShellCtx &ctx, int panelW, int panelH) {
    const char *file = ctx.playerFile;
    if (!file || !file[0]) {
        fprintf(stderr, "shell: no player file armed (--player-file <path>)\n");
        return -1;
    }
    // A PLEX ROW: `file` stays the database key (progress, titles, resume) and
    // `media` is the stream the child opens. Everything that has to READ the
    // content — ffprobe, mpv — uses media; everything that has to REMEMBER it
    // uses file.
    const char *media = ctx.playerUrl.empty() ? file : ctx.playerUrl.c_str();
    const char *hdr = ctx.playerHdr.empty() ? nullptr : ctx.playerHdr.c_str();
    if (media != file)
        fprintf(stderr, "shell: plex direct play -> %s\n", media);
    // OUTPUT POLICY: the SAME geometry and depth the shell's own screens use
    // (kOutW/kOutH), at the source rate. One output configuration for the whole
    // product means a play/Home cycle never changes the display, which is what
    // used to leave the sink showing black after playback. Without ZION_PRESENT
    // the VO does not use the presenter at all — it falls back to mpv's own DRM
    // path and the connector's preferred mode.
    setenv("ZION_PRESENT", "kms", 1);
    // THE SIZE THE PRESENTER IS ACTUALLY DRIVING, not a constant: a display
    // whose chosen mode is 4096x2160 (DCI 4K) must get a player that agrees,
    // or the VO negotiates a different timing than the shell had on the glass.
    {
        char wbuf[16], hbuf[16];
        const int ow = ctx.kms.ready() && ctx.kms.width() > 0
                           ? ctx.kms.width() : kOutW;
        const int oh = ctx.kms.ready() && ctx.kms.height() > 0
                           ? ctx.kms.height() : kOutH;
        snprintf(wbuf, sizeof wbuf, "%d", ow);
        snprintf(hbuf, sizeof hbuf, "%d", oh);
        setenv("ZION_PRESENT_W", getenv("SH_OUT_W") ? getenv("SH_OUT_W") : wbuf, 1);
        setenv("ZION_PRESENT_H", getenv("SH_OUT_H") ? getenv("SH_OUT_H") : hbuf, 1);
    }
    // OUTPUT BUFFERING. The KMS presenter flips between scanout buffers; with
    // TWO, beginFrame() cannot start the next frame until the previous flip
    // retires, so any jitter (a late flip, a scheduler/ioctl hiccup, telemetry
    // on the core thread) that pushes a frame past the vblank becomes a DROPPED
    // frame even though the mean render work fits the period. THREE keep one
    // buffer free and decouple the renderer from the flip; a late flip then
    // costs one presentation slot, not a stalled render.
    //
    // CMA is the only constraint: each 4K AFBC 10-bit scanout buffer is ~33 MB.
    // The old "three leave CmaFree at 0 kB" measurement predates this image's
    // cma=1G; measured during a 4K DV FEL film on this build CmaFree is
    // ~532 MB, so three is safe. The guard keeps a small-CMA board from
    // freezing on the next allocation: below ~256 MB free, fall back to two.
    // An explicit ZION_PRESENT_BUF in the environment always wins.
    if (!getenv("ZION_PRESENT_BUF")) {
        long cmaFreeKb = -1;
        FILE *mc = fopen("/proc/meminfo", "r");
        if (mc) {
            char line[128];
            while (fgets(line, sizeof line, mc))
                if (sscanf(line, "CmaFree: %ld kB", &cmaFreeKb) == 1) break;
            fclose(mc);
        }
        const bool room = cmaFreeKb < 0 || cmaFreeKb > 262144;
        setenv("ZION_PRESENT_BUF", room ? "3" : "2", 1);
        fprintf(stderr, "shell: present buffers=%s (CmaFree %ld kB)\n",
                getenv("ZION_PRESENT_BUF"), cmaFreeKb);
    }
    // Both presenters and mpv's pacing must use the actual selected output,
    // including the unchanged fallback when the sink has no matching mode.
    {
        char hz[32];
        snprintf(hz, sizeof hz, "%.3f", ctx.outputHz > 0.0 ? ctx.outputHz : 60.0);
        setenv("ZION_PRESENT_HZ", hz, 1);
        setenv("SH_DISPLAY_FPS", hz, 1);
        fprintf(stderr, "shell: player output %.3f Hz\n", atof(hz));
    }
    // The same settings the VO reads; the child inherits them.
    // Zero-copy is the default — for TEN-BIT sources. An 8-bit source cannot
    // use it (see source_is_8bit): it is converted to P010 and uploaded, which
    // is the path the DV/HDR discs already use. SH_ZC=0/1 still forces either
    // route by hand for an A/B.
    const bool eightBit = source_is_8bit(media, hdr);
    {
        const char *zc = getenv("SH_ZC");
        const int want = (zc && *zc) ? (atoi(zc) != 0)
                                     : (eightBit ? 0 : 1);
        setenv("ZION_ZC", want ? "1" : "0", 1);
    }
    // DV compose when the file carries an RPU. Respect an external ZION_DV so the
    // DV mapping (1), the FEL residual (2 = mapping only) and the plain
    // BT.2020 path (0) can be measured separately.
    if (!getenv("ZION_DV")) setenv("ZION_DV", "1", 1);
    // Per-frame GPU time for the Device panel and the fact line. The presenter
    // already glFinish()es before the flip, so this adds no work that matters.
    setenv("ZION_GTIME", "1", 1);
    // Per-operation histograms, published at GET /profile. DIAGNOSTIC ONLY, so it
    // is opt-in: a normal playback run must not write files or print a line to
    // the journal every 120 frames. Set ZION_PROFILE=1 (=2 adds stage-exclusive
    // GPU times) in the unit environment to measure.
    // (The facts file below is different: it is the VO->shell channel and is
    // always published.)
    if (!getenv("ZION_CTL")) setenv("ZION_CTL", "/dev/shm/zion_ctl", 1);
    // THE STATUS FILES LIVE ON TMPFS. The VO rewrites zion_facts through a
    // tmp-file + rename at the top of every frame, and the profiler publishes
    // zion_profile.json the same way every 120 frames — both ON THE VO THREAD.
    // On this box /tmp is ext4 (overlay) on the SD card, so each rename evicts
    // the previous inode and ext4 must flush its dirty pages before the unlink
    // returns: the VO blocks in D-state for 150-350 ms and mpv drops the frames
    // that went late (measured: avsync +0.09 s, bursts of 5-15 frames). /dev/shm
    // is tmpfs, so the same writes never touch the card. readZionFacts() and
    // GET /profile read these same paths.
    if (!getenv("ZION_FACTS")) setenv("ZION_FACTS", "/dev/shm/zion_facts", 1);
    if (!getenv("ZION_PROFILE_OUT"))
        setenv("ZION_PROFILE_OUT", "/dev/shm/zion_profile.json", 1);
    // NLS comes from the store, so the page and the picture agree from the
        // first frame. SH_NLS still overrides, for A/B runs.
        {
            const char *envNls = getenv("SH_NLS");
            const int on = envNls ? (atoi(envNls) != 0)
                                  : (ctx.router.get("geo.nls") > 0.5);
            setenv("ZION_NLS", on ? "1" : "0", 1);
            ctl_set("nls", on);
        }
    // Seed every live row from the store before the first frame. Without
    // this the VO ran its own defaults (deband off at 10-bit) while the page
    // showed the stored values — the surface and the picture disagreed.
    {
        const bool enabled = ctx.router.get("zion.enabled") > 0.5;
        const int mode = (int)(ctx.router.get("zion.toneMode") + 0.5);
        ctl_set("dv", 1);
        ctl_set("deband", ctx.router.get("postfx.deband") > 0.5 ? 1 : 0);
        ctl_set("mc", ctx.router.get("postfx.mc") > 0.5 ? 1 : 0);
        ctl_set("tone", ctx.router.get("hdr.toneMap") > 0.5 ? 1 : 0);
        ctl_set("dither", 0);
        ctl_set("auto", (enabled && mode == 2) ? 1 : 0);
        ctl_set("grade", (enabled && mode != 0) ? 1 : 0);
        // POLICY P2: EVERY title playback starts with MMR 96 and the grade LUT
        // at 96. The user may change either mid-film; the next playback resets.
        // The store is updated too (silently, so the INI keeps the user's last
        // value) or the page would show a value the renderer is not running.
        ctx.router.set_silent("zion.mmrLut", 96);
        ctx.router.set_silent("zion.gradeLut", 96);
        ctl_set("mmr", 96);
        ctl_set("dith10", ctx.router.get("out.dither10") > 0.5 ? 1 : 0);
        // The user's own axis: the rail trims and the chroma tuner. Seeded
        // from the store for the same reason as everything above.
        ctl_set("exp", ctl_round(ctx.router.get("hdr.exposureTrim")));
        ctl_set("nits", ctx.router.get("hdr.sdrNits"));
        ctl_set("shadow", ctl_round(ctx.router.get("hdr.shadowLift")));
        ctl_set("punch", ctl_round(ctx.router.get("hdr.punch")));
        ctl_set("hidesat", ctx.router.get("hdr.hiDesat"));
        ctl_set("gamut", ctx.router.get("hdr.gamutCap"));
        ctl_set("gout", ctl_round(ctx.router.get("hdr.outputGamut")));
        // DISPLAY TARGET: read by libzion_render itself (player child only).
        ctl_set("disptransfer", ctl_round(ctx.router.get("hdr.transfer")));
        ctl_set("dispblack", ctx.router.get("hdr.blackNits"));
        ctl_set("srcpass", ctx.router.get("hdr.hdrPass") > 0.5 ? 1 : 0);
        ctl_set("gradepass",
                ctx.router.get("zion.debugCopyShaders") > 0.5 ? 1 : 0);
        ctl_set("chroma",
                (int)(ctx.router.get("zion.chromaMode") + 0.5) == 2 ? 0 : 1);
        ctl_set("cneutral", ctx.router.get("zion.chN"));
        ctl_set("cfire", ctx.router.get("zion.chF"));
        ctl_set("cknee", ctx.router.get("zion.chromaKnee"));
        ctl_set("cskin", ctx.router.get("zion.skin"));
        ctl_set("glut", ctl_round(ctx.router.get("zion.gradeLut")));
        for (const auto &setting : ctx.router.snapshot())
            if (const char *control = player_detail_control(setting.key))
                ctl_set(control, setting.value);
        ctx.playerInfoReq.store(ctx.router.get("out.showStats") > 0.5 ? 1 : 0);
    }
    // Subtitle placement: mpv starts at sub-pos 100 (--no-config) and the
    // publish loop takes it from there, once the VO has measured a block.
    {
        const char *sp = getenv("SH_SUBPLACE");
        ctx.subPlace = !(sp && atoi(sp) == 0);
        ctx.subPos = 100.0;        // --no-config: mpv starts at its default
        ctx.subAuthored = -1;      // measured once, from a frame at sub-pos 100
        ctx.subFrameGate = 0;
        ctx.subTrackId = -1;
    }
    const char *mpv = getenv("SH_MPV");
    if (!mpv) mpv = "/opt/unplugged-sdk/arm64/bin/mpv";
    // The UI phase's size is not the video output: the presenter is told
    // 3840x2160 above, and the child's own initial DRM mode must agree or the
    // connector is set to 3440 briefly before the presenter's modeset.
    (void)panelW;
    (void)panelH;
    char mode[64];
    // The child's own DRM mode must be the one the shell is driving, or the
    // display flips between two timings at every handover.
    snprintf(mode, sizeof mode, "--drm-mode=%dx%d",
             ctx.kms.ready() && ctx.kms.width() > 0 ? ctx.kms.width() : kOutW,
             ctx.kms.ready() && ctx.kms.height() > 0 ? ctx.kms.height() : kOutH);
    // Unattended runs bound the child (SH_PLAYER_SECONDS); interactively it
    // runs until the user quits mpv.
    const char *secs = getenv("SH_PLAYER_SECONDS");
    char secbuf[32] = {0};
    if (secs) snprintf(secbuf, sizeof secbuf, "%s", secs);
    char ipcArg[128];
    snprintf(ipcArg, sizeof ipcArg, "--input-ipc-server=%s", ctx.sockPath);
    // SH_HWDEC: rkmpp (zero-copy dmabuf) or rkmpp-copy (software P010 frames,
    // which is what the subtitle filter needs).
    char hwArg[64];
    {
        const char *hw = getenv("SH_HWDEC");
        // An 8-bit source needs frames in system memory so mpv converts them to
        // P010 for the upload path; rkmpp would hand the VO an NV12 dmabuf the
        // zero-copy importer cannot read.
        const char *def = eightBit ? "rkmpp-copy" : "rkmpp";
        snprintf(hwArg, sizeof hwArg, "--hwdec=%s", (hw && *hw) ? hw : def);
    }
    unlink(ctx.sockPath);
    // 4 (timeout) + 12 flags + the file + NULL: 24 leaves room for the next
    // flag without a silent overflow.
    // RESUME. The library has stored the position all along (that is what
    // CONTINUE is built from and what save_state() keeps up to date); the
    // player simply never asked for it, so every title started at 00:00.
    // Opened HERE because the position has to be known before the argv is
    // built; the same handle saves the state while playing.
    Catalog lib;
    double resumeAt = 0.0;
    {
        const char *home = getenv("HOME");
        const std::string db = std::string(home ? home : ".") +
                               "/.unplugged_mpv/library.db";
        if (!lib.open(db)) {
            fprintf(stderr, "shell: library db: %s\n", db.c_str());
        } else {
            for (const Item &it : lib.items()) {
                if (it.path != file) continue;
                // Only a real "in progress" point resumes: past the opening
                // seconds, not finished, and not a title the user marked
                // watched (that belongs to WATCHED, which starts over).
                if (it.pos > 10.0 && !it.watched &&
                    (it.duration <= 0 || it.pos < it.duration - 60.0))
                    resumeAt = it.pos;
                break;
            }
        }
    }
    char resumeArg[64] = {0};
    if (resumeAt > 0.0) {
        // A couple of seconds of run-up, as every player does.
        const double at = resumeAt > 3.0 ? resumeAt - 2.0 : 0.0;
        snprintf(resumeArg, sizeof resumeArg, "--start=%.3f", at);
        fprintf(stderr, "shell: resume at %.1fs (saved %.1fs)\n", at, resumeAt);
    }
    char *args[40];   // room for resume + header + bluray + keep-open
    int n = 0;
    if (secs) {
        args[n++] = (char *)"timeout";
        args[n++] = (char *)"-k";
        args[n++] = (char *)"3";
        args[n++] = secbuf;
    }
    args[n++] = (char *)mpv;
    args[n++] = (char *)"--no-config";
    // A Plex stream needs its token; mpv passes these on every HTTP request,
    // so range seeks carry it too.
    char hdrArg[1024] = {0};
    if (hdr && *hdr) {
        snprintf(hdrArg, sizeof hdrArg, "--http-header-fields=%s", hdr);
        args[n++] = hdrArg;
    }
    args[n++] = (char *)"--vo=zion";
    // AUTO-NEXT: park on the last frame so the countdown can be drawn over the
    // picture instead of a bare status screen. Only armed when a next episode
    // exists in the same season AND the setting is on (see the launch capture).
    if (ctx.autoChainOk) args[n++] = (char *)"--keep-open=yes";
    if (resumeArg[0]) args[n++] = resumeArg;   // resume where CONTINUE left off
    args[n++] = hwArg;
    args[n++] = (char *)"--gpu-context=drm";
    args[n++] = mode;
    args[n++] = ipcArg;
    // The audio rows are the point of this path: let mpv own the output device.
    // ALSA directly, NOT pipewire. This board's HDMI receiver reports no ELD,
    // so WirePlumber never creates an HDMI sink and PipeWire exposes only a
    // "Dummy Output"; mpv opened it successfully and played into nothing, and
    // alsa (whose "default" pipewire-alsa also points at that server) was
    // never reached. The devices are defined in /etc/asound.conf: "spdif_hbr"
    // for bitstream (IEC958 subframes, non-audio status, HDMI HBR packing) and
    // "spdif_pcm" for decoded PCM. HDMI-A-1 is hdmi0 on this carrier;
    // SH_AUDIO_DEVICE / SH_AUDIO_PCM_DEVICE override either side.
    //
    // The sink is probed HERE, before the child exists, because the device and
    // the mode must agree: a bitstream decision on the PCM device (or the
    // reverse) is exactly the MULTI IN / white-noise failure.
    ctx.refreshSinkAudio();
    const bool launchBitstream =
        ctx.router.get("audio.mode") > 0.5 && ctx.sinkBitstream;
    const std::string launchDev = audio_play_device(launchBitstream);
    args[n++] = (char *)"--ao=alsa";
    {
        static char aoDevArg[160];
        snprintf(aoDevArg, sizeof aoDevArg, "--audio-device=alsa/%s",
                 launchDev.c_str());
        args[n++] = aoDevArg;
        fprintf(stderr, "shell: audio device %s (%s)\n", launchDev.c_str(),
                launchBitstream ? "bitstream" : "PCM");
    }
    // DEEPER AUDIO RING. mpv's default is 0.2 s. When the box stalls for a
    // couple of hundred ms (measured: bursts of 5-14 dropped video frames with
    // avsync jumping 0.15-0.48 s), the ALSA ring runs dry, mpv's clock jumps,
    // and video frames are discarded to resync — the journal shows "Audio
    // device underrun detected." on the same seconds as those bursts. 0.8 s
    // absorbs the stall instead of turning it into a clock jump. Costs audio
    // latency only on start/seek, which no one perceives on a film; applies to
    // PCM and bitstream alike (the AVR holds the same amount of extra audio).
    args[n++] = (char *)"--audio-buffer=0.8";
    // PREFERENCES (Playback page): the preferred audio language. 0 = Any, so
    // mpv keeps its own choice (the original/first track). The subtitle side is
    // applied below, and a per-file remembered choice still wins over it.
    {
        const int al = (int)ctx.router.get("pb.prefAudioLang");
        if (al > 0 && al < kLangCount) {
            static char alArg[96];
            snprintf(alArg, sizeof alArg, "--alang=%s", kLangCodes[al]);
            args[n++] = alArg;
            fprintf(stderr, "shell: audio language preference %s\n",
                    kLangCodes[al]);
        }
    }
    // Frame-rate matching, the player side: the presenter drives the panel at a
    // multiple of the source rate, and mpv has to be told that rate or it paces
    // against a display it cannot see (there is no swapchain in presenter mode).
    {
        const char *fps = getenv("SH_DISPLAY_FPS");
        if (fps && *fps) {
            static char fpsArg[64];
            snprintf(fpsArg, sizeof fpsArg, "--override-display-fps=%s", fps);
            args[n++] = fpsArg;
        }
    }
    // Keep ALSA channel-map/rate negotiation, but bound PCM layouts to the
    // current sink instead of unconditionally downmixing an AVR to stereo.
    std::string channelArg = "--audio-channels=" + sink_pcm_layouts(
        ctx.sinkPcmChannels, getenv("SH_AUDIO_CHANNELS"));
    args[n++] = channelArg.data();
    // CADENCE. A 23.976 film on a 24.000 panel must drop or repeat one frame
    // every ~41.75 s for audio-sync to stay locked (measured: 12 drops in 452 s
    // on Civil War, evenly spaced). display-resample instead resamples the PCM
    // to the display rate (0.1 % pitch, inaudible) and shows every frame exactly
    // once: measured 0 drops over 95 s with total-avsync-change 0. It must NOT
    // be used with bitstream — the sink has to receive untouched frames — so
    // the passthrough path keeps audio sync.
    if (!launchBitstream) args[n++] = (char *)"--video-sync=display-resample";
    // Subtitles are drawn by vo_zion as OSD overlays (mpv -> BGRA bitmaps ->
    // libzion_render), so no --vf=sub: that filter would burn them into the
    // frame and force the copy path. The font size still applies to text subs.
    // SH_SUBS=1 restores the burn-in for an A/B (which needs the copy path).
    {
        const char *subs = getenv("SH_SUBS");
        if (subs && atoi(subs) != 0) {
            args[n++] = (char *)"--vf=sub";
        }
        args[n++] = (char *)"--sub-font-size=44";
    }
    // The subtitle this title had last time. --no-config means mpv would
    // otherwise start from its own default and forget the person's choice.
    // Priority: "Never" (a hard global off) > the per-file remembered choice >
    // the Playback preferences ("Always" or Auto + preferred language).
    {
        const int mode = (int)ctx.router.get("pb.prefSubs");   // 0 auto 1 on 2 off
        const int sl = (int)ctx.router.get("pb.prefSubLang");
        const bool haveLang = sl > 0 && sl < kLangCount;
        std::string lang;
        bool off = false;
        if (mode == 2) {
            args[n++] = (char *)"--sid=no";
            fprintf(stderr, "shell: subtitles off (preference)\n");
        } else if (sub_choice_load(file, &lang, &off)) {
            static char subArg[96];
            if (off) {
                args[n++] = (char *)"--sid=no";
            } else if (!lang.empty() && lang != "none") {
                snprintf(subArg, sizeof subArg, "--slang=%s", lang.c_str());
                args[n++] = subArg;
            }
            fprintf(stderr, "shell: subtitles -> %s (remembered)\n",
                    off ? "off" : lang.c_str());
        } else if (mode == 1) {                // Always
            static char slArg[96];
            snprintf(slArg, sizeof slArg, "--slang=%s",
                     haveLang ? kLangCodes[sl] : "*");
            args[n++] = slArg;
            // Fall back to any subtitle when the preferred language is absent.
            // (Do NOT set subs-with-matching-audio=no: measured on mpv 0.42 it
            // SUPPRESSES same-language subtitles, which is the opposite of
            // "Always". The default "yes" is what keeps them on.)
            args[n++] = (char *)"--subs-fallback=yes";
            fprintf(stderr, "shell: subtitles -> %s (preference)\n",
                    haveLang ? kLangCodes[sl] : "any");
        } else if (haveLang) {                 // Auto + a language
            static char slArg[96];
            snprintf(slArg, sizeof slArg, "--slang=%s", kLangCodes[sl]);
            args[n++] = slArg;
            fprintf(stderr, "shell: subtitles prefer %s (auto)\n",
                    kLangCodes[sl]);
        }
    }
    // A title that lives inside a disc image is opened through libbluray, not as
    // a bare stream: the PLAYLIST carries what the .m2ts cannot — the chapter
    // marks (Troy: 13 of them, none in the stream), the real stream list, and
    // the feature's own duration. Every disc in the library contributes exactly
    // one indexed stream, so the disc's longest title IS the item being played.
    //
    // TWO EXCEPTIONS, both measured on this drive:
    //  - .iso: the library item IS the image; libbluray can open it as a
    //    device (tested: it lists the playlist and plays).
    //  - a BDMV folder that still carries an AACS/ directory: libbluray refuses
    //    the whole disc ("No valid AACS configuration files found" / "missing
    //    config file") even when the backup's streams are DECRYPTED and
    //    readable (ffprobe reads them). Play the chosen stream directly instead
    //    of bouncing to Home. A truly encrypted disc is never indexed at all
    //    (library.py checks the stream's TS sync before adding the title).
    std::string discRoot;
    bool isIso = false;
    {
        std::string lower = file;
        for (auto &c : lower) c = (char)tolower((unsigned char)c);
        if (lower.size() > 4 &&
            lower.compare(lower.size() - 4, 4, ".iso") == 0)
            isIso = true;
        const size_t at = lower.find("/bdmv/stream/");
        if (at != std::string::npos) {
            const size_t bdmv = lower.rfind("/bdmv/", at);
            if (bdmv != std::string::npos)
                discRoot = std::string(file).substr(0, bdmv);
        }
    }
    bool discAacs = false;
    if (!discRoot.empty())
        discAacs = access((discRoot + "/AACS").c_str(), F_OK) == 0;
    static char devArg[1024];
    if (isIso) {
        snprintf(devArg, sizeof devArg, "--bluray-device=%s", file);
        args[n++] = devArg;
        args[n++] = (char *)"bd://";
        fprintf(stderr, "shell: ISO disc -> bd:// (device %s)\n", file);
    } else if (!discRoot.empty() && !discAacs) {
        snprintf(devArg, sizeof devArg, "--bluray-device=%s", discRoot.c_str());
        args[n++] = devArg;
        args[n++] = (char *)"bd://";
        fprintf(stderr, "shell: disc title -> bd:// (device %s)\n",
                discRoot.c_str());
    } else {
        if (!discRoot.empty())
            fprintf(stderr,
                    "shell: AACS metadata present; playing the stream directly "
                    "(libbluray refuses this disc): %s\n", file);
        args[n++] = (char *)media;
    }
    args[n] = nullptr;
    // The renderer is per-process (the shell spawns one mpv per file). Tell it
    // which DV profile this source is: for P5 its plane is IPTPQc2 and the
    // feature tile must compose the RPU before the grade models read the scene.
    // Set it for EVERY file so a previous title's profile cannot leak in.
    {
        char dvEnv[16];
        bool pqHevc = false;
        snprintf(dvEnv, sizeof dvEnv, "%d", probe_dv_profile(media, hdr, &pqHevc));
        setenv("ZION_DV_PROFILE", dvEnv, 1);
        ctx.dvProfile = atoi(dvEnv);
        ctx.sourceHdr10Plus = false;
        ctx.sourceHdrProbeOk = false;
        ctx.playerSignal = SignalInfo();
        ctx.playerSignalAt = -1e9;
        if (pqHevc && ctx.dvProfile == 0)
            ctx.sourceHdr10Plus = probe_hdr10plus(media, hdr, &ctx.sourceHdrProbeOk);
    }
    // POLICY P1: ANY Dolby Vision Profile 7 title runs with deband OFF. The
    // FEL compose already spends the frame budget; a deband pass here is the
    // difference between fitting and dropping. The row is LOCKED for the
    // title — every set returns ROUTER_LOCKED — and the user's stored value
    // comes back when the child exits.
    if (ctx.dvProfile == 7) {
        ctx.policyDebandSaved = (int)(ctx.router.get("postfx.deband") + 0.5);
        ctx.policyDeband = true;
        if (ctx.router.set_policy_override("postfx.deband", 0, "DV P7") != ROUTER_OK)
            fprintf(stderr, "shell: cannot enforce DV P7 deband policy\n");
        ctl_set("deband", 0);
        fprintf(stderr,
                "shell: DV P7 — deband off and locked for this title\n");
    }
    struct HandoffDirectory {
        char path[64] = "/dev/shm/unplugged-display-XXXXXX";
        bool created = false;
        ~HandoffDirectory() {
            if (!created) return;
            for (const char *name : {"ready", "ready.tmp", "done", "done.tmp"}) {
                const std::string file = std::string(path) + "/" + name;
                if (unlink(file.c_str()) != 0 && errno != ENOENT)
                    fprintf(stderr, "shell: handoff cleanup %s: %s\n",
                            file.c_str(), strerror(errno));
            }
            if (rmdir(path) != 0 && errno != ENOENT)
                fprintf(stderr, "shell: handoff directory cleanup: %s\n", strerror(errno));
        }
    } handoff;
    if (!mkdtemp(handoff.path)) {
        perror("shell: display handoff directory");
        return -1;
    }
    handoff.created = true;
    if (unlink("/tmp/zion_info.rgba") != 0 && errno != ENOENT)
        fprintf(stderr, "shell: cannot discard previous player's info card: %s\n",
                strerror(errno));
    pid_t pid = fork();
    if (pid == 0) {
        // THE PLAYER'S STDERR GOES TO TMPFS, NOT THE JOURNAL. The MPP parser
        // prints "Skipping NAL unit 63" for every filler NAL — measured ~130
        // lines/s on a DV FEL remux, 118k lines in 15 minutes. With the unit's
        // stderr going to journald on the SD card that is a card writer inside
        // playback (forbidden) and a syscall storm on the decoder thread: it
        // lands on the same seconds as the audio underruns and the frame-drop
        // bursts. Keep the log for diagnosis, but in RAM, where it can neither
        // stall the decoder nor wear the card. The shell's own stderr stays.
        int lf = open("/dev/shm/unplugged-player.log",
                      O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (lf >= 0) {
            dup2(lf, STDOUT_FILENO);
            dup2(lf, STDERR_FILENO);
            if (lf > STDERR_FILENO) close(lf);
        }
        setenv("ZION_HANDOFF_DIR", handoff.path, 1);
        // The player child's VO cannot call zion_render_set_display(), so the
        // RENDERER reads the display-target keys from the control file. This
        // flag marks the child; the shell's VP renderer must not poll a file
        // a previous playback left behind.
        setenv("ZION_CTL_DISPLAY", "1", 1);
        execvp(args[0], args);
        _exit(127);
    }
    if (pid < 0) {
        perror("shell: fork");
        return -1;
    }
    // Stay in the process while the file plays: the page keeps working, and
    // the Playback rows are populated from mpv over the IPC socket.
    ctx.playerAlive.store(true);
    ctx.screenHome = false;
    ctx.ipc.open(ctx.sockPath, 8000);
    ctx.router.set_player_hook(playerHook, &ctx);
    probe_audio_meta(media, hdr);
    fprintf(stderr, "shell: player ipc %s\n", ctx.ipc.ok() ? "connected" : "UNAVAILABLE");
    // THE STORED BITSTREAM CHOICE BELONGS TO THIS CHILD. The router's hook only
    // fires when a row CHANGES, so a fresh mpv started in PCM even with
    // Bitstream on — after a boot, the first title was decoded while the page
    // said Bitstream. Apply it once here; a later toggle still goes the normal
    // way through playerHook.
    // The late-EDID case is handled BEFORE the fork (the AO device has to
    // match the mode), so this block only applies the stored choice.
    // Per FILE: a resume arm left over from the previous title must not fire.
    // Set here, BEFORE the block below can arm it — the per-file reset further
    // down runs after this and would otherwise wipe the arm.
    ctx.audioArmAt = -1e9;
    ctx.audioReprimeAfterSeek = false;
    ctx.launchAt = now_ms();
    if (ctx.ipc.ok()) {
        const bool want = ctx.router.get("audio.mode") > 0.5;
        if (want && !ctx.sinkBitstream) {
            // The user wants bitstream; the sink has not advertised a format
            // it could decode. PCM is the setting that always makes sound.
            ctx.setAudioNote(
                "display reports LPCM only — playing PCM (this output has not "
                "advertised any compressed audio format)");
            fprintf(stderr, "shell: bitstream wanted, sink says LPCM only — "
                            "this file plays PCM\n");
        }
        const std::string list = spdif_list(ctx.sinkFormats);
        // A RESUMED FILE IS NOT ARMED YET. `--start=` is a seek, and a seek into
        // a DTS-HD MA stream hands spdifenc an HD extension frame without its
        // core: the muxer fails, the chain wedges and the first seconds of
        // every resumed title are silent (measured 4/4 today, each costing a
        // 4 s rescue). Start decoded, then open the passthrough output once the
        // stream has settled — the same sequence a PCM -> Bitstream toggle is.
        if (want && !list.empty() && resumeAt > 0.0) {
            ctx.audioArmAt = now_ms() + 1200.0;
            fprintf(stderr,
                    "shell: resume — passthrough deferred until the stream "
                    "settles [%s]\n", list.c_str());
        } else {
            ctx.ipc.set_string("audio-spdif",
                               (want && !list.empty()) ? list.c_str() : "");
            if (want && !list.empty())
                fprintf(stderr,
                        "shell: bitstream carried into the new player [%s]\n",
                        list.c_str());
        }
    }
    ctx.userAudioPick.store(false);
    // RESUME STATE. The library's CONTINUE row is `pos > 5 && last_played > 0`,
    // and only the OLD shell ever wrote it (on mpv's end-file). Nothing played
    // through the product shell could appear there. The position is the user's
    // data, not a shutdown detail — but the database is ON THE SD CARD, so it is
    // committed on PAUSE, on stop/exit (below) and on a 5-minute checkpoint, not
    // from the playback path every few seconds.
    bool wasPaused = false;
    double lastPos = -1.0, lastDur = 0.0, lastSaveAt = now_ms();
    // A title at the end is FINISHED, not "watched": WATCHED no longer exists
    // as a state, so finishing clears the position and the title returns to
    // NEW. The detection itself is unchanged (last 30 s or 90% of a long film).
    auto finished_now = [](double pos, double dur) {
        if (dur <= 0) return false;
        return (dur - pos) <= 30.0 || (pos / dur >= 0.9 && dur >= 300.0);
    };
    auto save_state = [&](double pos, double dur) {
        if (pos < 0) return;
        if (dur <= 0) dur = lastDur;
        lib.save_state(file, finished_now(pos, dur) ? 0.0 : pos, dur);
    };
    double lastPublish = -1e9;
    double quitAt = -1.0;   // graceful "quit" sent, fallback SIGTERM deadline
    // Per FILE, not per process: the audio rescue must be available again for
    // the next title even when the previous one needed it.
    ctx.audioStuckChecks = 0;
    ctx.audioRescueStage = 0;
    ctx.audioReinitAt = -1e9;
    // The subtitle track id we last saw selected on THIS file, so a change is
    // caught exactly once (the first read is mpv's own default).
    std::string subSidSeen;
    // One default-audio decision per file, once the file has actually loaded
    // (duration known) — before that the track list is still arriving.
    bool autoAudioDone = false;
    // INFO overlay (native overlay when the VO supports it, ASS otherwise; see
    // writePlayerInfo).
    int infoLevel = 0;
    double infoUntil = 0;
    double infoPaintedAt = 0;   // last live repaint of the card
    int infoRev = 0;            // repaint counter the VO reloads on
    bool returnHome = true, displayReturned = false;
    // What the card currently SHOWS, so a repaint only happens when one of
    // these moved. Repainting on a timer alone cost the decoder a core.
    float infoPeakShown = -1;
    long long infoDropsShown = -1;
    double infoPosShown = 0;
    // Presenter memory: the shell's two 4K scanout buffers are dead weight the
    // moment the film's own presenter is on the glass. They are freed only
    // after the CRTC has stopped scanning them (never before — that would pull
    // the transition frame out from under the display).
    bool kmsReleased = false;
    double kmsCheckedAt = 0;
    bool infoAdded = false, infoSidValid = false;
    std::string savedSid;
    auto closeInfo = [&]() {
        ZionFacts znow;
        readZionFacts(&znow);
        if (znow.infoOverlay > 0) ctl_set("info", 0);
        if (infoAdded) {
            if (infoSidValid) ctx.ipc.set_string("sid", savedSid.c_str());
            else ctx.ipc.command_async("sub-remove");
            infoAdded = false;
        }
    };
    // AUTO-NEXT countdown. The child is parked on the last frame by
    // --keep-open=yes; this counts down to the next episode and hands it to the
    // Home phase, which launches it through the same path a remote press takes
    // (so every per-file setup happens by construction).
    bool eofSeen = false;
    double countdownAt = -1.0;
    double countdownTickAt = 0.0;
    const int autoSecs =
        getenv("SH_NEXT_SECS") ? atoi(getenv("SH_NEXT_SECS")) : 5;
    HomeReturn cancelPlan, chainPlan;
    for (;;) {
        // Debounced autosave, exactly as the UI phase does it. Without this a
        // row changed WHILE A FILE PLAYS (the chroma tuner, a trim, the grade
        // LUT) reached the picture and was never written — the next launch
        // silently reverted it, which reads as "the control is not real".
        ctx.presets.tick(now_ms());
        // Deferred audio re-prime after an audio-track switch — see playerHook
        // for why the seek must not be sent at the moment of the switch.
        if (ctx.audioSeekAt > 0 && now_ms() >= ctx.audioSeekAt) {
            ctx.audioSeekAt = -1e9;
            // A ZERO-DISTANCE SEEK IS THE WRONG RE-PRIME FOR BITSTREAMED AUDIO.
            // It restarts the demuxer mid-stream; DTS-HD MA then arrives without
            // its header ("[ffmpeg] spdif: stray DTS-HD frame"), the muxer
            // errors and the chain wedges — measured headlessly on bd://: the
            // same switch re-inits cleanly but wedges with the seek. Close and
            // reopen the output instead, which is what a PCM -> Bitstream
            // toggle does by hand. Decoded audio keeps the seek: there the
            // decoder is what waits for a sync point.
            if (ctx.router.get("audio.mode") > 0.5) {
                ctx.ipc.set_string("audio-spdif", "");
                ctx.audioReinitAt = now_ms() + 400.0;
            } else {
                ctx.ipc.seek(0.0, true, true);
            }
        }
        // (The wedge watchdog below covers switches AND launch; the old per-switch
        // check duplicated it and would have pre-empted the staged retry.)
        // A DEAD AUDIO CHAIN MUST NOT HOLD THE PICTURE — AND IT MUST BE RETRIED, NOT
    // GIVEN UP ON. Bitstreaming some streams makes the spdif muxer fail ("stray
    // DTS-HD frame") and mpv parks in a seek; the SAME track then passes if the
    // audio output is re-initialised, which is what toggling PCM -> Bitstream by
    // hand does. So: first wedge -> tear the output down and rebuild it as
    // passthrough for the same track; second wedge -> decode the file. Doing
    // only the second turned every DTS-HD MA selection into multichannel PCM
    // until the user toggled the mode themselves.
        {
            static double lastAudioWatch = -1e9;
            if (ctx.ipc.ok() && ctx.audioRescueStage < 2 &&
                now_ms() - lastAudioWatch > 2000.0) {
                lastAudioWatch = now_ms();
                std::string seeking, paused, aid;
                const bool gotS = ctx.ipc.get_string("seeking", &seeking);
                const bool gotP = ctx.ipc.get_string("pause", &paused);
                if (gotS && gotP && seeking == "true" && paused != "true") {
                    if (++ctx.audioStuckChecks >= 3) {
                        ctx.audioStuckChecks = 0;
                        ctx.ipc.get_string("aid", &aid);
                        const bool wantBitstream =
                            ctx.router.get("audio.mode") > 0.5;
                        if (ctx.audioRescueStage == 0 && wantBitstream) {
                            // STAGE 1: full re-init of the passthrough chain.
                            ctx.audioRescueStage = 1;
                            ctx.ipc.set_string("audio-spdif", "");
                            ctx.audioReinitAt = now_ms() + 400.0;
                            fprintf(stderr,
                                    "shell: audio wedged — re-initialising "
                                    "passthrough for track %s\n", aid.c_str());
                        } else {
                            // STAGE 2: it wedged again. Decode this file.
                            ctx.audioRescueStage = 2;
                            ctx.ipc.set_string("audio-spdif", "");
                            if (aid != "no" && aid != "auto")
                                ctx.ipc.set_string("aid", aid.c_str());
                            ctx.ipc.seek(0.0, true, true);
                            ctx.setAudioNote(
                                "Passthrough failed for this track — decoding "
                                "it instead");
                            fprintf(stderr,
                                    "shell: audio passthrough failed twice — "
                                    "decoding track %s\n", aid.c_str());
                        }
                    }
                } else {
                    ctx.audioStuckChecks = 0;
                }
            }
        }
        // Stage 1's second half: reopen as passthrough and re-select the track. NO
        // SEEK — see the note above: the seek is what breaks DTS-HD MA framing.
        if (ctx.audioReinitAt > 0 && now_ms() >= ctx.audioReinitAt) {
            ctx.audioReinitAt = -1e9;
            const std::string list = spdif_list(ctx.sinkFormats);
            ctx.ipc.set_string("audio-spdif", list.c_str());
            std::string aid;
            if (ctx.ipc.get_string("aid", &aid) && aid != "no" &&
                aid != "auto")
                ctx.ipc.set_string("aid", aid.c_str());
        }
        // ON-DEMAND VIDEO PROCESSOR: a page request for VP ends the player
        // child; its exit returns the process to shellPhase, which owns the
        // capture/VP pipeline. A Player request here is a no-op.
        //
        // The page's Home button sends the NAV action "home" whenever it does
        // not yet know that a file is playing (duration not published). In the
        // player that action used to be queued for a library that is not
        // running, so the button did nothing at all. Here it means what the
        // user meant: stop the file and go Home. Nav actions are drained either
        // way — they have no meaning while a file plays, and leaving them
        // queued made the library selection jump on the way back.
        bool wantOther = false;
        {
            std::lock_guard<std::mutex> lk(ctx.navMu);
            bool wantHome = false;
            for (const auto &a : ctx.navQ) {
                if (a == "home") wantHome = true;
                else if (a == "info") { /* INFO/OSD removed: the key is dead */ }
                else wantOther = true;
            }
            ctx.navQ.clear();
            if (wantHome) ctx.modeReq.store(3);
        }
        // AUTO-NEXT. mpv is parked on the episode's last frame. Poll it here
        // (keep-open means the child does not exit by itself), then either run
        // the countdown or hand the plan to the Home phase.
        if (ctx.autoChainOk && !eofSeen && ctx.ipc.ok()) {
            std::string eof;
            if (ctx.ipc.get_string("eof-reached", &eof) && eof == "yes") {
                eofSeen = true;
                save_state(lastPos, lastDur);
                // Cancel lands in TV Shows with this show selected — the user
                // may want something else entirely.
                cancelPlan = HomeReturn{};
                cancelPlan.valid = true;
                cancelPlan.view = 1;
                cancelPlan.kind = HomeReturn::SHOW;
                cancelPlan.showName = ctx.autoShow;
                // The chain lands on the episode list with the next episode.
                chainPlan = HomeReturn{};
                chainPlan.valid = true;
                chainPlan.view = 1;
                chainPlan.show = ctx.autoShow;
                chainPlan.season = ctx.autoSeason;
                chainPlan.kind = HomeReturn::ITEM;
                chainPlan.path = ctx.autoNextEpisode;
                countdownAt = now_ms();
                countdownTickAt = 0.0;
                fprintf(stderr,
                        "shell: episode ended — next in %d s (any key cancels)\n",
                        autoSecs);
            }
        }
        if (countdownAt >= 0.0) {
            const double now = now_ms();
            if (wantOther) {
                ctx.homeReturn = cancelPlan;
                fprintf(stderr, "shell: auto-next cancelled — back to TV Shows\n");
                ctx.ipc.command_async("quit");
                quitAt = now;
                countdownAt = -1.0;
            } else if (now - countdownAt >= autoSecs * 1000.0) {
                ctx.homeReturn = chainPlan;
                ctx.autoLaunch = true;
                fprintf(stderr, "shell: auto-next -> %s\n",
                        ctx.autoNextEpisode.c_str());
                ctx.ipc.command_async("quit");
                quitAt = now;
                countdownAt = -1.0;
            } else if (now >= countdownTickAt) {
                const int left =
                    (int)((autoSecs * 1000.0 - (now - countdownAt)) / 1000.0) + 1;
                char msg[160];
                snprintf(msg, sizeof msg,
                         "Next episode in %d…   BACK to cancel", left);
                ctx.ipc.show_text(msg, 1100);
                countdownTickAt = now + 1000.0;
            }
        }
        // INFO OSD: REMOVED. The player no longer paints a card, switches an ASS
        // overlay in, or writes info/inforev to the VO. Any value a legacy
        // client stored in out.showStats is dropped here so the state cannot
        // resurrect the feature.
        (void)ctx.playerInfoReq.exchange(-1);
        ctx.router.set_silent("out.showStats", 0);
        // PRESENTER MEMORY. Once the film's presenter has flipped its own
        // framebuffer over this CRTC, the shell's two 4K scanout buffers are
        // dead: nothing will draw into them until the player exits. Freeing
        // them returns ~2 x 39 MB to the pool, which on this box is the
        // difference between "no headroom" and "one more allocation fits".
        // The order matters and is the whole safety story: the CRTC is checked
        // first, so the transition frame is never freed while it is scanned.
        if (!displayReturned && !kmsReleased && now_ms() - kmsCheckedAt > 1000.0) {
            kmsCheckedAt = now_ms();
            if (ctx.kms.ready() && !ctx.kms.onGlass()) {
                ctx.kms.shutdown();
                kmsReleased = true;
                long cma = -1;
                if (FILE *f = fopen("/proc/meminfo", "r")) {
                    char l[128];
                    while (fgets(l, sizeof l, f))
                        if (sscanf(l, "CmaFree: %ld kB", &cma) == 1) break;
                    fclose(f);
                }
                fprintf(stderr,
                        "shell: presenter buffers released (player owns the "
                        "glass), CmaFree %ld MB\n", cma / 1024);
            }
        }
                // COALESCED SEEK. Relative seeks are resolved against a moving position
        // and a seek that arrives while another is in flight is replaced, so a
        // burst used to lose most of its presses. Take the whole accumulated
        // burst and issue ONE absolute seek once it has been quiet for 140 ms.
        {
            double delta = 0.0;
            bool due = false;
            {
                std::lock_guard<std::mutex> lk(ctx.seekMu);
                if (ctx.seekAccum != 0.0 &&
                    now_ms() - ctx.seekAskedAt > 140.0) {
                    delta = ctx.seekAccum;
                    ctx.seekAccum = 0.0;
                    due = true;
                }
            }
            if (due) {
                double pos = -1.0;
                if (ctx.ipc.ok() &&
                    ctx.ipc.get_number("time-pos", &pos) && pos >= 0) {
                    double target = pos + delta;
                    if (target < 0) target = 0;
                    if (lastDur > 0 && target > lastDur - 1.0)
                        target = lastDur - 1.0;
                    ctx.ipc.seek_async(target);
                    ctx.audioReprimeAt = now_ms();
                    ctx.audioReprimeAfterSeek = true;
                    fprintf(stderr,
                            "shell: seek %+.1fs -> %.1fs (one absolute seek)\n",
                            delta, target);
                }
            }
        }
        // A SEEK LEAVES THE SPDIF MUXER DEAD ON A BITSTREAMED DTS-HD TRACK, and
        // it must be rescued by reopening the output — a zero-distance seek only
        // re-breaks it. Do that as soon as the seek has landed instead of
        // letting the watchdog find it 4 s later. Debounced on the LAST seek so
        // dragging the seek bar produces one re-prime, not one per packet.
        if (ctx.audioReprimeAfterSeek.load()) {
            const double armedAt = ctx.audioReprimeAt.load();
            const double quiet = now_ms() - armedAt;
            std::string seeking, codec;
            const bool settled =
                !ctx.ipc.get_string("seeking", &seeking) || seeking != "true";
            // DTS only: DTS core and DTS-HD are the formats whose parser
            // resumes on an extension frame. AC-3/TrueHD seeks re-open fine,
            // and a needless reopen costs the AVR a re-lock. The codec NAME is
            // a plain string — audio-params is an object, and the IPC reader
            // cuts it at the first comma ({"samplerate":192000), so it cannot
            // be searched for "spdif-dtshd".
            const bool dts = ctx.ipc.get_string("audio-codec-name", &codec) &&
                             codec == "dts";
            // A wedged chain reports seeking=true FOREVER, so "settled" can
            // never be the only trigger; cap the wait at 1.2 s.
            if (quiet >= 700.0 && (settled || quiet >= 1200.0)) {
                ctx.audioReprimeAfterSeek = false;
                if (dts && ctx.router.get("audio.mode") > 0.5) {
                    ctx.audioStuckChecks = 0;
                    ctx.ipc.set_string("audio-spdif", "");
                    ctx.audioReinitAt = now_ms() + 300.0;
                    fprintf(stderr,
                            "shell: seek landed on a DTS bitstream — re-priming "
                            "passthrough\n");
                }
            }
        }
        // PASSTHROUGH IS ARMED LATE WHEN THE FILE RESUMES (see the launch block):
        // the resume seek's own stray HD frame would wedge the muxer, so the
        // first moments play decoded and the passthrough output is opened once
        // the stream has settled — the sequence measured not to wedge.
        if (ctx.audioArmAt.load() > 0 && now_ms() >= ctx.audioArmAt.load()) {
            std::string aparams;
            // The audio params exist once mpv has a track open: at 1.2 s the
            // decoded output is the one that opened at the resume point (the
            // passthrough was never armed), which is the state to switch from.
            const bool have = ctx.ipc.get_string("audio-params", &aparams);
            if (have) {
                ctx.audioArmAt = -1e9;
                const std::string list = spdif_list(ctx.sinkFormats);
                if (!list.empty() && ctx.router.get("audio.mode") > 0.5) {
                    ctx.ipc.set_string("audio-spdif", list.c_str());
                    fprintf(stderr,
                            "shell: resume settled — passthrough armed [%s]\n",
                            list.c_str());
                }
            } else if (!have && now_ms() - ctx.launchAt > 10000.0) {
                ctx.audioArmAt = -1e9;   // no audio output ever opened; give up
                fprintf(stderr, "shell: no audio output opened — passthrough "
                                "not armed\n");
            }
        }
        if (ctx.modeReq.load() != 0) {
            const int want = ctx.modeReq.exchange(0);
            if (want == 1) {          // Video Processor
                returnHome = false;
                // Same reason as the Home branch: read the subtitle choice
                // while the player can still answer.
                sub_choice_capture(ctx.ipc, ctx.playerFile);
                // The child owns the panel until it exits: mpv's own OSD is the
                // only way to say what is happening during the handover.
                ctx.ipc.show_text("Switching to the HDMI input…", 4000);
                ctx.ipc.command_async("quit");
                quitAt = now_ms();
            } else if (want == 3) {   // Home/library (confirmed by the page)
                returnHome = true;
                // Read the subtitle choice while the player can still answer —
                // after waitpid it is gone and the socket is dead.
                sub_choice_capture(ctx.ipc, ctx.playerFile);
                ctx.ipc.show_text("Returning to the library…", 4000);
                ctx.ipc.command_async("quit");
                quitAt = now_ms();
            }
        }
        if (!displayReturned) {
            const std::string ready = std::string(handoff.path) + "/ready";
            long owner = 0;
            if (FILE *f = fopen(ready.c_str(), "r")) {
                const int read = fscanf(f, "%ld", &owner);
                fclose(f);
                if (read == 1 && handoff_owner_is_child(owner, pid) &&
                    display_begin(ctx)) {
                    if (!ctx.kms.ready() && !ctx.kms.init(ctx.kmsCfg))
                        fprintf(stderr, "shell: player return presenter failed\n");
                    if (ctx.kms.ready() && status_frame(
                            ctx.kms,
                            returnHome ? "Returning to the library"
                                       : "Switching to the HDMI input",
                            "One moment.")) {
                        const double deadline = now_ms() + 1000.0;
                        while (!confirmed_on_glass(ctx.kms, ctx.cardFd) &&
                               now_ms() < deadline) usleep(1000);
                        if (confirmed_on_glass(ctx.kms, ctx.cardFd)) {
                            const std::string done = std::string(handoff.path) + "/done";
                            const std::string temp = done + ".tmp";
                            FILE *f = fopen(temp.c_str(), "w");
                            bool ok = f && fprintf(f, "%ld\n", owner) > 0;
                            if (f && fclose(f) != 0) ok = false;
                            if (ok && rename(temp.c_str(), done.c_str()) == 0) {
                                displayReturned = true;
                                fprintf(stderr, "shell: return banner owns scanout; player can exit\n");
                            } else {
                                fprintf(stderr, "shell: cannot acknowledge display handoff: %s\n",
                                        strerror(errno));
                            }
                        }
                    }
                }
            }
        }
        int st = 0;
        const pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == pid) {
            // A NATURAL END (EOF, and nobody asked the child to quit) moves the
            // library cursor. Any other exit — STOP, HOME, a crash — leaves the
            // launch place alone, so the finished item stays selected.
            const bool natural =
                WIFEXITED(st) && WEXITSTATUS(st) == 0 && quitAt < 0.0;
            if (natural && ctx.autoOn) {
                HomeReturn h;
                h.valid = true;
                if (ctx.autoShow.empty()) {                 // movie
                    h.view = 0;
                    if (!ctx.autoNextMovie.empty()) {
                        h.kind = HomeReturn::ITEM;
                        h.path = ctx.autoNextMovie;
                    } else {
                        h.kind = HomeReturn::FIRST;         // last -> first
                    }
                } else if (!ctx.autoNextEpisode.empty() && !ctx.autoChainOk) {
                    // A next episode exists but its source is not mounted: do
                    // not start a countdown that cannot play.
                    h.view = 1;
                    h.kind = HomeReturn::SHOW;
                    h.showName = ctx.autoShow;
                } else if (ctx.autoNextSeason > 0) {        // season done
                    h.view = 1;
                    h.show = ctx.autoShow;
                    h.season = 0;
                    h.kind = HomeReturn::SEASON;
                    h.seasonNo = ctx.autoNextSeason;
                } else if (!ctx.autoNextShow.empty()) {     // series done
                    h.view = 1;
                    h.kind = HomeReturn::SHOW;
                    h.showName = ctx.autoNextShow;
                } else {                                    // last show
                    h.view = 1;
                    h.kind = HomeReturn::FIRST;
                }
                ctx.homeReturn = h;
                fprintf(stderr,
                        "shell: natural end — library plan view=%d kind=%d\n",
                        h.view, (int)h.kind);
            }
            ctx.screenHome = returnHome;
            fprintf(stderr, "shell: player exited (%d), back to %s\n", st,
                    ctx.screenHome ? "HOME" : "VP");
            save_state(lastPos, lastDur);   // final position, even on a kill
            // The subtitle choice was already recorded when it changed (and
            // again just before the quit): the socket is dead by now.
            ctx.playerAlive.store(false);
            // Release the DV P7 policy: the row returns to the user's value.
            if (ctx.policyDeband) {
                ctx.policyDeband = false;
                ctx.router.set_policy_lock("postfx.deband", false, nullptr);
                ctx.router.set_silent("postfx.deband", ctx.policyDebandSaved);
                ctl_set("deband", ctx.policyDebandSaved);
                fprintf(stderr,
                        "shell: DV P7 policy released — deband %s\n",
                        ctx.policyDebandSaved ? "on" : "off");
            }
            ctx.ipc.close();
            publishPlayer(ctx, ctx.ipc, false, panelW, panelH);
            return st;
        }
        if (quitAt > 0 && now_ms() - quitAt > 10000.0) {
            kill(pid, SIGTERM);
            quitAt = -1.0;
        }
        if (quitAt > 0 || displayReturned) {
            usleep(10 * 1000);
            continue;
        }
        if (now_ms() - lastPublish > 400.0) {
            lastPublish = now_ms();
            // The IPC socket can die under us (a timed-out read closes it, and
            // mpv drops clients that misbehave). Without this the page froze on
            // the last published track list — the file kept playing while the
            // web said nothing was.
            if (!ctx.ipc.ok()) {
                ctx.ipc.open(ctx.sockPath, 100);
                if (ctx.ipc.ok())
                    fprintf(stderr, "shell: player ipc reconnected\n");
            }
            // Remember a subtitle change as it happens: a change is the event,
            // and doing it here means the choice survives a kill, not only a
            // clean quit.
            {
                std::string sid;
                if (ctx.ipc.get_string("sid", &sid) && !sid.empty() &&
                    sid != subSidSeen) {
                    if (!subSidSeen.empty())   // the first read is the default
                        sub_choice_capture(ctx.ipc, ctx.playerFile);
                    subSidSeen = sid;
                }
            }
            // THE DEFAULT AUDIO TRACK: preferred language, then the best codec
            // this output can actually carry (see auto_pick_audio). Runs once.
            if (!autoAudioDone && ctx.ipc.ok()) {
                double dur = 0;
                if (ctx.ipc.get_number("duration", &dur) && dur > 0) {
                    autoAudioDone = true;
                    auto_pick_audio(ctx, ctx.ipc);
                }
            }
            if (ctx.ipc.ok()) publishPlayer(ctx, ctx.ipc, true, panelW, panelH);
            // Position, for CONTINUE. RAM-only between checkpoints: the DB lives
            // on the SD card, and the player must not write it every few
            // seconds. Committed when playback pauses, on stop/exit (below),
            // and every 5 minutes — a hard power cut costs at most that much
            // progress, and a film performs no card write between checkpoints.
            if (ctx.ipc.ok()) {
                double pos = -1.0, dur = 0.0;
                if (ctx.ipc.get_number("time-pos", &pos) && pos >= 0) {
                    lastPos = pos;
                    if (ctx.ipc.get_number("duration", &dur) && dur > 0)
                        lastDur = dur;
                    std::string paused;
                    const bool isPaused =
                        ctx.ipc.get_string("pause", &paused) && paused == "yes";
                    if ((isPaused && !wasPaused) ||
                        now_ms() - lastSaveAt > 300000.0) {
                        lastSaveAt = now_ms();
                        save_state(lastPos, lastDur);
                    }
                    wasPaused = isPaused;
                }
            }
        }
        usleep(120 * 1000);
    }
}

int main(int argc, char **argv) {
    const char *playerFile = nullptr;
    bool startInPlayer = false;
    for (int i = 1; i < argc; i++) {
        if ((!strcmp(argv[i], "--player") || !strcmp(argv[i], "--player-file")) &&
            i + 1 < argc) {
            playerFile = argv[++i];
            // --player starts straight in the child; --player-file only arms it.
            if (!strcmp(argv[i - 1], "--player")) startInPlayer = true;
        }
    }

    // --sweep-settings <path> (or -): push every visible row through the router at
    // its default, min and max, and report what each one did. Headless — this is
    // the "does a control actually work" test, and it names the rows that are
    // not wired yet instead of letting them look functional.
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--sweep-settings")) continue;
        const char *path = (i + 1 < argc) ? argv[i + 1] : "-";
        FILE *f = (path[0] == '-' && path[1] == 0) ? stdout : fopen(path, "wb");
        if (!f) {
            fprintf(stderr, "shell: cannot write %s\n", path);
            return 1;
        }
        Router router;
        int curve = 7, wired = 0, notWired = 0, gated = 0, skipped = 0;
        fputs("{\"sweepVersion\":1,\"rows\":[", f);
        bool first = true;
        for (int k = 0; k < kRows210Count; k++) {
            const Row210 &r = kRows210[k];
            if (!r.key || !*r.key || !r.label || !*r.label) continue;
            if (r.dev || (r.curves && !(r.curves & (1 << curve)))) continue;
            const bool numeric = !strcmp(r.kind, "slider");
            if (!numeric) { skipped++; continue; }   // actions/combos: not swept
            const double probes[3] = {r.def, r.mn, r.mx};
            for (int p = 0; p < 3; p++) {
                const int res = router.set(r.key, probes[p]);
                const double stored = router.get(r.key);
                if (res == ROUTER_GATED) { gated++; continue; }
                if (!first) fputc(',', f);
                first = false;
                fprintf(f, "{\"key\":\"%s\",\"set\":%g,\"stored\":%g,"
                        "\"result\":%d,\"min\":%g,\"max\":%g}", r.key,
                        probes[p], stored, res, r.mn, r.mx);
                if (res == ROUTER_OK) wired++;
                else if (res == ROUTER_NOT_WIRED) notWired++;
            }
        }
        fputs("]}", f);
        fputc('\n', f);
        if (f != stdout) fclose(f);
        fprintf(stderr,
                "swept: %d probes wired, %d not wired, %d gated, "
                "%d non-slider rows skipped\n", wired, notWired, gated, skipped);
        return 0;
    }

    // --dump-bdmv <m2ts>: what languages this disc's playlist declares for its
    // graphics streams (headless, so the playlist reader is testable alone).
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--dump-bdmv")) continue;
        const char *file = (i + 1 < argc) ? argv[i + 1] : nullptr;
        if (!file) {
            fprintf(stderr, "usage: --dump-bdmv <path/to/STREAM/00064.m2ts>\n");
            return 2;
        }
        std::vector<std::string> pg, au;
        if (!uq::bdmv_languages(file, &pg, &au)) {
            fprintf(stderr, "no playlist matched for %s\n", file);
            return 1;
        }
        printf("graphics streams (%zu):\n", pg.size());
        for (size_t i = 0; i < pg.size(); i++) {
            const char *name = uq::language_name(pg[i]);
            printf("  %zu  %s  %s\n", i + 1, pg[i].c_str(), name ? name : "?");
        }
        printf("audio streams (%zu):\n", au.size());
        for (size_t i = 0; i < au.size(); i++) {
            const char *name = uq::language_name(au[i]);
            printf("  %zu  %s  %s\n", i + 1, au[i].c_str(), name ? name : "?");
        }
        return 0;
    }

    // --dump-schema <path> (or -): emit /schema as JSON and exit. Headless, so
    // the parity check against the Windows row model runs without a display.
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--dump-schema")) continue;
        const char *path = (i + 1 < argc) ? argv[i + 1] : "-";
        const char *curveEnv = getenv("SH_SCHEMA_CURVE");
        const char *intEnv = getenv("SH_SCHEMA_INTERNALS");
        FILE *f = (path[0] == '-' && path[1] == 0) ? stdout : fopen(path, "wb");
        if (!f) {
            fprintf(stderr, "shell: cannot write %s\n", path);
            return 1;
        }
        schema_dump_json(f, curveEnv ? atoi(curveEnv) : 7,
                         intEnv && intEnv[0] != '0');
        if (f != stdout) fclose(f);
        fprintf(stderr, "shell: capabilities: %s\n", cap_report());
        return 0;
    }

    // One store, one control surface, for the whole run: VP phases come and go,
    // the player child takes the display, and the page stays up throughout.
    static ShellCtx ctx;
    ctx.playerFile = playerFile;
    {
        const char *sock = getenv("SH_MPV_SOCK");
        if (sock && *sock) snprintf(ctx.sockPath, sizeof ctx.sockPath, "%s", sock);
    }

    // The shipped picture: the Windows oracle at user defaults. These are the
    // values "Default" (the locked baseline) restores, so they are seeded here,
    // before anything is read from disk.
    Router &router = ctx.router;
    router.set("geo.nls", 0);                  // bars are a player-path feature
    router.set("postfx.deband", 1);
    router.set("geo.nlsAxis", 1);              // 1-based rows: 0 is not an axis
    router.set("hdr.sdrNits", 120);
    router.set("hdr.gamutCap",
               getenv("SH_GAMUTCAP") ? atof(getenv("SH_GAMUTCAP")) : 1.0);
    router.set("hdr.hiDesat", 0);
    router.set("zion.enabled", 1);
    router.set("zion.toneMode", 2);            // AUTO
    router.set("zion.gamma", 1.4809);
    router.set("zion.highlight", 0.2535);
    router.set("zion.shadowToe", 0.0894);
    router.set("zion.knee", 0.25);
    // (out.showStats is gone with the INFO card feature.)
    // PCM stays the default even though the HDMI device can carry IEC958. The
    // controller is only half the story: the SINK must decode the bitstream.
    // The EDID tells us (an AVR advertises AC-3/DTS; a plain monitor lists
    // LPCM only and plays a raw stream as white noise). Either way PCM is the
    // setting that always makes sound; SH_AUDIO_FORCE_BITSTREAM=1 overrides a
    // sink that lies.
    ctx.refreshSinkAudio();
    // The stored mode is the user's DESIRE (default: Bitstream). What actually
    // reaches the wire is decided per file, from a FRESH sink probe — an AVR
    // switched on after boot must not be punished by the boot-time verdict,
    // and a display that reports LPCM only gets PCM with a note instead of
    // white noise. (This line used to force PCM for the whole session.)
    hdmi_audio_passthrough();

    // Persistence, in the Windows order: the baseline just seeded IS "Default";
    // the base INI overrides it, and the active preset overrides the INI.
    ctx.presets.init(&router, getenv("SH_CONFIG_DIR"));
    fprintf(stderr, "shell: config %s, preset '%s'%s\n", ctx.presets.dir().c_str(),
            ctx.presets.active().empty() ? "Default" : ctx.presets.active().c_str(),
            ctx.presets.locked() ? " (locked baseline)" : "");

    {
        const char *portEnv = getenv("SH_HTTP_PORT");
        const int port = portEnv ? atoi(portEnv) : 8080;
        const char *www = getenv("SH_WWW");
        if (!www) www = "/home/pi/shell/www";
        if (!ctx.http.start(&router, &ctx.presets, port, www))
            fprintf(stderr, "shell: control surface unavailable\n");
        ctx.http.set_command_hook(controlHook, &ctx);
    }
    // UPDATE CHANNEL: ask once at boot, then every six hours, so the banner
    // and the page tag are already right when someone looks.
    update_check_loop();

    // MEDIA INDEX. The library is a snapshot: files added to the drive after the
    // last index simply never appeared (The Odyssey sat on the drive with no
    // row). The indexer is the old app's Library.scan(), which groups a disc
    // folder into one title and picks its main stream; run it once per boot,
    // before the first library screen, so the listing is always current. It
    // takes about a second on this drive; SH_NORESCAN=1 skips it.
    if (!getenv("SH_NORESCAN")) {
        const char *script = getenv("SH_RESCAN");
        if (!script) script = "/home/pi/shell/rescan_library.sh";
        const double t0 = now_ms();
        // SH_BOOTSCAN tells the script to skip its "wait for idle" gate: this
        // call is SYNCHRONOUS and happens before the display is taken, so the
        // mode /state still reports is the persisted one — gating here
        // deadlocked the shell against its own scan (console cursor, no Home).
        char cmd[512];
        snprintf(cmd, sizeof cmd, "SH_BOOTSCAN=1 %s", script);
        const int rc = system(cmd);
        fprintf(stderr, "shell: library rescan rc=%d (%.0f ms) %s\n", rc,
                now_ms() - t0, rc == 0 ? "" : "— index NOT refreshed");
    }
    // POSTERS, FROM A PROCESS WHOSE LIFE THE SHELL OWNS. The scan script starts
    // a backfill itself, but only the copy that WINS the scan lock ever reaches
    // that line: on the flashed card the mount unit won, the shell's scan
    // exited at the lock, and 280 indexed titles showed seven posters. This
    // service is long-lived, so its worker cannot be torn down with a mount
    // unit; the lock in art_backfill.py keeps the two launches from running at
    // once, and ART_WAIT lets this copy take over if the other one dies.
    if (!getenv("SH_NORESCAN") && !getenv("SH_NOART")) {
        system("LIBRARY_SRC=/home/pi/shell ART_WAIT=900 "
               "setsid nice -n 19 python3 /home/pi/shell/art_backfill.py "
               ">/tmp/art_backfill.log 2>&1 < /dev/null &");
        fprintf(stderr, "shell: artwork backfill started\n");
    }

    int W = 0, H = 0;
    if (startInPlayer && playerFile) {
        runPlayerChild(ctx, 3840, 2160);
        ctx.fromPlayer = true;
    } else {
        ctx.screenHome = true;
    }
    // One phase per path, rebuilt each time the display comes back to us.
    for (;;) {
        const int r = shellPhase(ctx, &W, &H);
        if (r == 0) break;                       // quit
        if (r == 2) continue;                    // VP <-> HOME, no player
        runPlayerChild(ctx, W > 0 ? W : 3840, H > 0 ? H : 2160);
        // The child has gone: the next Home phase announces the return until
        // the library has actually painted.
        ctx.fromPlayer = true;
    }
    ctx.http.stop();
    ctx.presets.flush();
    return 0;
}







