// Auto-generated from rows_210.py (transcribed from native_ui.cpp
// g_rows[]). Do not edit: re-run tools/gen_settings_rows.py.
#pragma once
struct Row210 {
    int group;
    const char *kind;
    const char *section;
    const char *label;
    const char *key;
    // double, not int: fractional defaults (0.21, 1.78, ...) were being
    // truncated by an int here, so those controls started at the wrong
    // value. Found by tools/dv-p7/check_schema.py.
    double def;
    double mn, mx, st;
    int dev, curves;
    const char *opts;      // labels, \x1f separated
    const char *optvals;   // | separated option values
};
static const Row210 kRows210[] = {
    {0, "track", "AUDIO", "Track", "pb.audioTrack", 0, 0, 0, 0, 0, 0, "", ""},
    {0, "combo", "AUDIO", "HD audio", "audio.mode", 1, 0, 0, 0, 0, 0, "Bitstream\037PCM", "1|0"},
    {0, "slider", "AUDIO", "Delay", "pb.audioDelay", 0, -500, 500, 0.01, 0, 0, "", ""},
    // Playback PREFERENCES (global, not per file): the launch selects the
    // preferred audio language, and the subtitle default. Values are indices
    // into kLangCodes[] in unplugged_shell.cpp; 0 = Any/no preference.
    {0, "combo", "AUDIO", "Preferred language", "pb.prefAudioLang", 0, 0, 0, 0, 0, 0, "Any\037English\037German\037French\037Spanish\037Italian\037Portuguese\037Dutch\037Russian\037Polish\037Turkish\037Swedish\037Norwegian\037Danish\037Finnish\037Japanese\037Korean\037Chinese\037Hindi\037Arabic\037Czech\037Greek\037Hebrew\037Hungarian\037Romanian\037Ukrainian", "0|1|2|3|4|5|6|7|8|9|10|11|12|13|14|15|16|17|18|19|20|21|22|23|24|25"},
    {0, "subtrack", "SUBTITLES", "Track", "pb.subTrack", 0, 0, 0, 0, 0, 0, "", ""},
    {0, "combo", "SUBTITLES", "Show", "pb.prefSubs", 0, 0, 0, 0, 0, 0, "Auto\037Always\037Never", "0|1|2"},
    {0, "combo", "SUBTITLES", "Preferred language", "pb.prefSubLang", 0, 0, 0, 0, 0, 0, "Any\037English\037German\037French\037Spanish\037Italian\037Portuguese\037Dutch\037Russian\037Polish\037Turkish\037Swedish\037Norwegian\037Danish\037Finnish\037Japanese\037Korean\037Chinese\037Hindi\037Arabic\037Czech\037Greek\037Hebrew\037Hungarian\037Romanian\037Ukrainian", "0|1|2|3|4|5|6|7|8|9|10|11|12|13|14|15|16|17|18|19|20|21|22|23|24|25"},
    // TV episode chaining (GLOBAL, like the language preferences: not part of a
    // preset). On: after an episode ends a 5 s countdown starts the next one;
    // any remote key cancels and returns to TV Shows. Off: the player returns
    // to the episode list with the finished episode selected.
    {0, "bool", "PLAYBACK", "Play next episode automatically", "pb.prefAutoNextEpisode", 1, 0, 0, 0, 0, 0, "", ""},
    {1, "port", "Input Device", "", "", 0, 0, 0, 0, 0, 0, "", ""},
    {1, "port", "Input Device", "", "", 0, 0, 0, 0, 0, 0, "", ""},
    {1, "port", "Input Device", "", "", 0, 0, 0, 0, 0, 0, "", ""},
    {1, "port", "Input Device", "", "", 0, 0, 0, 0, 0, 0, "", ""},
    {1, "port", "Input Device", "", "", 0, 0, 0, 0, 0, 0, "", ""},
    {1, "port", "Input Device", "", "", 0, 0, 0, 0, 0, 0, "", ""},
    {1, "port", "Input Device", "", "", 0, 0, 0, 0, 0, 0, "", ""},
    {1, "port", "Input Device", "", "", 0, 0, 0, 0, 0, 0, "", ""},
    {1, "port", "Input Device", "", "", 0, 0, 0, 0, 0, 0, "", ""},
    {1, "port", "Input Device", "", "", 0, 0, 0, 0, 0, 0, "", ""},
    {1, "port", "Input Device", "", "", 0, 0, 0, 0, 0, 0, "", ""},
    {1, "port", "Input Device", "", "", 0, 0, 0, 0, 0, 0, "", ""},
    {1, "port", "Input Device", "", "", 0, 0, 0, 0, 0, 0, "", ""},
    {1, "port", "Input Device", "", "", 0, 0, 0, 0, 0, 0, "", ""},
    {1, "port", "Input Device", "", "", 0, 0, 0, 0, 0, 0, "", ""},
    {1, "port", "Input Device", "", "", 0, 0, 0, 0, 0, 0, "", ""},
    {1, "action", "Input Device", "⟳  Rescan inputs", "src.rescan", 0, 0, 0, 0, 0, 0, "", ""},
    {1, "action", "Input Device", "✎  Rename inputs…", "src.rename", 0, 0, 0, 0, 0, 0, "", ""},
    {1, "action", "Input Device", "▶  First-time setup… (restarts app)", "src.setup", 0, 0, 0, 0, 0, 0, "", ""},
    {2, "bool", "TONE MAPPING", "Prefer DV over PQ/HLG", "hdr.preferDoVi", 0, 0, 0, 0, 1, 0, "", ""},
    // Live: the tone-curve bypass (the renderer's curveOn). Owner: vo_zion's
    // control file. Off shows the un-curved signal and what the curve costs.
    // ONE curve ships on this box: Unplugged (Hable). The GT7 Adapt curve and
    // its dials (blend/fade/adapt/shoulder/desat, debug view), the soft-knee
    // group and title peak were culled: they were gated to curve ids this
    // product does not expose, so they could never appear — and they made the
    // settings page read like a different product's tuning surface.
    {2, "bool", "Tonemap", "Tone map", "hdr.toneMap", 1, 0, 0, 0, 0, 0, "", ""},
    {2, "bool", "Tonemap", "Convert to SDR", "hdr.convertToSdr", 0, 0, 0, 0, 0, 0, "", ""},
    {2, "slider", "Tonemap", "SDR display nits", "hdr.sdrNits", 80, 25, 400, 1, 0, 0, "", ""},
    {2, "combo", "Tonemap", "Tone curve", "hdr.toneMapCurve", 7, 0, 0, 0, 0, 0, "Unplugged", "7"},
    {2, "slider", "Tonemap", "Exposure", "hdr.exposureTrim", 0, -5, 5, 1, 0, 0, "", ""},
    {2, "slider", "Tonemap", "Shadow detail", "hdr.shadowLift", 0, -5, 5, 1, 0, 0, "", ""},
    {2, "slider", "Tonemap", "Contrast", "hdr.punch", 0, -5, 5, 1, 0, 0, "", ""},
    {2, "combo", "Tonemap", "Output gamut", "hdr.outputGamut", 0, 0, 0, 0, 0, 0, "Follow source\037BT.709 (standard)\037BT.2020 (wide)\037DCI-P3 (D65)", "3|0|1|2"},
    {2, "slider", "Tonemap", "Gamut capacity (709)", "hdr.gamutCap", 1.0, 0.2, 1.0, 0.01, 0, 0, "", ""},
    {2, "slider", "Tonemap", "Highlight desat", "hdr.hiDesat", 0, 0, 1, 0.01, 0, 0, "", ""},
    {2, "combo", "DISPLAY TARGET", "Windows HDR", "hdr.toggleDisplay", 0, 0, 0, 0, 0, 0, "Do not change\037On (fullscreen)\037On\037On/off (fullscreen)\037On/off", "0|1|2|3|4"},
    // Default is the Windows renderer's own: 5 = Follow source.
    {2, "combo", "DISPLAY TARGET", "Display transfer", "hdr.transfer", 5, 0, 0, 0, 0, 0, "Follow source\037Gamma 2.2\037Gamma 2.4\037BT.1886\037sRGB\037Gamma 2.0", "5|0|1|2|3|4"},
    {2, "slider", "DISPLAY TARGET", "Static nits (max)", "hdr.maxNits", 1000, 10, 1000, 5, 0, 0, "", ""},
    {2, "slider", "DISPLAY TARGET", "Display black (nits)", "hdr.blackNits", 0, 0, 2, 0.001, 0, 0, "", ""},
    {2, "slider", "DISPLAY TARGET", "Subtitle/OSD brightness", "hdr.osdBright", 0, 0, 100, 1, 0, 0, "", ""},
    {2, "bool", "POST-FX", "Adaptive sharpen", "postfx.sharpen", 0, 0, 0, 0, 0, 0, "", ""},
    {2, "slider", "POST-FX", "Sharpen strength", "postfx.sharpenStr", 1.0, 0.3, 1.5, 0.01, 0, 0, "", ""},
    {2, "bool", "POST-FX", "Deband", "postfx.deband", 0, 0, 0, 0, 0, 0, "", ""},
    // The CHEAP micro-contrast fused into the deband pass (MPC-BE's own), not
    // the full 9-tap pass — that one is zion.contrast and is correctly gated
    // as too expensive at 4K. Live via the VO's control file.
    // Micro-contrast is ON by default (product rule): the cheap MC fused into the
    // deband pass is the look; the row stays editable.
    {2, "bool", "POST-FX", "Micro-contrast", "postfx.mc", 1, 0, 0, 0, 0, 0, "", ""},
    // Output-quantiser dither (TPDF 1 LSB at 10 bits), not the deband grain.
    {2, "bool", "POST-FX", "10-bit dither", "out.dither10", 1, 0, 0, 0, 0, 0, "", ""},
    {2, "slider", "POST-FX", "Deband threshold", "postfx.debandThresh", 32, 0, 256, 1, 0, 0, "", ""},
    {2, "slider", "POST-FX", "Deband range", "postfx.debandRange", 16, 1, 64, 1, 0, 0, "", ""},
    {2, "slider", "POST-FX", "Deband iterations", "postfx.debandIter", 1, 1, 4, 1, 0, 0, "", ""},
    {2, "slider", "POST-FX", "Deband grain", "postfx.debandGrain", 24, 0, 128, 1, 0, 0, "", ""},
    {3, "bool", "", "Enable ML grade", "zion.enabled", 0, 0, 0, 0, 0, 0, "", ""},
    // Dolby Vision MMR reshape: the per-frame 3-D LUT vs the exact per-pixel
    // polynomial. Live: the VO rebuilds the atlas on change.
    {3, "combo", "DOLBY VISION", "DV MMR reshape", "zion.mmrLut", 96, 0, 0, 0, 0, 0, "Off\03764\03796\037128", "0|64|96|128"},
    {3, "action", "", "⟲  Reset grade to defaults", "zion.reset", 0, 0, 0, 0, 0, 0, "", ""},
    {3, "bool", "TONE CURVE", "Band controller", "zion.ctl", 0, 0, 0, 0, 0, 0, "", ""},
    {3, "combo", "TONE CURVE", "Mode", "zion.toneMode", 0, 0, 0, 0, 0, 0, "Auto\037Manual\037Off", "2|1|0"},
    {3, "slider", "TONE CURVE", "Shadow", "zion.shadowToe", 0, 0, 0.4, 0.01, 0, 0, "", ""},
    {3, "slider", "TONE CURVE", "Shadow dehaze", "zion.shadowDehaze", 0, 0, 1.0, 0.01, 0, 0, "", ""},
    {3, "slider", "TONE CURVE", "Gamma", "zion.gamma", 1, 0.5, 1.5, 0.01, 0, 0, "", ""},
    {3, "slider", "TONE CURVE", "Gamma top-up", "zion.gammaTopUp", 0, -0.5, 0.5, 0.01, 0, 0, "", ""},
    {3, "slider", "TONE CURVE", "Mid-tone target", "zion.tgtMid", 0, 0.0, 0.95, 0.01, 0, 0, "", ""},
    // The whole pointwise chain (grade + chroma + gamut + taste) baked into a
    // 3-D LUT. Off = exact per-pixel, the quality reference the probe compares.
    {3, "combo", "TONE CURVE", "Grade LUT", "zion.gradeLut", 96, 0, 0, 0, 0, 0, "Exact\03732\03764\03796", "0|32|64|96"},
    {3, "slider", "TONE CURVE", "Highlight", "zion.highlight", 0, -0.3, 0.4, 0.01, 0, 0, "", ""},
    {3, "slider", "TONE CURVE", "Highlight shoulder", "zion.highlightRolloffCtrl", 0, -0.2, 0.2, 0.01, 0, 0, "", ""},
    {3, "combo", "CHROMA", "Mode", "zion.chromaMode", 0, 0, 0, 0, 0, 0, "Default\037Manual\037Off", "0|1|2"},
    // Windows shipped values (ps_ml_chroma: Neutral 1.20, Fire 1.35, Knee
    // 0.55, Skin 0.95). The knee used to share the tone curve's zion.knee key,
    // so moving it also moved the grade — renamed to zion.chromaKnee.
    {3, "slider", "CHROMA", "Normal", "zion.chN", 1.20, 1.0, 1.3, 0.01, 0, 0, "", ""},
    {3, "slider", "CHROMA", "Fire", "zion.chF", 1.30, 1.0, 1.3, 0.01, 0, 0, "", ""},
    {3, "slider", "CHROMA", "Knee", "zion.chromaKnee", 0.55, 0.1, 0.9, 0.01, 0, 0, "", ""},
    {3, "slider", "CHROMA", "Skin", "zion.skin", 0.95, 0.5, 1.0, 0.01, 0, 0, "", ""},
    {3, "bool", "MICRO CONTRAST", "Enable", "zion.contrast", 0, 0, 0, 0, 0, 0, "", ""},
    {3, "slider", "MICRO CONTRAST", "Strength", "zion.contrastStrength", 0.15, 0, 0.5, 0.01, 0, 0, "", ""},
    {3, "slider", "MICRO CONTRAST", "Zone lo", "zion.contrastZoneLo", 0.15, 0, 0.6, 0.01, 0, 0, "", ""},
    {3, "slider", "MICRO CONTRAST", "Ratio cap", "zion.contrastRatioCap", 1.4, 1.0, 2.0, 0.01, 0, 0, "", ""},
    {3, "slider", "MICRO CONTRAST", "Skin protect", "zion.contrastSkinProtect", 0.65, 0, 1.0, 0.01, 0, 0, "", ""},
    {3, "bool", "DEBUG", "HDR passthrough", "hdr.hdrPass", 0, 0, 0, 0, 0, 0, "", ""},
    {3, "bool", "DEBUG", "Tone curve passthrough", "zion.debugCopyShaders", 0, 0, 0, 0, 0, 0, "", ""},
    {3, "bool", "DEBUG", "Frame log", "zion.debugFrameLog", 0, 0, 0, 0, 0, 0, "", ""},
    {3, "bool", "DEBUG", "MC heat", "zion.contrastDebugVis", 0, 0, 0, 0, 0, 0, "", ""},
    {3, "bool", "BLACK BARS", "Repaint bars", "zion.barsRepaint", 0, 0, 0, 0, 0, 0, "", ""},
    {3, "bool", "BLACK BARS", "Highlight bars", "zion.barsHighlight", 0, 0, 0, 0, 0, 0, "", ""},
    {3, "bool", "SKY SEG", "Enable", "zion.skyEnabled", 0, 0, 0, 0, 0, 0, "", ""},
    {3, "slider", "SKY SEG", "Strength", "zion.skyStrength", 0.6, 0, 1.0, 0.01, 0, 0, "", ""},
    {3, "bool", "SKY SEG", "Mask overlay", "zion.skyOverlay", 0, 0, 0, 0, 0, 0, "", ""},
    {3, "bool", "PERSON SKIN", "Enable", "zion.personEnabled", 0, 0, 0, 0, 0, 0, "", ""},
    {3, "slider", "PERSON SKIN", "Strength", "zion.personStrength", 1.0, 0, 1.0, 0.01, 0, 0, "", ""},
    {3, "bool", "PERSON SKIN", "Mask overlay", "zion.personOverlay", 0, 0, 0, 0, 0, 0, "", ""},
    {3, "slider", "PERSON SKIN", "Tone preserve", "zion.skinPreserve", 0, 0, 1.0, 0.01, 0, 0, "", ""},
    {4, "bool", "VIDEO PROCESSING", "Use Direct3D 11", "out.useD3D11", 0, 0, 0, 0, 1, 0, "", ""},
    {4, "combo", "VIDEO PROCESSING", "Texture format", "out.texFormat", 0, 0, 0, 0, 1, 0, "Auto\0378-bit\03710-bit\03716-bit float", "0|8|10|16"},
    {4, "bool", "VIDEO PROCESSING", "VP NV12", "out.vpNV12", 0, 0, 0, 0, 1, 0, "", ""},
    {4, "bool", "VIDEO PROCESSING", "VP P01x", "out.vpP01x", 0, 0, 0, 0, 1, 0, "", ""},
    {4, "bool", "VIDEO PROCESSING", "VP YUY2", "out.vpYUY2", 0, 0, 0, 0, 1, 0, "", ""},
    {4, "bool", "VIDEO PROCESSING", "VP Other", "out.vpOther", 0, 0, 0, 0, 1, 0, "", ""},
    {4, "combo", "VIDEO PROCESSING", "Deinterlacing", "out.deinterlace", 0, 0, 0, 0, 1, 0, "Disable\037Enable\037Hack future frames", "0|1|2"},
    {4, "bool", "VIDEO PROCESSING", "Double frame rate", "out.deintDouble", 0, 0, 0, 0, 1, 0, "", ""},
    {4, "bool", "VIDEO PROCESSING", "Blend deint 4:2:0", "out.deintBlend", 0, 0, 0, 0, 1, 0, "", ""},
    {4, "bool", "VIDEO PROCESSING", "Shader VP resize", "out.shaderVP", 0, 0, 0, 0, 1, 0, "", ""},
    {4, "bool", "VIDEO PROCESSING", "Super Resolution", "out.superRes", 0, 0, 0, 0, 0, 0, "", ""},
    {4, "bool", "VIDEO PROCESSING", "RTX Video HDR", "out.rtxVideoHdr", 0, 0, 0, 0, 1, 0, "", ""},
    {4, "combo", "VIDEO PROCESSING", "Chroma upsampling", "out.chromaScaling", 3, 0, 0, 0, 0, 0, "CatmullRom\037KrigBilateral", "2|3"},
    {4, "combo", "VIDEO PROCESSING", "Upscaling", "out.upscaling", 5, 0, 0, 0, 0, 0, "Lanczos3\037Jinc2", "4|5"},
    {4, "combo", "VIDEO PROCESSING", "Downscaling", "out.downscaling", 5, 0, 0, 0, 0, 0, "Lanczos\037BicubicSharp", "5|4"},
    {4, "bool", "VIDEO PROCESSING", "Interpolate at 50%", "out.interpolate50", 0, 0, 0, 0, 1, 0, "", ""},
    {4, "bool", "VIDEO PROCESSING", "Use dithering", "out.useDither", 0, 0, 0, 0, 1, 0, "", ""},
    {4, "combo", "GEOMETRY", "Fit mode", "geo.mode", 0, 0, 0, 0, 0, 0, "Source\037Fixed aspect\037Fill screen", "0|1|2"},
    {4, "slider", "GEOMETRY", "Fixed aspect", "geo.aspect", 1.78, 1.0, 3.0, 0.01, 0, 0, "", ""},
    {4, "slider", "GEOMETRY", "Zoom", "geo.zoom", 100, 50, 200, 1, 0, 0, "", ""},
    {4, "slider", "GEOMETRY", "Pan X", "geo.panX", 0, -100, 100, 1, 0, 0, "", ""},
    {4, "slider", "GEOMETRY", "Pan Y", "geo.panY", 0, -100, 100, 1, 0, 0, "", ""},
    {4, "bool", "NON-LINEAR STRETCH", "Enable NLS", "geo.nls", 0, 0, 0, 0, 0, 0, "", ""},
    {4, "slider", "NON-LINEAR STRETCH", "Bars removed", "geo.nlsBars", 100, 0, 100, 1, 0, 0, "", ""},
    {4, "combo", "NON-LINEAR STRETCH", "Axis", "geo.nlsAxis", 1, 0, 0, 0, 0, 0, "Horizontal\037Vertical\037Split", "1|2|3"},
    {4, "slider", "NON-LINEAR STRETCH", "Strength", "geo.nlsStrength", 100, 0, 100, 1, 0, 0, "", ""},
    {4, "slider", "NON-LINEAR STRETCH", "Centre protection", "geo.nlsCenter", 45, 0, 90, 1, 0, 0, "", ""},
    {4, "slider", "NON-LINEAR STRETCH", "Curve", "geo.nlsCurve", 1.2, 1.0, 2.9, 0.05, 0, 0, "", ""},
    {4, "slider", "NON-LINEAR STRETCH", "Split", "geo.nlsSplit", 50, 0, 100, 1, 0, 0, "", ""},
    {4, "slider", "NON-LINEAR STRETCH", "Max distortion", "geo.nlsMax", 140, 100, 200, 1, 0, 0, "", ""},
    {4, "slider", "NON-LINEAR STRETCH", "Post NLS X-Crop", "geo.nlsCropX", 0, 0, 45, 1, 0, 0, "", ""},
    {4, "slider", "NON-LINEAR STRETCH", "Post NLS Y-Crop", "geo.nlsCropY", 0, 0, 45, 1, 0, 0, "", ""},
    {4, "combo", "NON-LINEAR STRETCH", "Fill mode", "geo.nlsFillMode", 0, 0, 0, 0, 0, 0, "Auto\037Stretch\037Crop\037Off", "0|1|2|3"},
    {4, "bool", "NON-LINEAR STRETCH", "Lock band", "geo.nlsLock", 0, 0, 0, 0, 0, 0, "", ""},
    {4, "combo", "OUTPUT", "Swap effect", "out.swapEffect", 0, 0, 0, 0, 1, 0, "Discard\037Flip", "0|1"},
    {4, "bool", "OUTPUT", "Exclusive fullscreen", "out.exclusiveFS", 0, 0, 0, 0, 1, 0, "", ""},
    {4, "bool", "OUTPUT", "Wait for VBlank", "out.vBlank", 0, 0, 0, 0, 1, 0, "", ""},
    {4, "bool", "OUTPUT", "Adjust present time", "out.adjustPresent", 0, 0, 0, 0, 1, 0, "", ""},
    {4, "bool", "OUTPUT", "Reinit on display change", "out.reinitDisplay", 0, 0, 0, 0, 1, 0, "", ""},
    // The INFO statistics card was REMOVED as a feature (shell + libzion):
    // no row, no action, no overlay.
    {4, "action", "OUTPUT", "Save frame as PNG", "__capFrame", 0, 0, 0, 0, 0, 0, "", ""},
    {4, "file", "DISPLAY CALIBRATION", "Calibration LUT", "out.cubeLut", 0, 0, 0, 0, 0, 0, "", ""},
    {4, "combo", "DISPLAY CALIBRATION", "LUT mode", "out.cubeLutMode", 0, 0, 0, 0, 0, 0, "Off\037Gamma only\037Greyscale\037Full 3D", "0|1|2|3"},
    // Present fractional source rates at the integer rate (23.976 -> 24.000,
    // 29.97 -> 30, 59.94 -> 60). Some AVRs drop HD audio at fractional
    // refresh rates on this platform; the presenter synthesises the timing.
    // Remove this row when the driver/sink stops needing the workaround.
    {4, "bool", "ADVANCED", "⚠ Use integer refresh rates", "out.integerRefresh", 1, 0, 0, 0, 0, 0, "", ""},
    {5, "bool", "App", "Tray icon", "sys.trayIcon", 0, 0, 0, 0, 1, 0, "", ""},
    {5, "bool", "App", "Check for updates automatically", "sys.updateCheck", 0, 0, 0, 0, 0, 0, "", ""},
    {5, "action", "App", "Check for updates now", "sys.updateNow", 0, 0, 0, 0, 0, 0, "", ""},
    {5, "action", "App", "Report a problem", "__report", 0, 0, 0, 0, 0, 0, "", ""},
    {5, "bool", "App", "Show context banner for settings", "ui.helpBanner", 0, 0, 0, 0, 0, 0, "", ""},
        {5, "bool", "App", "Show IMDb ratings", "ui.showImdbRating", 0, 0, 0, 0, 0, 0, "", ""},
    {5, "action", "App", "⟲  Reset renderer settings", "sys.resetRenderer", 0, 0, 0, 0, 0, 0, "", ""},
    {5, "action", "App", "▶  First-time setup… (restarts app)", "src.setup", 0, 0, 0, 0, 0, 0, "", ""},
};
// DERIVED, not a literal: the generated literal said 162 while the array had
// grown to 170, so the last 8 rows (App: updates, banner, auto-next, reset,
// setup) were silently ignored by every loop over this table. Deriving the
// count makes that impossible.
static const int kRows210Count =
    (int)(sizeof kRows210 / sizeof kRows210[0]);

