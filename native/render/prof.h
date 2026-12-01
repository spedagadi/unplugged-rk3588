// ZION_PROFILE — one additive line per 120 frames.
//
// Why this exists
// ---------------
// ZION_GTIME=1 wraps the whole frame in glFinish() and reports one number.
// ZION_GTIME=2 puts a glFinish() between stages, which attributes time but
// SERIALISES the pipeline and inflates the total (the header has said so all
// along). Neither can answer "which stage owns the 41.7 ms budget?", and both
// hide the cost that matters most here: CPU work submitted BETWEEN two draws.
//
// This instrument uses GL_EXT_disjoint_timer_query (present on the Mali blob,
// verified) so the GPU is never stalled to take a sample, and steady_clock on
// the submit thread for the CPU stages. Each sample is harvested three frames
// later, after the GPU has certainly finished it; a pending query is skipped,
// never waited on.
//
// The accounting rule the report follows:
//   wall    = start-to-start of the renderer's frame entry point
//   cpu     = stages that BLOCK submission (import, unpack submit, feature
//             submit, BuildMLFeatures + models, field build, draw submit)
//   finish  = CPU time waiting inside glFinish() before the page flip
//   gpu     = GPU elapsed per stage
// With the current KMS presenter every frame ends in glFinish(), so
// wall is expected to be close to cpu + gpu. `sum` prints that expectation so a
// discrepancy is visible rather than argued about. finish is deliberately NOT
// added: it is the wall-clock face of gpu, not extra work.
//
// This file is a header-only class on purpose: no Makefile change, and the
// instrument can be removed by deleting the include and one member.
#pragma once

#include <GLES3/gl3.h>
#include <EGL/egl.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifndef GL_TIME_ELAPSED_EXT
#define GL_TIME_ELAPSED_EXT 0x88BF
#endif
#ifndef GL_QUERY_RESULT_EXT
#define GL_QUERY_RESULT_EXT 0x8866
#endif
#ifndef GL_QUERY_RESULT_AVAILABLE_EXT
#define GL_QUERY_RESULT_AVAILABLE_EXT 0x8867
#endif
#ifndef GL_GPU_DISJOINT_EXT
#define GL_GPU_DISJOINT_EXT 0x8FBB
#endif
#ifndef GL_TIMESTAMP_EXT
#define GL_TIMESTAMP_EXT 0x8E28
#endif

namespace uq {

enum ProfStage {
    P_IMPORT = 0,   // EGL image rebuild (only when the decoder rotates a buffer)
    P_UNPACK,       // NV15 -> float planes
    P_FEAT_SUBMIT,  // scene tile draw + PBO readback queue
    P_FEAT_CPU,     // poll + BuildMLFeatures + models + subtitle band
    P_EL,           // EL import/unpack
    P_FIELD,        // half-res proxy + field build
    P_FUSED,        // the fused draw itself
    P_POST,         // two-pass deband / MC / NLS when not fused
    P_OVERLAY,      // subtitles drawn by the VO
    P_FINISH,       // CPU wait in glFinish() before the flip
    P_FLIP,         // drmModePageFlip queue
    P_COUNT
};

// Per-operation TIME DISTRIBUTION, not an average.
//
// Hybrid bins so a 0.02 ms CPU stage and a 30 ms fused draw are both legible:
//   0.1 ms buckets from 0 to 10 ms
//   1.0 ms buckets from 10 to 50 ms
//   5.0 ms buckets from 50 to 90 ms
//   one open-ended overflow bin
// The JSON reports each occupied bucket as [lo, hi, fraction] where fraction is
// count / frames of the reporting window — i.e. a normalised histogram.
struct ProfHist {
    // Fine enough to see the fused pass's spread: 0.05 ms below 10 ms, 0.1 ms
    // from 10 to 50 (where fused lives), 0.5 ms to 90, one overflow bin.
    static constexpr int kBins = 700;
    uint32_t c[kBins] = {};
    int n = 0;
    double sum = 0.0, mn = 1e9, mx = 0.0;

    static int bucket(double ms) {
        if (ms < 0.0) ms = 0.0;
        if (ms < 10.0) return (int)(ms * 20.0);
        if (ms < 50.0) return 200 + (int)((ms - 10.0) * 10.0);
        if (ms < 90.0) return 600 + (int)((ms - 50.0) * 2.0);
        return 680;
    }
    static double lo(int b) {
        if (b < 200) return b * 0.05;
        if (b < 600) return 10.0 + (b - 200) * 0.1;
        if (b < 680) return 50.0 + (b - 600) * 0.5;
        return 90.0;
    }
    static double hi(int b) {
        if (b < 200) return (b + 1) * 0.05;
        if (b < 600) return 10.0 + (b - 199) * 0.1;
        if (b < 680) return 50.0 + (b - 599) * 0.5;
        return 0.0;   // 0 = open-ended overflow
    }
    void add(double ms) {
        if (ms < 0.0) ms = 0.0;
        c[bucket(ms)]++;
        n++;
        sum += ms;
        if (ms < mn) mn = ms;
        if (ms > mx) mx = ms;
    }
    double mean() const { return n ? sum / n : 0.0; }
    double pct(double q) const {
        if (!n) return 0.0;
        const uint32_t target = (uint32_t)(q * (n - 1));
        uint32_t acc = 0;
        for (int b = 0; b < kBins; b++) {
            acc += c[b];
            if (acc > target) return hi(b) > 0.0 ? hi(b) : lo(b);
        }
        return mx;
    }
    void reset() {
        memset(c, 0, sizeof c);
        n = 0;
        sum = 0.0;
        mn = 1e9;
        mx = 0.0;
    }
};

static inline const char *prof_stage_name(int s) {
    static const char *n[P_COUNT] = {"import",  "unpack", "feat_submit",
                                     "feat_cpu", "el",    "field",
                                     "fused",   "post",   "overlay",
                                     "finish",  "flip"};
    return (s >= 0 && s < P_COUNT) ? n[s] : "?";
}

class Prof {
public:
    static constexpr int kRing = 3;

    bool on = false;

    void init() {
        const char *e = getenv("ZION_PROFILE");
        const int lvl = (e && atoi(e) > 0) ? atoi(e) : 0;
        if (!lvl) return;
        on = true;
        // Level 2 measures each GPU stage with a glFinish boundary. That
        // serialises the pipeline (it cannot overlap), so its ABSOLUTE total is
        // inflated; each stage's own number is exclusive and real, which is
        // enough to attribute a budget. This driver advertises
        // EXT_disjoint_timer_query but refuses both GL_TIME_ELAPSED_EXT and
        // glQueryCounterEXT (GL_INVALID_OPERATION), so level 1 has no GPU
        // numbers here at all.
        finishPerStage_ = lvl >= 2;
        const char *t = getenv("ZION_TARGET_MS");
        targetMs_ = (t && atof(t) > 20.0) ? atof(t) : 41.708;
        // EL is unpacked on the VO's own call, outside the frame ring; its
        // timer ring is opt-in because one driver here never reports that
        // query ready and would stop all GPU sampling.
        elOn_ = getenv("ZION_PROF_EL") != nullptr;
        // Where the normalised per-operation histograms are published. The
        // shell serves this file at GET /profile.
        outPath_ = getenv("ZION_PROFILE_OUT");
        if (!outPath_ || !outPath_[0]) outPath_ = "/tmp/zion_profile.json";

        const char *ext = (const char *)glGetString(GL_EXTENSIONS);
        const bool haveExt =
            !finishPerStage_ && ext &&
            strstr(ext, "GL_EXT_disjoint_timer_query");
        if (haveExt) {
            pGen_ = (PFNQGEN)eglGetProcAddress("glGenQueriesEXT");
            pDel_ = (PFQDEL)eglGetProcAddress("glDeleteQueriesEXT");
            pBegin_ = (PFQBEGIN)eglGetProcAddress("glBeginQueryEXT");
            pEnd_ = (PFQEND)eglGetProcAddress("glEndQueryEXT");
            pAvail_ = (PFQAVAIL)eglGetProcAddress("glGetQueryObjectuivEXT");
            pRes64_ = (PFQRES64)eglGetProcAddress("glGetQueryObjectui64vEXT");
            pCounter_ = (PFQCOUNTER)eglGetProcAddress("glQueryCounterEXT");
        }
        timerOk_ = haveExt && pGen_ && pDel_ && pBegin_ && pEnd_ && pAvail_ &&
                   pRes64_;
        if (timerOk_) {
            while (glGetError() != GL_NO_ERROR) {}   // drain unrelated errors
            pGen_(kRing * P_COUNT, &q_[0][0]);
            pGen_(kRing * P_COUNT, &q2_[0][0]);
            pGen_(2, qEl_);
            pGen_(2, qEl2_);
            if (glGetError() != GL_NO_ERROR) timerOk_ = false;
        }
        fprintf(stderr,
                "zion: profile on (target %.3f ms, GPU %s)\n", targetMs_,
                finishPerStage_
                    ? "per-stage glFinish (serialised; stage-exclusive)"
                    : (timerOk_ ? "timer queries" : "wall+cpu only"));
        if (!timerOk_ && !finishPerStage_) gpuSkip_ = true;
    }

    // Start of the renderer's frame entry point. Harvests the ring slot this
    // frame will reuse (issued kRing frames ago) before re-issuing it.
    void frameBegin() {
        if (!on) return;
        harvest();
        const double t = nowMs();
        if (lastStart_ > 0.0) {
            const double w = t - lastStart_;
            sumWall_ += w;
            if (w > maxWall_) maxWall_ = w;
            if (w > targetMs_ * 1.5) repeats_++;
            frameH_.add(w);
        }
        lastStart_ = t;
        slot_ = frames_ % kRing;
    }

    void frameEnd() {
        if (!on) return;
        frames_++;
        if (frames_ % 120 == 0) report();
    }

    void cpuBegin(ProfStage s) {
        if (on) mark_[s] = nowMs();
    }
    void cpuEnd(ProfStage s) {
        if (!on) return;
        const double d = nowMs() - mark_[s];
        cpu_[s] += d;
        cpuH_[s].add(d);
    }

    void gpuBegin(ProfStage s) {
        if (!on || gpuSkip_) return;
        if (finishPerStage_) {
            stageMark_[s] = nowMs();
            return;
        }
        if (!timerOk_) return;
        if (inQ_[s]) return;
        if (mode_ == ELAPSED) {
            pBegin_(GL_TIME_ELAPSED_EXT, q_[slot_][s]);
            if (glGetError() != GL_NO_ERROR && pCounter_) {
                // This driver rejects GL_TIME_ELAPSED_EXT query objects but
                // exposes the timestamp counters of the same extension.
                mode_ = COUNTER;
                if (!errLogged_)
                    fprintf(stderr,
                            "zion: profile — elapsed queries refused, using "
                            "timestamp counters\n");
            }
        }
        if (mode_ == COUNTER) {
            pCounter_(q_[slot_][s], GL_TIMESTAMP_EXT);
            if (glGetError() != GL_NO_ERROR) {
                if (!errLogged_) {
                    errLogged_ = true;
                    fprintf(stderr,
                            "zion: profile — timestamp counters refused too; "
                            "GPU sampling unavailable\n");
                }
                gpuSkip_ = true;
                return;
            }
        }
        inQ_[s] = true;
    }
    void gpuEnd(ProfStage s) {
        if (!on || gpuSkip_) return;
        if (finishPerStage_) {
            glFinish();
            const double d = nowMs() - stageMark_[s];
            gpu_[s] += d;
            gpuH_[s].add(d);
            return;
        }
        if (!timerOk_) return;
        if (!inQ_[s]) return;
        if (mode_ == ELAPSED) pEnd_(GL_TIME_ELAPSED_EXT);
        else pCounter_(q2_[slot_][s], GL_TIMESTAMP_EXT);
        inQ_[s] = false;
        used_[slot_][s] = true;
    }

    // EL is unpacked by the VO BEFORE zion_render_frame_*() starts, so it does
    // not belong to the frame ring (using that ring would re-issue a query a
    // frame early). Its own two-slot ring, harvested on the next EL call.
    void elBegin() {
        if (!on || !timerOk_ || gpuSkip_ || !elOn_) return;
        const int i = elSlot_;
        if (elUsed_[i]) {
            GLuint avail = 0;
            pAvail_(mode_ == ELAPSED ? qEl_[i] : qEl2_[i],
                    GL_QUERY_RESULT_AVAILABLE_EXT, &avail);
            if (!avail) {
                gpuSkip_ = true;
                fprintf(stderr,
                        "zion: profile GPU sampling stopped — EL query not "
                        "ready\n");
                return;
            }
            int disjoint = 0;
            glGetIntegerv(GL_GPU_DISJOINT_EXT, &disjoint);
            GLuint64 ns = 0;
            if (mode_ == ELAPSED) {
                pRes64_(qEl_[i], GL_QUERY_RESULT_EXT, &ns);
            } else {
                GLuint64 t0 = 0, t1 = 0;
                pRes64_(qEl_[i], GL_QUERY_RESULT_EXT, &t0);
                pRes64_(qEl2_[i], GL_QUERY_RESULT_EXT, &t1);
                ns = (t1 > t0) ? (t1 - t0) : 0;
            }
            elUsed_[i] = false;
            if (!disjoint) gpu_[P_EL] += (double)ns / 1e6;
        }
        if (mode_ == ELAPSED) pBegin_(GL_TIME_ELAPSED_EXT, qEl_[i]);
        else pCounter_(qEl_[i], GL_TIMESTAMP_EXT);
        elInQ_[i] = true;
    }
    void elEnd() {
        if (!on || !timerOk_ || gpuSkip_ || !elOn_) return;
        const int i = elSlot_;
        if (!elInQ_[i]) return;
        if (mode_ == ELAPSED) pEnd_(GL_TIME_ELAPSED_EXT);
        else pCounter_(qEl2_[i], GL_TIMESTAMP_EXT);
        elInQ_[i] = false;
        elUsed_[i] = true;
        elSlot_ ^= 1;
    }

    // Structural tag, printed with the report so an A/B can never compare two
    // different pass structures without saying so.
    void tags(bool nls, bool fields, bool feats, bool zc) {
        nls_ = nls; fields_ = fields; feats_ = feats; zc_ = zc;
    }

private:
    typedef void (*PFNQGEN)(GLsizei, GLuint *);
    typedef void (*PFQDEL)(GLsizei, const GLuint *);
    typedef void (*PFQBEGIN)(GLenum, GLuint);
    typedef void (*PFQEND)(GLenum);
    typedef void (*PFQAVAIL)(GLuint, GLenum, GLuint *);
    typedef void (*PFQRES64)(GLuint, GLenum, GLuint64 *);
    typedef void (*PFQCOUNTER)(GLuint, GLenum);

    enum Mode { ELAPSED = 0, COUNTER = 1 };
    Mode mode_ = ELAPSED;

    static double nowMs() {
        using clk = std::chrono::steady_clock;
        return std::chrono::duration<double, std::milli>(
                   clk::now().time_since_epoch())
            .count();
    }

    void harvest() {
        if (!timerOk_ || gpuSkip_) return;
        int disjoint = 0;
        glGetIntegerv(GL_GPU_DISJOINT_EXT, &disjoint);
        for (int s = 0; s < P_COUNT; s++) {
            if (!used_[slot_][s]) continue;
            GLuint avail = 0;
            pAvail_(mode_ == ELAPSED ? q_[slot_][s] : q2_[slot_][s],
                    GL_QUERY_RESULT_AVAILABLE_EXT, &avail);
            if (!avail) {
                // Three frame intervals was not enough. Stop sampling rather
                // than block the render thread on a query.
                gpuSkip_ = true;
                fprintf(stderr,
                        "zion: profile GPU sampling stopped — query not ready "
                        "after %d frames\n", kRing);
                return;
            }
            used_[slot_][s] = false;
            if (disjoint) continue;   // clock reset: discard this slot's samples
            GLuint64 ns = 0;
            if (mode_ == ELAPSED) {
                pRes64_(q_[slot_][s], GL_QUERY_RESULT_EXT, &ns);
            } else {
                // Availability was checked on the END counter above.
                GLuint64 t0 = 0, t1 = 0;
                pRes64_(q_[slot_][s], GL_QUERY_RESULT_EXT, &t0);
                pRes64_(q2_[slot_][s], GL_QUERY_RESULT_EXT, &t1);
                ns = (t1 > t0) ? (t1 - t0) : 0;
            }
            gpu_[s] += (double)ns / 1e6;
        }
    }

    // Publish the normalised histograms for the window. GET /profile on the
    // control surface serves this file, so the data is one URL away.
    void writeJson(int frames) {
        char tmp[192];
        snprintf(tmp, sizeof tmp, "%s.tmp", outPath_);
        FILE *f = fopen(tmp, "w");
        if (!f) return;
        fprintf(f,
                "{\"mode\":\"%s\",\"frames\":%d,\"normalised\":true,"
                "\"bins_ms\":{\"0-10\":0.05,\"10-50\":0.1,\"50-90\":0.5,"
                "\"overflow\":\"90+\"},\"stages\":{",
                finishPerStage_ ? "stage-exclusive(serialised)" : "cpu+wall",
                frames);
        bool first = true;
        auto emit = [&](const char *group, const ProfHist &h,
                        const char *name) {
            if (!h.n) return;
            if (!first) fputc(',', f);
            first = false;
            fprintf(f,
                    "\"%s:%s\":{\"n\":%d,\"mean\":%.3f,\"min\":%.3f,"
                    "\"p50\":%.3f,\"p95\":%.3f,\"p99\":%.3f,\"max\":%.3f,"
                    "\"bins\":[",
                    group, name, h.n, h.mean(), h.mn, h.pct(0.5), h.pct(0.95),
                    h.pct(0.99), h.mx);
            bool bf = true;
            for (int b = 0; b < ProfHist::kBins; b++) {
                if (!h.c[b]) continue;
                if (!bf) fputc(',', f);
                bf = false;
                fprintf(f, "[%g,%g,%.5f]", ProfHist::lo(b), ProfHist::hi(b),
                        (double)h.c[b] / h.n);
            }
            fprintf(f, "]}");
        };
        for (int s = 0; s < P_COUNT; s++)
            emit("cpu", cpuH_[s], prof_stage_name(s));
        for (int s = 0; s < P_COUNT; s++)
            emit("gpu", gpuH_[s], prof_stage_name(s));
        emit("frame", frameH_, "wall");
        fprintf(f, "}}\n");
        fclose(f);
        rename(tmp, outPath_);
    }

    void resetHists() {
        for (int s = 0; s < P_COUNT; s++) {
            cpuH_[s].reset();
            gpuH_[s].reset();
        }
        frameH_.reset();
    }

    void report() {
        if (!on) return;
        const int n = 120;
        auto per = [&](double v) { return v / n; };
        // CPU stages that block submission; the glFinish wait is not one.
        double cpuBlk = 0.0;
        for (int s = 0; s < P_COUNT; s++)
            if (s != P_FINISH) cpuBlk += per(cpu_[s]);
        double gpuSum = 0.0;
        for (int s = 0; s < P_COUNT; s++) gpuSum += per(gpu_[s]);
        fprintf(stderr,
                "zion: prof %df wall %.2f max %.2f rep %d | "
                "cpu imp %.2f unpack %.2f featS %.2f ml %.2f el %.2f "
                "field %.2f draw %.2f | finish %.2f flip %.2f | "
                "gpu unpack %.2f feat %.2f el %.2f field %.2f fused %.2f "
                "post %.2f ovl %.2f sum %.2f + cpu %.2f = %.2f ms | "
                "nls=%d fields=%d feat=%d zc=%d gpuq=%d\n",
                n, per(sumWall_), maxWall_, repeats_,
                per(cpu_[P_IMPORT]), per(cpu_[P_UNPACK]),
                per(cpu_[P_FEAT_SUBMIT]), per(cpu_[P_FEAT_CPU]),
                per(cpu_[P_EL]), per(cpu_[P_FIELD]), per(cpu_[P_FUSED]),
                per(cpu_[P_FINISH]), per(cpu_[P_FLIP]),
                per(gpu_[P_UNPACK]), per(gpu_[P_FEAT_SUBMIT]),
                per(gpu_[P_EL]), per(gpu_[P_FIELD]), per(gpu_[P_FUSED]),
                per(gpu_[P_POST]), per(gpu_[P_OVERLAY]),
                gpuSum, cpuBlk, gpuSum + cpuBlk,
                nls_ ? 1 : 0, fields_ ? 1 : 0, feats_ ? 1 : 0, zc_ ? 1 : 0,
                finishPerStage_ ? 2 : ((timerOk_ && !gpuSkip_) ? 1 : 0));
        writeJson(n);
        resetHists();
        memset(cpu_, 0, sizeof(cpu_));
        memset(gpu_, 0, sizeof(gpu_));
        sumWall_ = 0.0;
        maxWall_ = 0.0;
        repeats_ = 0;
    }

    double targetMs_ = 41.708;
    double lastStart_ = 0.0, sumWall_ = 0.0, maxWall_ = 0.0;
    double mark_[P_COUNT] = {};
    double cpu_[P_COUNT] = {};
    double gpu_[P_COUNT] = {};
    // Per-operation distributions for the current 120-frame window.
    ProfHist cpuH_[P_COUNT], gpuH_[P_COUNT], frameH_;
    const char *outPath_ = "/tmp/zion_profile.json";
    int frames_ = 0, repeats_ = 0, slot_ = 0;
    bool inQ_[P_COUNT] = {};
    bool used_[kRing][P_COUNT] = {};
    bool timerOk_ = false, gpuSkip_ = false, errLogged_ = false, elOn_ = false;
    bool finishPerStage_ = false;
    double stageMark_[P_COUNT] = {};
    bool nls_ = false, fields_ = false, feats_ = false, zc_ = false;
    GLuint q_[kRing][P_COUNT] = {};
    GLuint q2_[kRing][P_COUNT] = {};
    GLuint qEl_[2] = {}, qEl2_[2] = {};
    PFQCOUNTER pCounter_ = nullptr;
    bool elUsed_[2] = {}, elInQ_[2] = {};
    int elSlot_ = 0;
    PFNQGEN pGen_ = nullptr;
    PFQDEL pDel_ = nullptr;
    PFQBEGIN pBegin_ = nullptr;
    PFQEND pEnd_ = nullptr;
    PFQAVAIL pAvail_ = nullptr;
    PFQRES64 pRes64_ = nullptr;
};

}  // namespace uq