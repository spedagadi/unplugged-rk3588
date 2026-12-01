// Minimal HTTP control surface for the demo (and the product's foundation).
//
//   GET  /            the control page (served from SH_WWW, default ./www)
//   GET  /schema      the filtered row manifest (same bytes as --dump-schema)
//   GET  /state       { "keys": {key: value}, "facts": {...} }
//   POST /action      form or query: key=<setting key>&value=<v>
//                     (also action=<key> for action rows)
//
// A thread + blocking accept, one request per connection, no keep-alive: this
// is a LAN control surface on a media box, not a web server. It talks to the
// Router, which is the only thing that knows what a key means.
#pragma once

#include <atomic>
#include <cstddef>
#include <mutex>
#include <string>
#include "signal_info.h"

class Router;
namespace cfg { class Presets; }

class HttpApi {
public:
    ~HttpApi() { stop(); }

    // Server state the page shows: fps, mode, signal. Filled by the shell.
    struct Facts {
        const char *mode = "VP";
        double fps = 0.0;
        const char *signal = "";
        // What the sink is being FED: "PCM", or the bitstream type ("Dolby
        // Atmos", "Dolby TrueHD", "DTS-HD MA", "DTS:X", "Dolby Digital Plus").
        // This follows the user's PCM/Bitstream choice AND whether the output
        // took the bitstream — a file's codec is only part of the answer.
        const char *audioOut = "";
        // The release channel's last answer, verbatim (JSON):
        // {"state":"uptodate|available|error|unset","version":…,"notes":…}
        // Passed through as a STRING so the page — and any other client —
        // parses one document with one shape.
        const char *update = "";
        int nlsOn = 0;
        float nlsRatio[2] = {1, 1};
        // What the player's pipeline is running, stage by stage ("10-bit out ·
        // zero-copy · tone map · AUTO ML grade · DV FEL · NLS fused"). Built by
        // the shell from the VO's live flags, so the Device panel cannot claim a
        // stage that is not running.
        const char *pipeline = "";
        // The same stages as flags, for the Device panel's key/value rows:
        // 0 zero-copy, 1 kms presenter, 2 output depth, 3 tone map, 4 AUTO ML,
        // 5 DV compose, 6 NLS, 7 deband, 8 dither, 9 micro-contrast.
        int pipe[10] = {0};
        // The curve the renderer applied this frame (model output in Auto).
        float grade[4] = {0, 0, 0, 0};
        int gradeOn = 0;
        // Device health, the same values the TV overlay shows (HwStats).
        const char *input = "";      // "3840x2160 · 8-bit 4:4:4" / file name
        double inputFps = 0.0;       // source timing, not renderer throughput
        uq::SignalInfo sourceSignal, rendererSignal;
        std::string performanceProfile;
        int outW = 0, outH = 0;
        long long frames = 0;
        long long drops = -1;        // -1 = not reported by this backend
        bool dropsEstimated = false;
        long long captureDmaErrors = -1;
        long long displayRepeats = -1, displayFlipErrors = -1, displayTimeouts = -1;
        float active[4] = {0, 0, 1, 1};
        int barsArmed = 0;
        double gpuTempC = -1, cpuTempC = -1;
        int gpuPct = 0;
        // True CPU utilisation, from /proc/stat deltas (once a second, on the
        // facts thread). The GPU percentage beside it is devfreq duty, which
        // answers a different question — this one is the CPU's own busy time.
        int cpuPct = 0;
        // The output refresh rate the presenter is actually running, in Hz.
        // The page derives a frame's allowance from it (1000/hz); it must never
        // be assumed, because the rate follows the source or the integer row.
        double hz = 0.0;
        // The app version the Revert action would return to, "" when there is
        // no previous tree on the card. Read from /opt/unplugged/app/previous.
        const char *previous = "";
        // The renderer's own per-frame GPU time (glFinish-measured, 120-frame
        // average). -1 = not timed. This is the number that answers "does the
        // frame fit the budget"; the devfreq percentage cannot.
        float gpuMs = -1.0f;
        // The WORK window: renderer work per frame, excluding the presenter's
        // wait for the previous flip. This is the number that moves when a
        // live stage is toggled.
        float gpuWorkMs = -1.0f;
        long long gpuHz = 0, cpuHz = 0;
        long long uptimeSec = 0;
        const char *url = "";        // where this page is served from
        const char *ip = "";         // the LAN address in that URL
        const char *host = "";       // the board's hostname (unplugged-…)
        // The name the user gave this board, "" when they have not. The page
        // and the TV banner fall back to `host`.
        const char *name = "";
        // The clock, as the BOARD sees it: the phone's own time zone is not
        // the board's, and on this page the board's answer is the one shown.
        const char *tz = "";         // "Europe/London"
        const char *localTime = "";  // "16:42"
        const char *localDate = "";  // "Sat 22 Nov"
        int ntpSynced = 0;
        // Wi-Fi. present is false when no wireless device exists, and the page
        // hides the section rather than showing controls that cannot work.
        int wifiPresent = 0;
        const char *wifiState = "";
        const char *wifiSsid = "";
        const char *wifiIp = "";
        const char *wifiSec = "";
        const char *wifiPending = "";
        int wifiSignal = 0;
        // TWO VERSIONS. The product is shipped as an OS image now, so "the
        // version" is two different things that change on different clocks:
        // the image (kernel, DT, rootfs, SDK) and the application (shell +
        // renderer). Both are read, never guessed: the firmware date comes
        // from a file the image build stamps.
        const char *app = "";        // "2.1.0"
        const char *fw = "";         // CM3588-8G-261121T1842-DHL-9F3C2A
        const char *fwShort = "";    // 261121T1842 — the part the Home bar has room for
        // Playback (player mode): the playing file's streams, read from mpv
        // over its IPC socket — the shell never opens the file itself.
        struct Track {
            int id = 0;              // mpv's aid/sid
            const char *label = "";  // "eng · TrueHD 7.1 · 8ch"
            int selected = 0;
        };
        int audioCount = 0, subCount = 0;
        Track audio[16], subs[16];
        double audioDelay = 0.0;
        int audioMode = 0;           // 0 = PCM, 1 = bitstream
        const char *file = "";
        std::string note;
        // Transport (player mode): read from mpv over its IPC socket. duration
        // > 0 is what shows the transport bar on the page; chapterTitle may be
        // empty (a file with untitled chapters).
        int paused = 0;
        double timePos = 0.0;
        double duration = 0.0;
        int chapter = 0;             // current chapter index, -1 = none
        int chapterCount = 0;
        char chapterTitle[96] = {0};
    };

    bool start(Router *router, cfg::Presets *presets, int port,
               const char *wwwDir);
    void stop();
    void setFacts(const Facts &f);

    // Transport/snapshot commands the shell implements (pause, seek, chapter,
    // snapshot). Returns false when there is no player; `extra` is a JSON
    // fragment appended to the reply (the snapshot URL lives there).
    using CommandHook = bool (*)(void *ctx, const char *action, double value,
                                 std::string *extra);
    void set_command_hook(CommandHook fn, void *ctx) {
        cmdHook_ = fn;
        cmdCtx_ = ctx;
    }

    // The most recent mutation, so the TV can acknowledge it on screen ("SDR
    // display nits = 120"). Returns false when nothing has happened yet;
    // `ageMs` is how long ago it was.
    bool lastAction(char *out, size_t n, double *ageMs) const;

private:
    void loop();
    void handle(int fd);
    void send(int fd, const char *status, const char *ctype, const char *body,
              size_t len);

    Router *router_ = nullptr;
    cfg::Presets *presets_ = nullptr;
    CommandHook cmdHook_ = nullptr;
    void *cmdCtx_ = nullptr;
    // Last action, for the on-screen acknowledgement.
    mutable std::mutex actionMu_;
    char actionText_[128] = {0};
    double actionAt_ = 0.0;
    bool actionValid_ = false;
    void note_action(const char *text);
    int listenFd_ = -1;
    char www_[256] = {0};
    void *thread_ = nullptr;      // std::thread*
    mutable void *factsMu_ = nullptr;   // std::mutex*
    Facts facts_;
    volatile bool run_ = false;
    // One thread per connection (a browser opens several at once and some stay
    // idle); capped, and stop() drains them before the router goes away.
    std::atomic<int> live_{0};
};