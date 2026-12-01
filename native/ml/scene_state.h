// Port of the DirectX renderer's scene state machine (DX11VideoProcessor.cpp
// ~6810-7155): the cut detector, the snap/settle/LOCK discipline for the anchor
// and bands, and the ensemble median that decides "same light" vs "new light".
//
// The rules it encodes, in the order the code applies them:
//   - one frame wide: `sceneCut` is published every frame and cleared at the top
//   - cold start      -> adopt the reading outright, announce a cut
//   - settle (~12 fr) -> fast IIR (period 5) onto the new scene's true level
//   - LOCKED          -> the anchor does not follow content; a detected cut is
//                        the only way back to motion
//   - a cut needs FOUR independent gates: spike, baseline, zonal majority, mean
//   - the spike baseline is read from the PREVIOUS frames, then this one is
//     inserted (the self-reference bug made `base` 0 on every real cut)
//   - a cut that lands before the previous shot locked folds into a cluster and
//     the cluster's median speaks, so rapid dialogue cutting cannot strobe
#pragma once

struct SceneInputs {
    float avgPq = 0.0f;        // features[1]
    float maxPq = 0.0f;        // features[0] or the p99.5 peak
    float activeFrac = 0.0f;   // non-black cell fraction
    float bandRaw[3] = {0.0f, 0.0f, 0.0f};  // p25, p50, p99
    float zoneMax[25] = {0};   // features[52..76]
    float meanNits = 0.0f;     // mean luminance over content rows
};

struct SceneState {
    static const int kShotHist = 8;

    // anchor + state
    bool hasState = false;
    float peakAvgPq = 0.0f, peakMaxPq = 0.0f;
    bool locked = false;
    int frames = 0;
    float deltaHist[4] = {0, 0, 0, 0};
    int deltaIdx = 0;
    bool zoneSeen = false;
    float prevZoneMax[25] = {0};
    float zoneChangeFrac = 0.0f;
    bool sceneCut = false;

    // controller inputs (published)
    float bandPq[3] = {-1.0f, -1.0f, -1.0f};
    float bandPeakPq = -1.0f;

    // scene decision
    float shotMeanNits[kShotHist] = {0};
    int shotHistIdx = 0, shotHistN = 0;
    float clusterMean[kShotHist] = {0};
    int clusterN = 0;
    float sceneMeanRef = 0.0f;
    float meanNitsSmooth = -1.0f;
    bool sceneSame = false;

    // Last-frame gate verdicts, for the instrument line.
    bool gSpike = false, gBase = false, gZone = false, gMean = false;

    void update(const SceneInputs &in);
};

// Median of the first n entries (n may be 0).
float MedianOf(const float *v, int n);