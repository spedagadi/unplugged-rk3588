#include "grade_solve.h"

#include <algorithm>
#include <cmath>

namespace {

// PQ helpers, matching exptm::LinearNitsToPq / PqToLinearNits.
inline float LinearNitsToPq(float nits) {
    if (nits <= 0.0f) return 0.0f;
    const float n = std::fmin(std::fmax(nits / 10000.0f, 1e-6f), 1.0f);
    const float m = std::pow(n, 0.1593017578125f);
    return std::pow((0.8359375f + 18.8515625f * m) / (1.0f + 18.6875f * m),
                    78.84375f);
}

inline float PqToLinearNits(float pq) {
    if (pq <= 0.0f) return 0.0f;
    const float p = std::pow(pq, 1.0f / 78.84375f);
    const float num = p - 0.8359375f;
    if (num <= 0.0f) return 0.0f;
    const float den = 18.8515625f - 18.6875f * p;
    if (den <= 0.0f) return 10000.0f;
    return 10000.0f * std::pow(num / den, 1.0f / 0.1593017578125f);
}

inline float satf(float v) { return std::fmin(1.0f, std::fmax(0.0f, v)); }
inline float lerpf(float a, float b, float t) { return a + (b - a) * t; }

inline float smoothstepf2(float e0, float e1, float x) {
    const float t = satf((x - e0) / std::fmax(e1 - e0, 1e-6f));
    return t * t * (3.0f - 2.0f * t);
}

}  // namespace

float GradeChainDelivered(float w, float S, float G, float R, float kneeShadow,
                          float guard, float kneeHi, float sdrNits, float baseG,
                          float baseR) {
    const float kIPeak = 0.5893f;   // SDR_I_PEAK_PQ, ictcp.hlsl
    float x = LinearNitsToPq(w * sdrNits) / kIPeak;

    // 0. shadow slope: keeps 0 at 0 and the knee fixed while expanding the
    //    code span dark detail occupies (not an additive pedestal).
    if (S < 0.999f && x > 0.0f && x < kneeShadow) {
        x = kneeShadow * std::pow(x / kneeShadow, S);
    }

    // 1. gamma: base + correction, gated off in the blind zones.
    const float gEff = baseG + (G - 1.0f);
    const float rEff = baseR + R;
    if (gEff != 1.0f && x > 0.001f && x < 0.999f) {
        const float fade = smoothstepf2(0.08f, 0.45f, x);
        const float hi_g = smoothstepf2(guard, 0.98f, x);
        x = lerpf(x, std::pow(x, 1.0f / gEff), fade * (1.0f - hi_g));
    }

    // 2. rolloff above the knee.
    if (std::fabs(rEff) > 0.005f && x > kneeHi && x < 0.995f) {
        const float span = std::fmax(1.0f - kneeHi, 0.01f);
        const float t = (x - kneeHi) / span;
        x = satf(x + rEff * t * t * (1.0f - x));
    }

    return PqToLinearNits(x * kIPeak) / sdrNits;
}

void SolveGrade(const float wAnchor[3], const float wTarget[3],
                float kneeShadow, float guard, float kneeHi, float sdrNits,
                float baseG, float baseR, float &outS, float &outG,
                float &outR) {
    const float lo[3] = {0.50f, 0.60f, -0.30f};
    const float hi[3] = {1.00f, 1.60f, 0.40f};
    const float eps[3] = {0.02f, 0.05f, 0.02f};
    float p[3] = {outS, outG, outR};

    auto delivered = [&](int a, const float q[3]) {
        return GradeChainDelivered(wAnchor[a], q[0], q[1], q[2], kneeShadow,
                                   guard, kneeHi, sdrNits, baseG, baseR);
    };

    for (int iter = 0; iter < 8; iter++) {
        float f[3], J[3][3];
        for (int a = 0; a < 3; a++) f[a] = delivered(a, p) - wTarget[a];

        for (int j = 0; j < 3; j++) {
            float q[3] = {p[0], p[1], p[2]};
            // Probe in a direction that has ROOM; a forward probe at a bound
            // clamps back onto the current value and zeroes the column.
            const float dir = (q[j] + eps[j] <= hi[j]) ? eps[j] : -eps[j];
            const float bumped =
                std::fmin(std::fmax(q[j] + dir, lo[j]), hi[j]);
            const float step = bumped - q[j];
            if (std::fabs(step) < 1e-9f) {
                J[0][j] = J[1][j] = J[2][j] = 0.0f;
                continue;
            }
            q[j] = bumped;
            for (int a = 0; a < 3; a++)
                J[a][j] = (delivered(a, q) - wTarget[a] - f[a]) / step;
        }

        // An actuator with no observable effect holds neutral, never wanders.
        const float neutral[3] = {1.0f, 1.0f, 0.0f};
        bool fixed[3] = {false, false, false};
        for (int j = 0; j < 3; j++) {
            const float colNorm = std::fabs(J[0][j]) + std::fabs(J[1][j]) +
                                  std::fabs(J[2][j]);
            if (colNorm < 1e-5f) {
                fixed[j] = true;
                p[j] = neutral[j];
            }
        }

        const float W[3] = {1.0f, 1.0f, 0.30f};   // shadow and mid lead
        float A[3][3], b[3];
        for (int i = 0; i < 3; i++) {
            b[i] = 0.0f;
            for (int j = 0; j < 3; j++) {
                A[i][j] = 0.0f;
                if (fixed[i] || fixed[j]) continue;
                for (int a = 0; a < 3; a++) A[i][j] += W[a] * J[a][i] * J[a][j];
            }
            if (fixed[i]) continue;
            for (int a = 0; a < 3; a++) b[i] -= W[a] * J[a][i] * f[a];
        }

        const float scale =
            std::fmax(std::fmax(std::fabs(A[0][0]), std::fabs(A[1][1])),
                      std::fabs(A[2][2]));
        for (int i = 0; i < 3; i++)
            A[i][i] += 1e-4f * std::fmax(scale, 1e-8f);

        float d[3] = {0.0f, 0.0f, 0.0f};
        float M[3][4];
        for (int i = 0; i < 3; i++) {
            M[i][0] = A[i][0];
            M[i][1] = A[i][1];
            M[i][2] = A[i][2];
            M[i][3] = b[i];
        }
        bool ok = true;
        for (int c = 0; c < 3 && ok; c++) {
            int piv = c;
            for (int r = c + 1; r < 3; r++)
                if (std::fabs(M[r][c]) > std::fabs(M[piv][c])) piv = r;
            if (std::fabs(M[piv][c]) < 1e-12f) {
                ok = false;
                break;
            }
            for (int j = c; j < 4; j++) std::swap(M[c][j], M[piv][j]);
            for (int r = 0; r < 3; r++) {
                if (r == c) continue;
                const float fct = M[r][c] / M[c][c];
                for (int j = c; j < 4; j++) M[r][j] -= fct * M[c][j];
            }
        }
        if (!ok) break;   // singular: hold the current point

        for (int i = 0; i < 3; i++) d[i] = M[i][3] / M[i][i];

        float maxStep = 0.0f;
        for (int j = 0; j < 3; j++) {
            const float step = std::fmin(std::fmax(d[j], -0.5f), 0.5f);
            p[j] = std::fmin(std::fmax(p[j] + step, lo[j]), hi[j]);
            maxStep = std::fmax(maxStep, std::fabs(step));
        }
        if (maxStep < 1e-4f) break;
    }

    outS = p[0];
    outG = p[1];
    outR = p[2];
}