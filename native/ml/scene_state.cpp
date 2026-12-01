#include "scene_state.h"

#include <algorithm>
#include <cmath>

namespace {
constexpr float kThreshHigh = 3.0f;
constexpr float kLog10Pq = 1e-2f;       // libplacebo's "experimentally determined"
constexpr int kSceneSettleFrames = 12;  // ~0.5 s at 24 fps
constexpr float kSceneMeanBand = 0.02f;

inline float PqToNits(float pq) {
    if (pq <= 0.0f) return 0.0f;
    const float p = std::pow(pq, 1.0f / 78.84375f);
    const float num = p - 0.8359375f;
    if (num <= 0.0f) return 0.0f;
    const float den = 18.8515625f - 18.6875f * p;
    if (den <= 0.0f) return 10000.0f;
    return 10000.0f * std::pow(num / den, 1.0f / 0.1593017578125f);
}
}  // namespace

float MedianOf(const float *v, int n) {
    if (n <= 0) return 0.0f;
    float tmp[SceneState::kShotHist];
    n = std::min(n, (int)SceneState::kShotHist);
    std::copy(v, v + n, tmp);
    std::sort(tmp, tmp + n);
    return (n & 1) ? tmp[n / 2] : 0.5f * (tmp[n / 2 - 1] + tmp[n / 2]);
}

void SceneState::update(const SceneInputs &in) {
    float avgPq = in.avgPq;
    float maxPq = in.maxPq;
    sceneCut = false;

    // Plausibility gate: a saturated read (PQ 1.0 = 10000 nits) is a failed
    // read, not a scene. Hold everything.
    const float maxNits = PqToNits(maxPq);
    if (!(maxNits > 10.0f && maxNits < 4000.0f)) return;

    if (!hasState) {
        // Cold start: adopt this reading as the anchor, as a fresh scene.
        hasState = true;
        peakAvgPq = avgPq;
        peakMaxPq = maxPq;
        locked = false;
        frames = 0;
        sceneCut = true;
        meanNitsSmooth = in.meanNits;
        sceneMeanRef = in.meanNits;
        shotHistIdx = 0;
        shotHistN = 0;
        clusterN = 0;
        sceneSame = false;
        bandPeakPq = maxPq;
        for (int i = 0; i < 3; i++) bandPq[i] = in.bandRaw[i];
        zoneSeen = false;
        zoneChangeFrac = 0.0f;
        for (int i = 0; i < 25; i++) prevZoneMax[i] = 0.0f;
        for (int i = 0; i < 4; i++) deltaHist[i] = 0.0f;
        return;
    }

    // --- delta: the spike quantity, with the baseline read BEFORE inserting ---
    const float delta = in.activeFrac * std::fabs(maxPq - peakMaxPq);
    float deltaBase = 0.0f;
    for (int i = 0; i < 4; i++) deltaBase = std::max(deltaBase, deltaHist[i]);
    deltaHist[deltaIdx++] = delta;
    deltaIdx &= 3;

    // --- zonal coherence: a cut moves most of the 5x5 zone maxima together ---
    if (zoneSeen) {
        int moved = 0;
        for (int z = 0; z < 25; z++) {
            const float a = in.zoneMax[z], b = prevZoneMax[z];
            if (std::fabs(a - b) > 0.1f * std::max(a, b) + 0.002f) moved++;
        }
        zoneChangeFrac = (float)moved / 25.0f;
    }
    for (int z = 0; z < 25; z++) prevZoneMax[z] = in.zoneMax[z];
    zoneSeen = true;

    const float meanD = std::fabs(avgPq - peakAvgPq);
    gSpike = delta > kThreshHigh * kLog10Pq;
    gBase = delta > 3.0f * deltaBase + 1e-5f;
    gZone = zoneChangeFrac > 0.50f;
    gMean = meanD > kSceneMeanBand;
    const bool cut = gSpike && gBase && gZone && gMean;

    auto decideScene = [&](float demand) {
        const float med = MedianOf(shotMeanNits, shotHistN);
        const bool same =
            shotHistN >= 2 && demand > med * 0.5f && demand < med * 2.0f;
        sceneSame = same;
        if (same) {
            sceneMeanRef = med;
        } else {
            sceneMeanRef = demand;
            clusterN = 0;   // a real change ends any cluster
        }
    };

    if (cut) {
        sceneCut = true;
        // A real scene change arrives in ONE frame, and the peak follows it
        // whatever the scene decision says (highlight safety is per-shot).
        peakAvgPq = avgPq;
        peakMaxPq = maxPq;
        meanNitsSmooth = in.meanNits;

        if (!locked && clusterN < kShotHist) clusterMean[clusterN++] = in.meanNits;
        if (clusterN >= 2) {
            sceneMeanRef = MedianOf(clusterMean, clusterN);
            sceneSame = true;
        } else {
            decideScene(in.meanNits);   // provisional, refined at lock
        }

        if (sceneSame) {
            // The bands follow the SCENE, not the cut: a held scene's inputs
            // must not move, or the controller breathes with the content.
            for (int i = 0; i < 3; i++)
                if (bandPq[i] < 0.0f) bandPq[i] = in.bandRaw[i];
        } else {
            for (int i = 0; i < 3; i++) bandPq[i] = in.bandRaw[i];
            bandPeakPq = maxPq;
        }

        locked = false;
        frames = 0;
        for (int i = 0; i < 4; i++) deltaHist[i] = 0.0f;
        return;
    }

    if (!locked) {
        // SETTLE: fast IIR onto the scene's true level, then LOCK.
        ++frames;
        const float coeff = 1.0f - std::exp(-1.0f / 5.0f);
        peakAvgPq += coeff * (avgPq - peakAvgPq);
        peakMaxPq += coeff * (maxPq - peakMaxPq);
        if (meanNitsSmooth < 0.0f)
            meanNitsSmooth = in.meanNits;
        else
            meanNitsSmooth += coeff * (in.meanNits - meanNitsSmooth);

        if (!sceneSame) {
            for (int i = 0; i < 3; i++) {
                if (bandPq[i] < 0.0f)
                    bandPq[i] = in.bandRaw[i];
                else
                    bandPq[i] += coeff * (in.bandRaw[i] - bandPq[i]);
            }
            if (bandPeakPq < 0.0f)
                bandPeakPq = maxPq;
            else
                bandPeakPq += coeff * (maxPq - bandPeakPq);
        }

        if (frames >= kSceneSettleFrames) {
            locked = true;
            // LOCK is where a shot's demand becomes trustworthy: measured over
            // the whole settle, not the transitional frame the cut landed on.
            shotMeanNits[shotHistIdx] = meanNitsSmooth;
            shotHistIdx = (shotHistIdx + 1) % kShotHist;
            if (shotHistN < kShotHist) ++shotHistN;
            decideScene(meanNitsSmooth);
            clusterN = 0;
        }
    }
    // LOCKED: only a detected cut returns to motion — EXCEPT for the sustained-
    // drift re-lock the Windows renderer has (DX11VideoProcessor ~7293). A held
    // scene whose mean has genuinely departed by >35% re-latches. Without it a
    // gradual light change (fade, clouds, an episode change with no camera cut)
    // leaves the bands on the old scene, and the band controller then solves
    // against a level the picture no longer has — it pins S and G at their
    // bounds and lifts/crushes the whole image. On black hair that lift is what
    // turns a faint source blue into visible blue patches.
    if (locked && sceneMeanRef > 0.0f) {
        const float dev = std::fabs(in.meanNits - sceneMeanRef) /
                          std::max(sceneMeanRef, 1e-3f);
        if (dev > 0.35f) {
            sceneMeanRef = in.meanNits;
            meanNitsSmooth = in.meanNits;
            peakAvgPq = avgPq;
            peakMaxPq = maxPq;
            for (int i = 0; i < 3; i++) bandPq[i] = in.bandRaw[i];
            bandPeakPq = maxPq;
        }
    }
    // BAND-DRIFT re-lock. A camera move or a lamp inside one shot can move the
    // percentiles by 2-4x while the MEAN barely moves, so the Windows mean-only
    // re-lock above misses it. The controller then solves against the cut's
    // bands while the picture has moved: the solve pins S, G and R at their
    // bounds and the shadow lift turns faint source blue in black hair into
    // visible patches. Hysteresis 1.5x/0.667x so a busy shot cannot re-lock on
    // every extraction.
    if (locked && bandPq[1] > 0.0f) {
        const float ratio = in.bandRaw[1] / bandPq[1];
        if (ratio > 1.5f || ratio < 0.6667f) {
            for (int i = 0; i < 3; i++) bandPq[i] = in.bandRaw[i];
            bandPeakPq = maxPq;
            peakAvgPq = avgPq;
            peakMaxPq = maxPq;
            meanNitsSmooth = in.meanNits;
            sceneMeanRef = in.meanNits;
        }
    }
}