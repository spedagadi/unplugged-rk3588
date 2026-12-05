// C API around the fused renderer, for use by vo_zion (compiled as C).
//
// Takes P010 planes (the rkmpp-copy output shape) and renders the fused
// tone-map + grade into the current framebuffer (the swapchain FBO, 0 for
// DRM/EGL).
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

struct zion_render;

// ---- the settings the UI owns --------------------------------------------
// Deliberately plain C with the same field names the renderer's internals use:
// the shell (and anything else) can set these without including a GL header or
// compiling a render source. Everything mode-specific is an INPUT (see the
// frame calls), never a setting.
struct zion_tone {
    float sdrNits;      // the measured white of the display
    float exposure;     // pre-curve trim
    float ceilNits;     // 0 = "no metadata claim": the 4.8 x sdrNits fallback
    float gamutCap;     // 1.0 = the Windows reference
    float refWhite;
};
struct zion_grade {
    float on, S, g, R, toe, knee, guard, hiKnee, hiDesat, blackFloor;
};
// CHROMA + TASTE (Windows ps_ml_chroma.hlsl + ps_ml_taste.hlsl), live.
//
// Chroma is a user TASTE control (the Natural->Fire tuner); shadow/punch are
// the TONE MAPPING rail's user trims. Both run AFTER the automatic grade —
// one owner per axis, user last — and both are exact no-ops at their defaults
// (chromaOn = 0, shadow = punch = 0).
struct zion_taste {
    int chromaOn;          // master gate
    float neutral;         // Ct/Cp gain at/below the knee (Windows: 1.20)
    float fire;            // Ct/Cp gain at peak (1.30 effective; config says 1.35,
                           // but Windows' own clamp is 1.3)
    float knee;            // I where the neutral->fire ramp starts (0.55)
    float skin;            // skin protection strength 0..1 (0.95)
    float shadow;          // shadow detail, normalised -1..1
    float punch;           // contrast, normalised -1..1
};
struct zion_nls {
    int enabled;
    int axis;           // 1 horizontal, 2 vertical, 3 split
    float split;        // shareX for axis 3
    float strength, center, curve;
    float maxStretch;   // Max distortion budget (cap == 1.0 is a real budget)
    float barFill;      // 0..1, bars removed
    float cropX, cropY; // post-NLS crop
};

// Per-frame Dolby Vision metadata, copied out of the RPU (pl_dovi_metadata).
// Matrices are row-major: m[row*3 + col]. Everything except nonlinear_offset
// and nlq_offset is already normalised the way the shader consumes it.
struct zion_dv_meta {
    int on;
    int nlq_active;                 // FEL residual present (and EL bound)
    int bl_bit_depth;               // 10 for P010
    float nonlinear_offset[3];      // ycc_to_rgb offset, composed-signal units
    float ycc_to_rgb[9];            // RPU nonlinear matrix
    float rgb_to_lms[9];            // RPU linear matrix
    int num_pivots[3];
    float pivots[3][9];
    float poly[3][8][3];            // x^0, x^1, x^2 per pivot segment
    int method[3][8];               // 0 = polynomial, 1 = MMR
    int mmr_order[3][8];            // 1..3, when method is 1
    float mmr_constant[3][8];
    float mmr_coeffs[3][8][3][7];   // per order: xyz then the four cross terms
    float nlq_offset[3];            // EL codes
    float nlq_slope[3], nlq_threshold[3], nlq_max[3];
};

struct zion_render *zion_render_new(void);
void zion_render_free(struct zion_render *z);

// ---------------------------------------------------------------------------
// Scene statistics (the ML feature vector) for the frames that follow.
//
// The player's grade is meant to run in AUTO â€” the three .plxgb models predict
// per scene from these features â€” and NLS takes its active-picture rect from
// the same pass's bar bounds. Extraction is a 256x144 tile rendered from the
// luma/chroma planes with an asynchronous readback, so it costs ~0.1 ms of GPU
// plus a queued 147 KB transfer and lands ONE frame late.
//
// zion_render_get_features returns the publish counter (0 = nothing yet); pass
// the last value seen to know whether anything changed.
void zion_render_features_enable(struct zion_render *z, int on);

// AUTO grade: predict gamma / highlight rolloff / shadow recovery per scene
// from the feature vector (the three .plxgb models), overriding the g/R/toe/
// guard values passed to zion_render_params. Everything else the caller passes
// stays authoritative. Implies zion_render_features_enable(z, 1).
// modelsDir may be NULL -> ZION_ML_DIR, else /home/pi/models.
// Returns 0 if the models cannot be loaded (the dial values are then kept).
int zion_render_auto_grade(struct zion_render *z, int on, const char *modelsDir);

// The source is gamma-encoded SDR (BT.709), not PQ: bypass the tone map rather
// than running SDR through a PQ curve. The capture path decides this from the
// signal; the file player from mpv's params.
void zion_render_set_source_sdr(struct zion_render *z, int on);
void zion_render_set_input_bt709(struct zion_render *z, int on);

// Active-picture rect from the detected bars, {left, bottom, right, top} in
// source UV (bottom-up), i.e. exactly NlsDrawParams::active. Uses the Windows
// policy: a 90-frame union, kArmRows = 2, inclusive outward. Returns 1 when a
// rect is published (bars armed), 0 for "whole frame" / nothing yet.
int zion_render_active_rect(struct zion_render *z, float out[4]);

// One-shot view of what the renderer last did â€” the UI binds to THIS instead of
// parsing stderr (ZION_STATUS_API_VERSION changes when the layout does).
struct zion_status {
    int srcW, srcH;             // source geometry of the last frame
    unsigned featureFrame;      // scene-statistic vectors published
    int barsArmed;              // active[] is a detected rect, not the frame
    float active[4];            // {left, bottom, right, top}, bottom-up UV
    int nlsOn;
    float nlsOut[4], nlsRatio[2];   // geometry actually applied this frame
    float grade[4];             // g / R / toe / guard actually applied
    int gradeOn;
    float gpuMs;                // end-to-end frame time, 30-frame average (0 = untimed)
    // The WORK window: from after the presenter reaps the previous flip to the
    // glFinish before the next flip. gpuMs includes the flip wait, which pins it
    // at the display cadence and hides a stage being toggled; this does not.
    float gpuWorkMs;            // 30-frame average (0 = untimed)
    // Active MMR reshape grid: 0 = exact per-pixel, 64/96/128 = 3-D LUT.
    int dvLutN;
    int dither10;               // output TPDF dither at the 10-bit quantiser
    // Grade LUT grid: 0 = exact per-pixel chain, else the baked N^3 chain.
    int gradeLutN;
    int chromaOn;               // chroma tuner master gate
    float tasteShadow, tastePunch;   // applied -1..1 dials
    // Resolved output primaries: 0 = BT.709, 1 = BT.2020, 2 = DCI-P3 (D65).
    int outputGamut;
    // The subtitle block found in the frame's bars, and the picture's bottom
    // edge with that block excluded — SOURCE rows, top-down, as EDGES (subTop =
    // the block's first row, subBot = one past its last, picBottom = one past
    // the picture's last). subValid = 0 when this frame carries no block in a
    // bar, which is also the case for captions authored INSIDE the picture.
    //
    // mpv composites subtitles into the frame (--vf=sub), so this measures what
    // was DELIVERED, not what mpv was asked to draw. A placement decision needs
    // it because mpv's sub-pos is a SHIFT of the disc's authored position: a
    // constant would misplace whichever title authored captions on the other
    // side of the bar line.
    int subValid, subTop, subBot, picBottom;
    // The scene reading the AUTO grade last consumed, in nits. The INFO card's
    // MEASURED block is this: the only feedback that proves the picture the
    // models see is the picture on screen. 0 = no reading yet.
    float scenePeakNits, sceneMeanNits;
};
#define ZION_STATUS_API_VERSION 4
void zion_render_status(struct zion_render *z, struct zion_status *out);
unsigned zion_render_get_features(struct zion_render *z, float *feat, int nfeat,
                                  int *barTop, int *barBottom, int *barLeft,
                                  int *barRight, int *blank);

// ---------------------------------------------------------------------------
// Post chain (the VP path's stages, shared so the player gets them by config).
// With every stage off the frame is drawn straight to the framebuffer exactly
// as before the library existed.
//
//   fused -> [MC] -> [deband / dither] -> present
//
// "Dither" IS the deband pass's animated grain (MPC-BE): threshold 0 disables
// the smoothing and keeps the grain, which is how Windows dithers to 8 bit.
// NLS is wired: with nlsOn the warp owns the panel rect (see
// zion_render_active_rect for the active picture) and the deband renders the
// image area at source resolution for it.
struct zion_post {
    int ditherOn;
    float ditherGrain;          // MPC-BE grain units (16 = the mild default)
    int debandOn;
    float debandThreshold, debandRange, debandGrain;
    int mcOn;                   // the FULL micro-contrast pass
    // The cheap MC fused INTO the deband pass (MPC-BE's own). The VP profile
    // runs this instead of the full pass; the player runs neither.
    int debandMcOn;
    float mcStrength, mcZoneLo, mcRatioCap;
    int nlsOn;
    float nlsStrength, nlsCenter, nlsCurve;
    // NLS geometry dials (see NlsSettings). 0/false leaves the field a no-op;
    // the defaults are the shipped ones (horizontal, Max distortion 1.4,
    // bars fully removed).
    int nlsAxis;
    float nlsSplit, nlsMaxStretch, nlsBarFill;
    float clock;                // grain seed: 0 static, advancing = animated
};

// vp* is the image rectangle inside the framebuffer (aspect fit); the post
// chain renders at that size and presents into it.
void zion_render_set_post(struct zion_render *z, const struct zion_post *p);
// Separate setters preserve the zion_post ABI used by existing player builds.
void zion_render_set_deband_iterations(struct zion_render *z, int iterations);
void zion_render_set_nls_crop(struct zion_render *z, float x, float y);

// Source geometry; call again when it changes.
bool zion_render_setup(struct zion_render *z, int srcW, int srcH);

// Shipped chain parameters (Windows oracle defaults).
void zion_render_params(struct zion_render *z,
                        float sdrNits, float exposure, float ceilNits,
                        float gamutCap, float refWhite,
                        float gradeOn, float g, float R, float toe,
                        float knee, float guard, float hiKnee,
                        float hiDesat, float blackFloor);

// Tone-map bypass, live (A/B instrument): on=0 skips the tone curve so its
// cost is visible in the frame time. Survives later zion_render_params() calls,
// which otherwise reset it to on.
void zion_render_set_tone_enabled(struct zion_render *z, int on);

// Live MMR reshape: 0 = exact per-pixel, 64/96/128 = 3-D LUT grid. Recreates
// the atlas on change; call with the GL context current.
void zion_render_set_dv_lut(struct zion_render *z, int n);

// Output-quantiser dither (TPDF 1 LSB at 10 bits). On by default.
void zion_render_set_dither10(struct zion_render *z, int on);

// DISPLAY TARGET (Windows hdr.transfer / hdr.blackNits).
//   transfer: 0 = Gamma 2.2, 1 = Gamma 2.4, 2 = BT.1886, 3 = sRGB,
//             4 = Gamma 2.0, 5 = follow source (no re-encode; the default).
//   blackNits: the panel's measured black in nits, relative to the SDR white
//             (hdr.sdrNits): the floor the tone map maps into and the black
//             BT.1886 is built from. 0 = no-op.
// Survives later zion_render_params() calls, like the output gamut.
void zion_render_set_display(struct zion_render *z, int transfer,
                             float blackNits);

// Chroma tuner + user taste trims (see zion_taste). Survives later
// zion_render_params() calls, which rebuild the grade from the dials.
void zion_render_set_taste(struct zion_render *z, const struct zion_taste *t);

// DEBUG COMPARISON MODES, matching the Windows renderer's two passthroughs:
//   source passthrough  — emit the decoded source signal with NO tone curve,
//                         matrix, grade or encode (the raw PQ/BT.2020 signal).
//                         row hdr.hdrPass.
//   grade bypass        — keep the tone curve and gamut conversion but bypass
//                         the Zion grade (the model/dial curve), so a paused
//                         frame shows exactly what the grade is doing.
//                         row zion.debugCopyShaders.
void zion_render_set_passthrough(struct zion_render *z, int on);
void zion_render_set_grade_bypass(struct zion_render *z, int on);

// Grade LUT grid: 0 = exact per-pixel chain, 32/64/96 = bake the chain into a
// 3-D atlas. The exact path stays the quality reference (probe: ZION_GRADE_PROBE).
void zion_render_set_grade_lut(struct zion_render *z, int n);

// Output primaries, the Windows hdr.outputGamut meanings:
//   0 = convert to BT.709 (default), 1 = keep BT.2020, 2 = DCI-P3 (D65),
//   3 = follow source (resolved to BT.2020 on this HDR/DV path).
// The converter matrix changes, the 709 capacity constraint runs only for 0,
// and the KMS connector Colorspace is set to match, using this kernel's enum
// (dumped by tools/dv-p7/dump_colorspace.c): 709 = 7 (opRGB), BT.2020 = 9
// (BT2020_RGB), DCI-P3 D65 = 11 (DCI-P3_RGB_D65). A refused value leaves the
// sink unchanged and logs.
void zion_render_set_output_gamut(struct zion_render *z, int mode);

// Dolby Vision mapping for the frames that follow. NULL (or on = 0) renders
// the base layer through the plain BT.2020 path.
void zion_render_set_dv(struct zion_render *z, const struct zion_dv_meta *m);

// Render one frame: P010 luma/chroma planes, output size = panel.
// el* is the enhancement layer (may be all NULL) for FEL composition.
// vp* is the destination rectangle inside the framebuffer (aspect fit);
// flipY inverts the source vertically for top-down surfaces.
void zion_render_frame(struct zion_render *z,
                       const void *y, int ystride,
                       const void *uv, int uvstride,
                       const void *elY, int elYstride,
                       const void *elUV, int elUVstride, int elW, int elH,
                       int srcW, int srcH, int outW, int outH,
                       int vpX, int vpY, int vpW, int vpH, int flipY);

// Zero-copy variant: one dmabuf holding packed 10-bit 4:2:0 (MPP NV15), as
// delivered by --hwdec=rkmpp. The buffer is imported as a single R8 EGLImage
// (width = pitch, height = luma rows + chroma rows) and unpacked on the GPU by
// YuvInput, so no pixel data crosses the CPU. Geometry arguments match
// zion_render_frame.
// Enhancement layer for the dmabuf path (system-memory planes, uploaded).
void zion_render_upload_el(struct zion_render *z, const void *elY, int elYstride,
                           const void *elUV, int elUVstride, int elW, int elH);

// Enhancement layer for the zero-copy path: the EL is DRMPRIME too, so it gets
// the same import+unpack treatment as the base layer.
void zion_render_upload_el_dmabuf(struct zion_render *z, int fd, int pitch,
                                  int yOffset, int cOffset, int elW, int elH);

void zion_render_frame_dmabuf(struct zion_render *z,
                              int fd, int pitch,
                              int yOffset, int cOffset,
                              int srcW, int srcH, int outW, int outH,
                              int vpX, int vpY, int vpW, int vpH, int flipY);

// ---------------------------------------------------------------------------
// CAPTURE INGEST (VP mode): the caller has imported one frame's packed planes
// as a single R8 texture `tex` of texW x texH texels (Y rows, then chroma rows,
// exactly like the dmabuf import). Everything from the unpack onward â€” scene
// features, AUTO grade, bar policy, fused pass, deband/MC, NLS, present â€” is
// the same code the player runs.
//
// kind selects the packed layout:
//   0 = 10-bit packed 4:2:2 (NV20, an HDR10 capture)
//   1 =  8-bit 4:2:2   (NV16 â€” what the RX delivers for a Dolby Vision source)
//   2 =  8-bit 4:2:0   (NV12)
//   3 =  8-bit 4:4:4   (NV24)
//   4 = 10-bit packed 4:2:0 (NV15)
// Compile/allocate capture ingress and AUTO/grade resources before STREAMON.
// Does not consume a frame, update scene history or change scanout.
int zion_render_prepare_r8(struct zion_render *z, int kind, int srcW, int srcH);
int zion_render_frame_r8_checked(struct zion_render *z, unsigned tex, int kind,
                                 int capW, int srcW, int srcH, int outW, int outH,
                                 int vpX, int vpY, int vpW, int vpH, int flipY);
void zion_render_frame_r8(struct zion_render *z, unsigned tex, int kind,
                          int capW, int srcW, int srcH, int outW, int outH,
                          int vpX, int vpY, int vpW, int vpH, int flipY);

// PLAYER INGEST (in-process mpv render API): an RGB F16 texture already in the
// source domain (PQ, or gamma-encoded when sdrEncoded). Same chain from the
// fused pass onward. There is no luma/chroma pair here, so the scene
// statistics do not run on this path (use the AUTO grade through vo_zion, or
// set the dials).
void zion_render_frame_rgb(struct zion_render *z, unsigned tex, int sdrEncoded,
                           int srcW, int srcH, int outW, int outH,
                           int vpX, int vpY, int vpW, int vpH, int flipY);

// Quality instrument: keep the last drawn framebuffer in memory ("latch"),
// then write it as a binary PPM. The latch is cheap enough to run per frame
// for one test session; the write happens once, on teardown.
bool zion_render_snapshot_latch(struct zion_render *z, int w, int h);
bool zion_render_snapshot_write(struct zion_render *z, const char *path);
// Same latched frame as 8-bit RGBA PNG (zlib). The live "save as PNG" control
// serves this file to the page; PPM stays for the probe tooling.
bool zion_render_snapshot_write_png(struct zion_render *z, const char *path);

// Cheap proof that a mode change actually reached the GPU: read back a small
// block around the centre of the frame and return its hash. A toggle that
// changed the picture changes the hash; a stale frame repeats it. Costs one
// pipeline sync, so call it only on a mode change, never per frame.
unsigned zion_render_center_hash(struct zion_render *z, int w, int h);

// ---------------------------------------------------------------------------
// DISPLAY OWNERSHIP — the KMS presenter
//
// The vendor EGL has no 10-bit window config and gbm refuses every 10-bit bo, so
// any swapchain this library could borrow is 8-bit for good. With this presenter
// the library allocates its own scanout buffers in a format the VOP2 accepts at
// 10-bit (XB30 + AFBC 16x16, imported to Mali as AB30), draws each frame into
// one, and flips it: no window surface, no swapchain. This is the recipe proven
// on this board on 2026-11-09 (native/hdmi/HANDOFF-colour-and-hdr.md §11).
//
// The caller must hold DRM master on cfg->cardFd (no desktop session, no other
// DRM client) and must have an EGL context current when calling init — the
// dma-buf import happens on that context. While active, the frame calls ignore
// the out/vp geometry they are given and present into the panel instead, so the
// caller's swapchain is no longer used and must not also be flipped.
struct zion_present_cfg {
    int cardFd;         // borrowed; the library never closes it
    int depth;          // 10 = 30-bit deep colour, 8 = plain XR24
    // The vertical rate to drive, Hz. 0 = the connector's preferred mode.
    // Frame-rate matching: an integer multiple of the source rate (47.952 for
    // 23.976 film, or 23.976 itself) removes the repeat-one-frame-every-12
    // judder a 50 Hz panel produces. A rate the EDID does not list is
    // synthesised by scaling the closest mode's pixel clock, and falls back to
    // that mode if the sink refuses it.
    double targetHz;
    int width, height;  // 0 = preferred
    int nbuf;           // 1..8; 0 = 3 (buffered VP uses 8)
    int colorspace;     // -1 = leave alone, else the Colorspace enum (9 = BT2020_RGB)
    int quant;          // -1 = leave alone (2 = full range)
};
int zion_render_present_init(struct zion_render *z,
                             const struct zion_present_cfg *cfg);
// VP-only FIFO: GPU-complete frames are displayed in order by a separate
// thread. Call after init, before the first frame; cfg.nbuf must be >= prefill+2.
// GL calls remain on the caller's thread. Stop/re-init to change output timing.
int zion_render_present_buffered(struct zion_render *z, int prefill);
// After capture preparation and presenter init, before enabling buffered
// output/STREAMON: warm GPU variants without publishing scene history or flips.
int zion_render_warm_r8(struct zion_render *z, unsigned tex,
                        int capW, int srcW, int srcH);
// Stop the display worker before another presenter takes the CRTC. Buffers
// remain alive/on glass until shutdown; resuming requires re-init.
void zion_render_present_suspend(struct zion_render *z);
void zion_render_present_shutdown(struct zion_render *z);
int zion_render_present_active(struct zion_render *z);
int zion_render_present_depth(struct zion_render *z);
// The panel size the presenter is driving (0/0 when inactive).
int zion_render_present_size(struct zion_render *z, int *w, int *h);

struct zion_present_stats {
    unsigned long long frames, repeats, failures, timeouts;
};
int zion_render_present_stats(struct zion_render *z,
                              struct zion_present_stats *out);
// PQ output: static metadata goes on the connector, and eotf=PQ is what puts the
// sink into HDR. Leave it off for a tone-mapped SDR output.
int zion_render_present_hdr(struct zion_render *z, int on, int maxCll,
                            int maxFall);

// ---------------------------------------------------------------------------
// OVERLAYS — subtitles drawn by us, not burned into the video
//
// --vf=sub composites subtitles into the frame, which needs a writable CPU
// frame; zero-copy has none. So the VO asks mpv for the OSD bitmaps
// (osd_draw with a formats array of BGRA only, which converts PGS and text
// alike) and hands each one here. They are blended into the panel target after
// the video, in the same buffer and the same flip, so zero-copy is preserved.
//
// Call begin() once per frame before collecting, then upload/add per part, then
// draw the frame as usual: the overlays are drawn by the frame call itself.
// Rects are PANEL pixels with a top-left origin.
void zion_render_overlay_begin(struct zion_render *z);
// fmt: 0 = BGRA byte order (what mpv's draw_bmp and libass conversion produce),
//      1 = RGBA. Returns a handle for add(), valid until the next begin().
unsigned zion_render_overlay_upload(struct zion_render *z, const void *px,
                                    int w, int h, int stride, int fmt);
// Same, for a texture that must survive across frames (the INFO card). It lives
// in a slot the per-frame ring never reuses, so later uploads cannot take it.
unsigned zion_render_overlay_upload_static(struct zion_render *z,
                                           const void *px, int w, int h,
                                           int stride, int fmt);
int zion_render_overlay_update_static(struct zion_render *z, int x, int y,
                                      int w, int h, const void *px, int stride);
void zion_render_overlay_add_alpha(struct zion_render *z, unsigned tex, int x,
                                   int y, int w, int h, float alpha);
// Free the texture upload_static() owns (the card is a full-panel image).
void zion_render_overlay_release_static(struct zion_render *z);
// The card on a hardware overlay plane (zero per-frame render cost). 0 = no
// plane on this board; use the overlay texture path instead.
int zion_render_card_show(struct zion_render *z, const void *px, int w, int h,
                          int stride);
void zion_render_card_hide(struct zion_render *z);
// OSD stage: blend this texture over the panel rect (panel pixels, top-left
// origin) inside the pass that writes the panel. tex = 0 removes the stage.
void zion_render_set_osd(struct zion_render *z, unsigned tex, int x, int y,
                         int w, int h, float alpha);
int zion_render_card_patch(struct zion_render *z, int x, int y, int w, int h,
                           const void *px, int stride);
void zion_render_overlay_add(struct zion_render *z, unsigned tex, int x, int y,
                             int w, int h);

#ifdef __cplusplus
}
#endif

