#include "orchestrate.h"

namespace uq {

void renderFrame(FusedPass &fused, YuvInput &input, SdrTargets &sdr,
                 McPass &mcPass, DebandPass &debandPass, NlsPass &nlsPass,
                 const FrameInputs &in) {
    if (in.sdrW < 16 || in.sdrH < 16 || in.panelW < 16 || in.panelH < 16)
        return;

    GLuint debSource = sdr.texA();
    glBindFramebuffer(GL_FRAMEBUFFER, sdr.fboA());
    glViewport(0, 0, in.sdrW, in.sdrH);
    fused.draw(input.yTexture(), input.uvTexture());

    if (in.mcOn) {
        glBindFramebuffer(GL_FRAMEBUFFER, sdr.fboB());
        glViewport(0, 0, in.sdrW, in.sdrH);
        McParams mp;
        mp.strength = in.mcStrength;
        mp.zoneLo = in.mcZoneLo;
        mp.ratioCap = in.mcRatioCap;
        mcPass.draw(sdr.texA(), fused.lutEotf(), fused.lutEnc(), in.sdrW,
                    in.sdrH, mp);
        debSource = sdr.texB();
    }

    if (in.debandOn) {
        DebandParams dp;
        dp.clock = in.debandClock;
        dp.threshold = in.debandThreshold;
        dp.range = in.debandRange;
        dp.grain = in.debandGrain;
        dp.mcOn = in.debandMcOn ? 1.0f : 0.0f;
        dp.mcStrength = in.mcStrength;
        dp.mcZoneLo = in.mcZoneLo;
        dp.mcRatioCap = in.mcRatioCap;
        if (in.nlsOn) {
            // Deband into the image-area C target, then the NLS pass presents.
            glBindFramebuffer(GL_FRAMEBUFFER, sdr.fboC());
            glViewport(0, 0, in.sdrW, in.sdrH);
            debandPass.draw(debSource, in.sdrW, in.sdrH, dp);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glViewport(0, 0, in.panelW, in.panelH);
            nlsPass.draw(sdr.texC(), in.nls);
        } else {
            // Present letterboxed through the caller's quad.
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glViewport(0, 0, in.panelW, in.panelH);
            glClearColor(0, 0, 0, 1);
            glClear(GL_COLOR_BUFFER_BIT);
            debandPass.draw(debSource, in.sdrW, in.sdrH, dp, in.letterboxQuad);
        }
    } else if (in.nlsOn) {
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glViewport(0, 0, in.panelW, in.panelH);
        nlsPass.draw(debSource, in.nls);
    }
}

}  // namespace uq