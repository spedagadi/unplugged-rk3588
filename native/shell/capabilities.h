// Capability table for the controls this BOARD cannot run.
//
// The 2.1.0 row model is shared with the Windows shell, which is the oracle, so
// every row exists here by default. A row leaves the control surface only when
// a feature is found unusable on this hardware — audited as the features are
// wired, one at a time. DBLE is the first known case.
//
// This is a SIDE table keyed by setting key, not a field in the generated row
// model, so `settings_rows.h` stays a faithful transcription and a row can never
// disappear by omission.
#pragma once

// Reasons are short and land in the log / the web page / support answers.
struct CapEntry {
    const char *key;      // setting key, e.g. "hdr.dble"
    const char *feature;  // human name shown to the user
    const char *reason;   // "compute", "unsupported", ...
};

// The 2026-11-15 audit. A row lands here when the FEATURE does not exist on
// this board (no shader, no subsystem, or it is the Windows app's own
// plumbing) — not when it is merely un-wired: un-wired rows stay visible and
// dimmed so the roadmap is honest. See SETTINGS-AUDIT.md for the per-row list.
static const CapEntry kCapabilities[] = {
    // ClipGuard: a Windows-renderer highlight-repair pass. libzion_render has
    // no equivalent, and porting it is not on the board's roadmap.
    {"hdr.cgEnabled", "ClipGuard", "Windows-only"},
    {"hdr.cgStrength", "ClipGuard", "Windows-only"},
    {"hdr.cgShape", "ClipGuard", "Windows-only"},
    {"hdr.cgFixStart", "ClipGuard", "Windows-only"},
    {"hdr.cgFull", "ClipGuard", "Windows-only"},
    {"hdr.cgKnee", "ClipGuard", "Windows-only"},
    {"hdr.cgColor", "ClipGuard", "Windows-only"},
    {"hdr.cgText", "ClipGuard", "Windows-only"},
    {"hdr.cgHot", "ClipGuard", "Windows-only"},
    {"hdr.cgHotBelow", "ClipGuard", "Windows-only"},
    {"hdr.cgGraded", "ClipGuard", "Windows-only"},
    {"hdr.cgGrid", "ClipGuard", "Windows-only"},
    {"hdr.cgLookAhead", "ClipGuard", "Windows-only"},
    {"hdr.cgView", "ClipGuard", "Windows-only"},
    {"hdr.cgOsd", "ClipGuard", "Windows-only"},

    // The board OWNS the display: there is no host HDR toggle to describe.
    // Display TRANSFER is live (the final re-encode). DISPLAY BLACK stays
    // implemented in the renderer with its shipped default 0, but its row is
    // held back from this release: the panel-floor semantics need their own
    // tuning pass before users see it.
    {"hdr.toggleDisplay", "Display target", "not a host display"},
    {"hdr.blackNits", "Display target", "future release"},
    {"hdr.maxNits", "Display target", "not a host display"},
    {"hdr.osdBright", "Display target", "not a host display"},

    // Post-FX the board does not have: adaptive sharpening (the fork's sharpen
    // pass is not in libzion_render).
    {"postfx.sharpen", "Adaptive sharpen", "not implemented"},
    {"postfx.sharpenStr", "Adaptive sharpen", "not implemented"},

    // The Windows GT7 band controller: explicitly out of scope on the board.
    {"zion.ctl", "Band controller", "GT7-only, out of scope"},

    // Windows model internals the board's three-model AutoGrade does not have.
    {"zion.shadowDehaze", "Model internals", "Windows-only"},
    {"zion.gammaTopUp", "Model internals", "Windows-only"},
    {"zion.tgtMid", "Model internals", "Windows-only"},
    {"zion.highlightRolloffCtrl", "Model internals", "Windows-only"},

    // Chroma tuner IS implemented (Windows ps_ml_chroma: ICtCp boost + trained
// skin LUT). These rows were gated when the board had only knee + hi-desat;
// leaving the gate in place made the new controls inert on the page.
// (zion.chromaKnee is a distinct key from the tone curve's zion.knee.)

    // The FULL micro-contrast pass is the 24 Hz profile; the VP path runs the
    // cheap MC fused into deband instead. Measured too expensive at 4K.
    {"zion.contrast", "Micro contrast", "compute"},
    {"zion.contrastStrength", "Micro contrast", "compute"},
    {"zion.contrastZoneLo", "Micro contrast", "compute"},
    {"zion.contrastRatioCap", "Micro contrast", "compute"},
    {"zion.contrastSkinProtect", "Micro contrast", "compute"},

    // Development instruments, not product controls. The two comparison
    // passthroughs moved OUT of this list: hdr.hdrPass (raw source) and
    // zion.debugCopyShaders (tone curve with the Zion grade bypassed) are
    // product debug controls now, wired through the VO's control file.
    // Convert to SDR: the board's output is SDR and the pipeline always
    // tone-maps, so the row cannot switch the conversion off (HDR output is a
    // separate feature). Say that instead of letting the toggle do nothing.
    {"hdr.convertToSdr", "Convert to SDR",
     "SDR output: HDR→SDR conversion is always on"},
    {"zion.debugFrameLog", "Debug", "dev"},
    {"zion.contrastDebugVis", "Debug", "dev"},
    {"zion.barsRepaint", "Debug", "dev"},
    {"zion.barsHighlight", "Debug", "dev"},

    // Segmentation masks (sky / person): ML subsystems the board does not run.
    {"zion.skyEnabled", "Sky segmentation", "not implemented"},
    {"zion.skyStrength", "Sky segmentation", "not implemented"},
    {"zion.skyOverlay", "Sky segmentation", "not implemented"},
    {"zion.personEnabled", "Person/skin", "not implemented"},
    {"zion.personStrength", "Person/skin", "not implemented"},
    {"zion.personOverlay", "Person/skin", "not implemented"},
    {"zion.skinPreserve", "Person/skin", "not implemented"},

    // The GL sampler is fixed (bilinear + the 4-tap uint fix); no SR, no
    // alternative chroma/scale kernels to choose from.
    {"out.superRes", "Video processing", "not implemented"},
    {"out.chromaScaling", "Video processing", "not implemented"},
    {"out.upscaling", "Video processing", "not implemented"},
    {"out.downscaling", "Video processing", "not implemented"},
    {"geo.mode", "Geometry", "not implemented"},
    {"geo.aspect", "Geometry", "not implemented"},
    {"geo.zoom", "Geometry", "not implemented"},
    {"geo.panX", "Geometry", "not implemented"},
    {"geo.panY", "Geometry", "not implemented"},
    {"geo.nlsFillMode", "NLS", "not implemented"},
    {"geo.nlsLock", "NLS", "not implemented"},

    // Calibration LUT: the renderer has the pipeline, the board's ingest path
    // has no loader for it yet.
    {"out.cubeLut", "Calibration LUT", "not wired"},
    {"out.cubeLutMode", "Calibration LUT", "not wired"},

    // The Windows app's own plumbing (updater, dialogs, setup wizard).
    {"sys.updateCheck", "App", "Windows app"},
    {"sys.updateNow", "App", "Windows app"},
    {"sys.resetRenderer", "App", "Windows app"},
    {"__report", "App", "Windows app"},
    {"ui.helpBanner", "App", "Windows app"},
    {"ui.showImdbRating", "App", "Windows app"},
    {"src.setup", "App", "Windows app"},
    {"src.rescan", "Input device", "fixed capture"},
    {"src.rename", "Input device", "fixed capture"},

    // (Playback rows are NOT gated: they belong to the player child and are
    // wired through mpv's IPC socket — see Router::set_player_hook.)
};
static const int kCapabilityCount =
    (int)(sizeof kCapabilities / sizeof kCapabilities[0]);

// Returns true when the key may be used. On false, `feature`/`reason` describe
// why (both may be left null by the caller).
bool cap_key_available(const char *key, const char **feature,
                       const char **reason);

// One line for the status dump: "none" or "hdr.dble (compute), ...".
const char *cap_report();