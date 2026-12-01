// Frame orchestration for the VP path, extracted from the harness loop.
// Takes the (already wired) passes by reference so ownership stays where it
// is today; the shell can later hold them as members instead.
//
// Sequence: fused -> (full MC) -> deband (+ cheap MC) -> NLS -> present.
#pragma once

#include <GLES3/gl3.h>

#include "deband_pass.h"
#include "fused_pass.h"
#include "mc_pass.h"
#include "nls_pass.h"
#include "sdr_targets.h"
#include "yuv_input.h"

namespace uq {

struct FrameInputs {
    int panelW = 0, panelH = 0;   // panel size (NLS target)
    int sdrW = 0, sdrH = 0;       // image-area offscreen size
    bool debandOn = false;
    bool mcOn = false;            // full MC pass
    bool debandMcOn = false;      // cheap MC fused into the deband
    bool nlsOn = false;
    float debandClock = 0.0f;
    float debandThreshold = 32.0f, debandRange = 12.0f, debandGrain = 0.0f;
    float mcStrength = 0.15f, mcZoneLo = 0.15f, mcRatioCap = 1.4f;
    NlsDrawParams nls;
    GLuint letterboxQuad = 0;     // used when NLS is off (bars preserved)
};

void renderFrame(FusedPass &fused, YuvInput &input, SdrTargets &sdr,
                 McPass &mcPass, DebandPass &debandPass, NlsPass &nlsPass,
                 const FrameInputs &in);

}  // namespace uq