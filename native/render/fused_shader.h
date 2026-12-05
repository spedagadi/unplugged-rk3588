#pragma once

// Fused fragment shader (FS_PLANAR), shared by the harness and the player
// probe/shell. Verbatim from the validated chain.

// ---------------------------------------------------------------------------
// THE COLOUR CORE — one text, two consumers.
//
// FS_PLANAR runs this per pixel (the exact path) and FS_GRADE_LUT evaluates it
// once per LUT cell (the baked path). They MUST be the same functions: the LUT
// is only allowed to differ from the exact chain by trilinear interpolation,
// and the shader's own probe (uGradeLutProbe) renders |exact - LUT|. A copied
// second implementation would drift exactly like the Windows predictor copies
// did, with nothing on screen to say so.
//
// Both programs declare the uniforms this text reads before including it.
// pq_enc/pq_eotf are here, not at the call sites, for the same reason.
// ---------------------------------------------------------------------------

// WINDOWS TASTE STAGE (ps_ml_taste.hlsl). Shadow detail and punch are LUMA-ONLY
// operators on the display-referred gamma-2.2 code, carried back onto the
// colour by preserving the linear RGB ratios. Reshaping R, G and B
// independently is a colour operation: it moves saturation and hue with the
// dial, which is what made faces go waxy past +/-3 on Windows.
//
// The dials are normalised -1..1 (the rail's -5..+5 / 5).
//   shadow: q = 2^(lift*0.6); y' = k*(1-(1-y/k)^q) below k = 48/255. Both
//           ends of the window fixed, continuous at the knee, monotone.
//   punch:  s = 2^-punch; y' = 0.5 + sgn*0.5*(2|y-0.5|)^s. Black, mid grey
//           and white stay exactly put; s<1 steepens, s>1 flattens.
// Neutral dials are an EXACT no-op (scale = 1), not merely close.
#define ZION_TASTE_GLSL \
    "vec3 zionTaste(vec3 code){\n" \
    "  const vec3 W = vec3(0.2126, 0.7152, 0.0722);\n" \
    "  const float kKnee = 48.0 / 255.0;\n" \
    "  vec3 lin = pow(max(code, 0.0), vec3(2.2));\n" \
    "  vec3 linq = max(lin, vec3(1e-6));\n" \
    "  float yIn = dot(linq, W);\n" \
    "  float y = pow(yIn, 1.0 / 2.2);\n" \
    "  if (uTasteShadow != 0.0 && y < kKnee) {\n" \
    "    float q = exp2(uTasteShadow * 0.6);\n" \
    "    y = kKnee * (1.0 - pow(clamp(1.0 - y / kKnee, 0.0, 1.0), q));\n" \
    "  }\n" \
    "  if (uTastePunch != 0.0) {\n" \
    "    float s = exp2(-uTastePunch);\n" \
    "    float d = abs(y - 0.5);\n" \
    "    float sgn = (y > 0.5) ? 1.0 : ((y < 0.5) ? -1.0 : 0.0);\n" \
    "    y = clamp(0.5 + sgn * 0.5 * pow(max(2.0 * d, 0.0), s), 0.0, 1.0);\n" \
    "  }\n" \
    "  float yOut = max(pow(y, 2.2), 1e-6);\n" \
    "  float scale = yOut / yIn;\n" \
    "  float hi = max(linq.r, max(linq.g, linq.b));\n" \
    "  if (scale > 1.0) scale = min(scale, 1.0 / max(hi, 1e-6));\n" \
    "  return code * pow(scale, 1.0 / 2.2);\n" \
    "}\n"

// THE POINTWISE CHAIN, Windows SDR order, on display-referred LINEAR 709 o
// (post Hable / headroom):
//   grade (ICtCp I curve + gain) -> chroma tuner (Ct/Cp) -> hi-desat
//   -> gamut constrain -> encode -> taste
// Every stage is pointwise in the input colour, which is why the whole chain
// can be baked into the grade LUT (and is what makes the LUT exact up to
// trilinear interpolation). The exact path here is also the LUT's quality
// reference: the probe renders |exact - LUT|.
//
// Brightening a saturated colour by a scalar in zionTaste can push a channel
// past 1 and CLIP, which is again a colour change: the scale is capped so
// highlights roll toward white instead of clipping per channel.
// pow(lin*scale, 1/2.2) == code * pow(scale, 1/2.2): the scalar form is one pow
// instead of three and is the same operation in code space.
//
// GamutConstrain: cap >= 1.0 means "no mapping" and returns the colour
// untouched (Windows' MLGamutCap > 0.999 early-out); treating it as a
// constrain pulled out-of-triangle colours toward neutral at the default cap,
// which Windows does not do.
#define ZION_CHAIN_GLSL \
    "vec3 zionChain(vec3 o){\n" \
    "  o = clamp(o, 0.0, 1.0);\n" \
    "  const float Ip = 0.5893;\n" \
    "  const float kSdrPeak = 203.0;\n" \
    "  bool anyChroma = (uChromaOn > 0.5) || (uMLHiDesat > 0.001);\n" \
    "  if (uMLOn > 0.5 || anyChroma) {\n" \
    "    vec3 sdr = o * kSdrPeak;\n" \
    "    vec3 ic = lin_to_ictcp(sdr);\n" \
    "    float gain = 1.0;\n" \
    "    if (uMLOn > 0.5) {\n" \
    "      float In = applyGradeCurve(ic.x / Ip, uMLg);\n" \
    "      float nOld = pq_eotf(ic.x) * 10000.0;\n" \
    "      float nNew = pq_eotf(In * Ip) * 10000.0;\n" \
    "      gain = nNew / max(nOld, 1e-6);\n" \
    "    }\n" \
    "    vec3 linG = sdr * gain;\n" \
    "    if (anyChroma) {\n" \
    "      vec3 ic2 = (uMLOn > 0.5) ? lin_to_ictcp(linG) : ic;\n" \
    "      float Inorm = ic2.x / Ip;\n" \
    "      vec3 codeG = pow(max(linG, 1e-6) / kSdrPeak, vec3(1.0 / 2.2));\n" \
    "      float yg = dot(codeG, vec3(0.2126, 0.7152, 0.0722));\n" \
    "      float cr = (codeG.r - yg) / 1.5748;\n" \
    "      float cb = (codeG.b - yg) / 1.8556;\n" \
    "      vec2 suv = clamp(\n" \
    "          vec2((cr - uSkinUV.x) / max(uSkinUV.y - uSkinUV.x, 1e-6),\n" \
    "               (cb - uSkinUV.z) / max(uSkinUV.w - uSkinUV.z, 1e-6)),\n" \
    "          0.0, 1.0);\n" \
    "      float eff = texture(uSkinLut, suv).r * clamp(uChromaSkin, 0.0, 1.0);\n" \
    "      if (uChromaOn > 0.5) {\n" \
    "        float boost;\n" \
    "        if (Inorm <= uChromaKnee) {\n" \
    "          boost = mix(1.0, uChromaNeutral,\n" \
    "                      Inorm / max(uChromaKnee, 0.01));\n" \
    "        } else {\n" \
    "          float tb = clamp((Inorm - uChromaKnee) /\n" \
    "                           max(1.0 - uChromaKnee, 0.01), 0.0, 1.0);\n" \
    "          boost = mix(uChromaNeutral, uChromaFire, pow(tb, 1.5));\n" \
    "        }\n" \
    "        float sc = clamp(mix(boost, 1.0, clamp(eff, 0.0, 1.0)),\n" \
    "                         1.0, 1.5);\n" \
    "        ic2.y *= sc;\n" \
    "        ic2.z *= sc;\n" \
    "      }\n" \
    "      if (uMLHiDesat > 0.001) {\n" \
    "        float w = smooths(0.45, 0.70, Inorm);\n" \
    "        float desat = 1.0 - clamp(uMLHiDesat, 0.0, 1.0) * w *\n" \
    "                             (1.0 - clamp(eff, 0.0, 1.0));\n" \
    "        ic2.y *= desat;\n" \
    "        ic2.z *= desat;\n" \
    "      }\n" \
    "      o = ictcp_to_lin(ic2) / kSdrPeak;\n" \
    "    } else {\n" \
    "      o = linG / kSdrPeak;\n" \
    "    }\n" \
    "  }\n" \
    "  o = clamp(o, 0.0, 1.0);\n" \
    "  if (uGamutOn > 0.5 && uGamutMap709 > 0.5 && uGamutCap <= 0.999) {\n" \
    "    float Y = clamp(dot(o, vec3(0.2126, 0.7152, 0.0722)), 0.0, 1.0);\n" \
    "    float capEff = mix(0.95, max(uGamutCap, 1e-3),\n" \
    "                       clamp(Y / 0.40, 0.0, 1.0));\n" \
    "    float S = min(gamutEdge(o.r, Y),\n" \
    "                  min(gamutEdge(o.g, Y), gamutEdge(o.b, Y)));\n" \
    "    float authority = clamp((1.0 - S) / 0.10, 0.0, 1.0);\n" \
    "    float k = min(1.0, mix(1.0, capEff, authority) * S);\n" \
    "    o = clamp(vec3(Y) + k * (o - vec3(Y)), 0.0, 1.0);\n" \
    "  }\n" \
    "  vec3 code = pow(clamp(o, 0.0, 1.0), vec3(1.0 / 2.2));\n" \
    "  if (uTasteOn > 0.5) code = clamp(zionTaste(code), 0.0, 1.0);\n" \
    "  return code;\n" \
    "}\n"

// DISPLAY TARGET (Windows hdr.transfer / hdr.blackNits, ps_final_pass.hlsl).
// dispEncode1 is Windows EncodeTarget; its BT.1886 branch subtracts the
// measured panel black (black 0 reduces to plain 2.4). dispEncode decodes the
// tone map's native 2.2 code; dispEncodeSdr decodes an SDR source through
// BT.1886, never through the BT.709 OETF inverse (the difference reads as
// darkening). Both are identity at 5 (follow source) and, for the tone path,
// at 0 (2.2 is the tone map's native code).
#define ZION_DISPLAY_GLSL \
    "float dispEncode1(float lin){\n" \
    "  lin = clamp(lin, 0.0, 1.0);\n" \
    "  if (uDispTransfer < 1.5) return pow(lin, 1.0 / 2.4);\n" \
    "  if (uDispTransfer < 2.5) {\n" \
    "    if (lin <= uDispBlack) return 0.0;\n" \
    "    return pow(clamp((lin - uDispBlack) / max(1.0 - uDispBlack, 1e-4),\n" \
    "                     0.0, 1.0), 1.0 / 2.4);\n" \
    "  }\n" \
    "  if (uDispTransfer < 3.5) {\n" \
    "    float c = clamp(lin, 0.0, 1.0);\n" \
    "    return (c <= 0.0031308) ? 12.92 * c\n" \
    "                            : 1.055 * pow(c, 1.0 / 2.4) - 0.055;\n" \
    "  }\n" \
    "  return pow(clamp(lin, 0.0, 1.0), 1.0 / 2.0);\n" \
    "}\n" \
    "vec3 dispEncode(vec3 code){\n" \
    "  if (uDispTransfer > 4.5 || uDispTransfer < 0.5) return code;\n" \
    "  vec3 lin = pow(clamp(code, 0.0, 1.0), vec3(2.2));\n" \
    "  return vec3(dispEncode1(lin.r), dispEncode1(lin.g),\n" \
    "              dispEncode1(lin.b));\n" \
    "}\n" \
    "vec3 dispEncodeSdr(vec3 code){\n" \
    "  if (uDispTransfer > 4.5) return code;\n" \
    "  vec3 lin = pow(clamp(code, 0.0, 1.0), vec3(2.4));\n" \
    "  if (uDispTransfer < 0.5) return pow(lin, vec3(1.0 / 2.2));\n" \
    "  return vec3(dispEncode1(lin.r), dispEncode1(lin.g),\n" \
    "              dispEncode1(lin.b));\n" \
    "}\n"

#define ZION_SHADER_CORE \
    "float pq_enc(float nits){\n" \
    "#ifdef ANALYTIC_PQ\n" \
    "  const float m1 = 0.1593017578125, m2 = 78.84375;\n" \
    "  const float c1 = 0.8359375, c2 = 18.8515625, c3 = 18.6875;\n" \
    "  float y = clamp(nits / 10000.0, 0.0, 1.0);\n" \
    "  float p = pow(y, m1);\n" \
    "  return pow((c1 + c2 * p) / (1.0 + c3 * p), m2);\n" \
    "#else\n" \
    "  float x = sqrt(clamp(nits/10000.0, 0.0, 1.0)) * 4095.0;\n" \
    "  int i0 = int(floor(x)); int i1 = min(i0 + 1, 4095);\n" \
    "  float f = x - float(i0);\n" \
    "  return mix(texelFetch(uPQEncT, ivec2(i0, 0), 0).r,\n" \
    "             texelFetch(uPQEncT, ivec2(i1, 0), 0).r, f);\n" \
    "#endif\n" \
    "}\n" \
    "float pq_eotf(float n){\n" \
    "#ifdef ANALYTIC_PQ\n" \
    "  const float m1 = 0.1593017578125, m2 = 78.84375;\n" \
    "  const float c1 = 0.8359375, c2 = 18.8515625, c3 = 18.6875;\n" \
    "  float p = pow(clamp(n, 0.0, 1.0), 1.0 / m2);\n" \
    "  float num = max(p - c1, 0.0);\n" \
    "  float den = max(c2 - c3 * p, 1e-6);\n" \
    "  return pow(num / den, 1.0 / m1);\n" \
    "#else\n" \
    "  float x = clamp(n, 0.0, 1.0) * 1023.0;\n" \
    "  int i0 = int(floor(x)); int i1 = min(i0 + 1, 1023);\n" \
    "  float f = x - float(i0);\n" \
    "  return mix(texelFetch(uPQLut, ivec2(i0, 0), 0).r,\n" \
    "             texelFetch(uPQLut, ivec2(i1, 0), 0).r, f);\n" \
    "#endif\n" \
    "}\n" \
    "float smooths(float e0,float e1,float x){\n" \
    "  float t = clamp((x-e0)/max(e1-e0,1e-6),0.0,1.0); return t*t*(3.0-2.0*t);\n" \
    "}\n" \
    "const mat3 RGB2LMS = mat3(1688.0/4096.0, 683.0/4096.0, 99.0/4096.0,\n" \
    "                          2146.0/4096.0, 2951.0/4096.0, 309.0/4096.0,\n" \
    "                          262.0/4096.0, 462.0/4096.0, 3688.0/4096.0);\n" \
    "const mat3 LMS2RGB = mat3(3.43661, -0.79133, -0.02595,\n" \
    "                          -2.50645, 1.98360, -0.09891,\n" \
    "                          0.06984, -0.19227, 1.12486);\n" \
    "const mat3 PQLMS2ICTCP = mat3(2048.0/4096.0, 6610.0/4096.0, 17933.0/4096.0,\n" \
    "                              2048.0/4096.0, -13613.0/4096.0, -17390.0/4096.0,\n" \
    "                              0.0, 7003.0/4096.0, -543.0/4096.0);\n" \
    "const mat3 ICTCP2PQLMS = mat3(1.0, 1.0, 1.0,\n" \
    "                              0.008609037, -0.008609037, 0.560031336,\n" \
    "                              0.111029625, -0.111029625, -0.320627175);\n" \
    "vec3 lin_to_ictcp(vec3 lin){\n" \
    "  vec3 lms = RGB2LMS * lin;\n" \
    "  return PQLMS2ICTCP * vec3(pq_enc(lms.r), pq_enc(lms.g), pq_enc(lms.b));\n" \
    "}\n" \
    "vec3 ictcp_to_lin(vec3 v){\n" \
    "  vec3 q = ICTCP2PQLMS * v;\n" \
    "  vec3 lms = vec3(pq_eotf(q.r)*10000.0, pq_eotf(q.g)*10000.0, pq_eotf(q.b)*10000.0);\n" \
    "  return max(LMS2RGB * max(lms, 0.0), 0.0);\n" \
    "}\n" \
    "float applyGradeCurve(float x, float g){\n" \
    "  if (uMLS < 0.999 && x > 0.0 && x < uMLKnee) {\n" \
    "    float xs = uMLKnee * pow(x / uMLKnee, uMLS);\n" \
    "    float w = (uMLBlackFloor > 0.0) ? smoothstep(0.0, uMLBlackFloor, x) : 1.0;\n" \
    "    x = mix(x, xs, w);\n" \
    "  }\n" \
    "  if (uMLToe > 0.005 && x < uMLKnee && x > 0.0) {\n" \
    "    float t = 1.0 - x / max(uMLKnee, 0.01);\n" \
    "    x = clamp(x + uMLToe * x * t * t, 0.0, 1.0);\n" \
    "  }\n" \
    "  if (g != 1.0 && x > 0.001 && x < 0.999) {\n" \
    "    float fade = smooths(0.08, 0.45, x);\n" \
    "    float hi_g = smooths(uMLGuard, 0.98, x);\n" \
    "    x = mix(x, pow(x, 1.0/g), fade * (1.0 - hi_g));\n" \
    "  }\n" \
    "  if (abs(uMLR) > 0.005 && x > uMLHiKnee && x < 0.995) {\n" \
    "    float span = max(1.0 - uMLHiKnee, 0.01);\n" \
    "    float t = (x - uMLHiKnee) / span;\n" \
    "    x = clamp(x + uMLR * t * t * (1.0 - x), 0.0, 1.0);\n" \
    "  }\n" \
    "  return x;\n" \
    "}\n" \
    "float gamutEdge(float c, float Y){\n" \
    "  if (c < Y) { float d = Y - c; return d > 1e-6 ? Y / d : 1e6; }\n" \
    "  float d = c - Y;\n" \
    "  if (d < 1e-6) return 1e6;\n" \
    "  return (1.0 - Y) / d;\n" \
    "}\n" \
    ZION_TASTE_GLSL \
    ZION_CHAIN_GLSL

// Shared by the exact frame shader and the capture LUT builder.
#define ZION_TONE_GLSL \
    "float hable(float x){\n" \
    "  const float A=0.15,B=0.50,C=0.10,D=0.20,E=0.02,F=0.30;\n" \
    "  return ((x*(A*x+C*B)+D*E)/(x*(A*x+B)+D*F))-E/F;\n" \
    "}\n" \
    "vec3 zionOutput(vec3 m){\n" \
    "  const mat3 M2020_709 = mat3(1.660491,-0.124550,-0.018151,\n" \
    "                             -0.587641,1.132900,-0.100579,\n" \
    "                             -0.072850,-0.008349,1.118730);\n" \
    "  const mat3 M2020_P3 = mat3(1.343578,-0.065297,0.002822,\n" \
    "                            -0.282180,1.075788,-0.019598,\n" \
    "                            -0.061399,-0.010490,1.016777);\n" \
    "  vec3 o = m;\n" \
    "  if (uOutGamut < 0.5) o = M2020_709 * m;\n" \
    "  else if (uOutGamut > 1.5) o = M2020_P3 * m;\n" \
    "  float mx = max(max(o.r,o.g),o.b);\n" \
    "  if (uHeadroomOn > 0.5 && mx > 1.0) o /= mx;\n" \
    "  return o;\n" \
    "}\n" \
    "vec3 zionTone(vec3 nits){\n" \
    "  vec3 m = nits / uSdrNits;\n" \
    "  if (uCurveOn > 0.5) {\n" \
    "    vec3 e = m * uExposure;\n" \
    "    m = vec3(hable(e.r), hable(e.g), hable(e.b)) * uHableInv;\n" \
    "    if (uDispBlack > 0.0005)\n" \
    "      m = clamp((m-uDispBlack)/max(1.0-uDispBlack,1e-4),0.0,1.0);\n" \
    "  }\n" \
    "  return zionOutput(m);\n" \
    "}\n"

static const char *FS_PLANAR =
    "#version 300 es\n"
    "precision highp float;\n"
    "#ifdef P010_UINT\n"
    "uniform highp usampler2D uY; uniform highp usampler2D uUV;\n"
    "#else\n"
    "uniform sampler2D uY; uniform sampler2D uUV;\n"
    "#endif\n"
    "uniform int uChroma420, uChroma444;\n"
    "uniform int uFlipY;\n"
    // FUSED NLS: when uNlsMap is 1 this pass is the ONLY video pass — it draws
    // into the panel and maps each output pixel to its source sample here, so
    // there is no 4K intermediate and no separate warp. Geometry copied verbatim
    // from nls_pass so the picture is identical: the two-pass chain shaded
    // 8.3 MP into the intermediate plus 4.95 MP in the warp where this shades
    // the panel once, which measured as half the GPU load.
    "uniform int uNlsMap;\n"
    // Precomputed 1/hable(ceilRel) — see the Hable block in main().
    "uniform float uHableInv;\n"
    "uniform highp sampler2D uToneLut; uniform float uToneLutOn;\n"
    "uniform vec4 uNlsActive, uNlsOut;\n"
    "uniform vec2 uNlsRatio, uNlsCrop;\n"
    "uniform float uNlsStrength, uNlsCenter, uNlsCurve;\n"
    // POST-FIELD: deband local luma correction (R) and the micro-contrast lift
    // (G), both computed at HALF resolution by post_field and applied here at
    // full res. The threshold decision, the multiply and the grain are per
    // pixel; the two smooth fields are the only things that were ever low
    // frequency. This replaces a full-res deband+MC pass (measured 6.6-7.7 ms
    // at 4K plus a 33 MB read and write).
    "uniform sampler2D uField;\n"
    "uniform float uFieldOn, uFieldThr, uFieldGrain, uFieldClock;\n"
    "uniform sampler2D uRgb; uniform float uSrcRgb, uSdrIn, uInputBt709;\n"
    "uniform sampler2D uPQLut; uniform sampler2D uPQEncT;\n"
    "uniform vec2 src;\n"
    "uniform float uSdrNits; uniform float uExposure; uniform float uPeak;\n"
    "uniform float uSharpen;\n"
    // Zion grade (ps_ml_gamma.hlsl): ICtCp curve on I, gain on the whole colour.
    "uniform float uMLOn, uMLg, uMLS, uMLR, uMLToe, uMLKnee, uMLGuard;\n"
    "uniform float uMLHiKnee, uMLPeakPq, uCeilNits, uGamutCap, uRefWhite, uMLHiDesat, uMLBlackFloor;\n"
    // CHROMA TUNER (Windows ps_ml_chroma.hlsl): Ct/Cp boost keyed on I, with
    // the trained P(skin) LUT suppressing it over skin. The person mask is
    // Windows-only (stage 4); without it the LUT weight is used plain, which is
    // bit-identical to Windows's MLSkinPersonStrength = 0.
    "uniform float uChromaOn, uChromaNeutral, uChromaFire, uChromaKnee, uChromaSkin;\n"
    "uniform sampler2D uSkinLut; uniform vec4 uSkinUV;   // cr0,cr1,cb0,cb1\n"
    // TASTE (Windows ps_ml_taste.hlsl): the user's SHAPE dials, normalised
    // -1..1. uTasteOn = either dial non-zero on a tone-mapped SDR path.
    "uniform float uTasteOn, uTasteShadow, uTastePunch;\n"
    // GRADE LUT: the whole pointwise chain (grade -> chroma -> gamut -> taste)
    // baked into an N^3 atlas. Off = the exact per-pixel chain below.
    "uniform float uGradeLutOn, uGradeLutProbe, uGradeLutLinear;\n"
    "uniform sampler2D uGradeLut; uniform float uGradeLutN, uGradeLutG;\n"
    // OUTPUT GAMUT (Windows hdr.outputGamut): 0 = convert to BT.709, 1 = keep
    // BT.2020, 2 = DCI-P3 (D65). Follow-source is resolved to 1 by the caller:
    // every HDR/DV source on this path is BT.2020. The capacity constraint runs
    // ONLY for 709 (Windows MLGamutMap709); P3 clips at the P3 triangle with no
    // capacity pull, because the pull is fitted to the 709 triangle.
    "uniform float uOutGamut, uGamutMap709;\n"
    // DISPLAY TARGET: the final re-encode and the tone map's black floor.
    "uniform float uDispTransfer, uDispBlack;\n"
    // Stage switches for the colour bisection: start at passthrough
    // (decode -> 2020->709 -> encode) and enable one stage at a time.
    "uniform float uCurveOn, uGamutOn, uHeadroomOn;\n"
    "uniform float uPassthrough;\n"
    // Dolby Vision (RPU reshape + FEL residual). Mirrors libplacebo 7.387
    // pl_shader_dovi_reshape / sh_dovi_compose_nlq; see vo_zion notes.
    "uniform float uDvOn, uDvNlq, uDvCodeScale;\n"
    "uniform vec3 uDvYccOff;\n"
    "uniform mat3 uDvYcc; uniform mat3 uDvLms;\n"
    "uniform vec3 uDvPivLo, uDvPivHi;\n"
    "uniform int uDvN0, uDvN1, uDvN2;\n"
    "uniform float uDvPiv0[9]; uniform float uDvPiv1[9]; uniform float uDvPiv2[9];\n"
    "uniform vec3 uDvC0[8]; uniform vec3 uDvC1[8]; uniform vec3 uDvC2[8];\n"
    "uniform vec3 uDvNlqOff, uDvNlqSlope, uDvNlqThr, uDvNlqMax;\n"
    "uniform highp usampler2D uElY; uniform highp usampler2D uElUV;\n"
    // Zero-copy EL: the same planes unpacked to float, read as codes via *1023.
    "uniform int uElFloat;\n"
    "uniform sampler2D uElYf; uniform sampler2D uElUVf;\n"
    "uniform vec2 uElScale;\n"
    // Instrument: output the FEL residual the shader computed (0.5 + res*4)
    // instead of the picture, so the two ingest paths can be compared on the
    // quantity that actually differs. 0 = off.
    "uniform float uResProbe;\n"
    // MMR coefficient table (mapping_idc 1). One row per (component, segment).
    "uniform int uDvMmrOn;\n"
    "uniform sampler2D uDvMmr;\n"
    // MMR 3-D LUT (prototype): the full reshape sigc -> sig, built per frame
    // into an atlas of N x N cells in G x G tiles. Off = exact per-pixel path.
    "uniform float uDvLutOn;\n"
    "uniform sampler2D uDvLut;\n"
    "uniform float uDvLutN, uDvLutG;\n"
    "uniform vec3 uDvLutLo, uDvLutHi;\n"
    // Quality probe: output |exact - LUT| * uDvLutProbe instead of the picture,
    // so the snapshot quantifies the interpolation error in the mapping domain.
    "uniform float uDvLutProbe;\n"
    // Output-quantiser dither (approved spec): TPDF 1 LSB peak-to-peak at the
    // 10-bit quantiser, spatial hash + per-frame seed, shared across RGB.
    "uniform float uDitherOn, uDitherClock;\n"
    ZION_SHADER_CORE
    ZION_DISPLAY_GLSL
    ZION_TONE_GLSL
    "float captureTone(float code){\n"
    "  float x=(clamp(code,0.0,1.0)*8191.0+0.5)/8192.0;\n"
    "  return texture(uToneLut,vec2(x,0.5)).r;\n"
    "}\n"
    // BT.2020-referred HPE LMS -> RGB, hard-coded in libplacebo's DV path
    // (the RPU only carries RGB -> LMS). Columns are its rows, transposed.
    "const mat3 DOVI_LMS2RGB = mat3( 3.06441879, -0.65612108,  0.01736321,\n"
    "                               -2.16597676,  1.78554118, -0.04725154,\n"
    "                                0.10155818, -0.12943749,  1.03004253);\n"
    // MMR ("multiple model residual") mapping, verbatim from libplacebo's
    // reshape_mmr: a 3rd-order polynomial over all three components at once.
    // Coefficients come from a texture because the table does not fit in
    // uniforms and a runtime index into a uniform array costs ~100 ms/frame.
    "float dv_mmr(int row, vec3 sig){\n"
    "  vec4 t0 = texelFetch(uDvMmr, ivec2(0, row), 0);\n"
    "  float s = t0.x;\n"
    "  vec4 sigX; sigX.xyz = sig.xxy * sig.yzz; sigX.w = sigX.x * sig.z;\n"
    "  s += dot(texelFetch(uDvMmr, ivec2(1, row), 0).xyz, sig);\n"
    "  s += dot(texelFetch(uDvMmr, ivec2(2, row), 0), sigX);\n"
    "  if (t0.y >= 2.0) {\n"
    "    vec3 sig2 = sig * sig; vec4 sigX2 = sigX * sigX;\n"
    "    s += dot(texelFetch(uDvMmr, ivec2(3, row), 0).xyz, sig2);\n"
    "    s += dot(texelFetch(uDvMmr, ivec2(4, row), 0), sigX2);\n"
    "    if (t0.y >= 3.0) {\n"
    "      s += dot(texelFetch(uDvMmr, ivec2(5, row), 0).xyz, sig2 * sig);\n"
    "      s += dot(texelFetch(uDvMmr, ivec2(6, row), 0), sigX2 * sigX);\n"
    "    }\n"
    "  }\n"
    "  return s;\n"
    "}\n"
    // One component's reshape. c selects the coefficient row; sig is the
    // ORIGINAL clamped (Y,Cb,Cr) triple, which MMR reads for all components.
    "float dv_reshape(int c, float s, int n, float piv[9], vec3 co[8], vec3 sig){\n"
    "  int idx = 0;\n"
    "  if (n > 2) {\n"
    "    for (int k = 1; k < 8; k++) if (k < n - 1 && s >= piv[k]) idx = k;\n"
    "  }\n"
    "  if (uDvMmrOn != 0) {\n"
    "    if (texelFetch(uDvMmr, ivec2(0, c * 8 + idx), 0).y >= 0.5)\n"
    "      return clamp(dv_mmr(c * 8 + idx, sig), 0.0, 1.0);\n"
    "  }\n"
    "  vec3 pc = co[0];\n"
    "  if (n > 2) { for (int k = 1; k < 8; k++) if (k == idx) pc = co[k]; }\n"
    "  return clamp((pc.z * s + pc.y) * s + pc.x, 0.0, 1.0);\n"
    "}\n"
    // One atlas texel: z selects the tile, (x,y) the cell inside it.
    "vec4 dv_lut_tex(ivec3 c){\n"
    "  int N = int(uDvLutN); int G = int(uDvLutG);\n"
    "  int tx = c.z - (c.z / G) * G;\n"
    "  int ty = c.z / G;\n"
    "  return texelFetch(uDvLut, ivec2(tx * N + c.x, ty * N + c.y), 0);\n"
    "}\n"
    // Trilinear sample of sigc (already in the pivLo..pivHi domain).
    "vec3 dv_lut_sample(vec3 s){\n"
    "  vec3 t = clamp((s - uDvLutLo) /\n"
    "                 max(uDvLutHi - uDvLutLo, vec3(1e-6)), 0.0, 1.0);\n"
    "  float n = uDvLutN;\n"
    "  vec3 g = clamp(t * n - 0.5, 0.0, n - 1.0);\n"
    "  vec3 i0 = floor(g); vec3 f = g - i0;\n"
    "  ivec3 a = ivec3(i0);\n"
    "  ivec3 b = ivec3(min(i0 + 1.0, vec3(n - 1.0)));\n"
    "  vec4 s00 = mix(dv_lut_tex(ivec3(a.x,a.y,a.z)),\n"
    "                 dv_lut_tex(ivec3(b.x,a.y,a.z)), f.x);\n"
    "  vec4 s10 = mix(dv_lut_tex(ivec3(a.x,b.y,a.z)),\n"
    "                 dv_lut_tex(ivec3(b.x,b.y,a.z)), f.x);\n"
    "  vec4 s01 = mix(dv_lut_tex(ivec3(a.x,a.y,b.z)),\n"
    "                 dv_lut_tex(ivec3(b.x,a.y,b.z)), f.x);\n"
    "  vec4 s11 = mix(dv_lut_tex(ivec3(a.x,b.y,b.z)),\n"
    "                 dv_lut_tex(ivec3(b.x,b.y,b.z)), f.x);\n"
    "  return mix(mix(s00, s10, f.y), mix(s01, s11, f.y), f.z).rgb;\n"
    "}\n"
    // Grade LUT atlas: same layout as the DV one (N x N cells in G x G tiles).
    // The domain is display CODE (gamma-2.2), not linear: the chain runs through
    // ICtCp/PQ, which is steep near black, so a uniform LINEAR grid spends most
    // of its resolution where the function is already flat. Measured on the
    // Civil War dark slice: linear 64^3 = 1.9 codes of error, which is visible.
    // Code space matches the perceptual axis the output quantiser uses.
    "vec4 grade_lut_tex(ivec3 c){\n"
    "  int N = int(uGradeLutN); int G = int(uGradeLutG);\n"
    "  int tx = c.z - (c.z / G) * G;\n"
    "  int ty = c.z / G;\n"
    "  return texelFetch(uGradeLut, ivec2(tx * N + c.x, ty * N + c.y), 0);\n"
    "}\n"
    "vec3 grade_lut_sample(vec3 s){\n"
    "  float n = uGradeLutN;\n"
    "  vec3 g = clamp(clamp(s, 0.0, 1.0) * n - 0.5, 0.0, n - 1.0);\n"
    "  vec3 i0 = floor(g); vec3 f = g - i0;\n"
    // Clamp within each tile BEFORE filtering: the atlas edge is not a slice
    // edge. Two bilinear samples then equal the eight-fetch trilinear path.
    "  if (uGradeLutLinear > 0.5) {\n"
    "    float z1 = min(i0.z + 1.0, n - 1.0);\n"
    "    vec2 t0 = vec2(mod(i0.z, uGradeLutG), floor(i0.z / uGradeLutG));\n"
    "    vec2 t1 = vec2(mod(z1, uGradeLutG), floor(z1 / uGradeLutG));\n"
    "    vec2 xy = g.xy + 0.5;\n"
    "    vec3 a = texture(uGradeLut, (t0 * n + xy) / (n * uGradeLutG)).rgb;\n"
    "    vec3 b = texture(uGradeLut, (t1 * n + xy) / (n * uGradeLutG)).rgb;\n"
    "    return mix(a, b, f.z);\n"
    "  }\n"
    "  ivec3 a = ivec3(i0);\n"
    "  ivec3 b = ivec3(min(i0 + 1.0, vec3(n - 1.0)));\n"
    "  vec4 s00 = mix(grade_lut_tex(ivec3(a.x,a.y,a.z)),\n"
    "                 grade_lut_tex(ivec3(b.x,a.y,a.z)), f.x);\n"
    "  vec4 s10 = mix(grade_lut_tex(ivec3(a.x,b.y,a.z)),\n"
    "                 grade_lut_tex(ivec3(b.x,b.y,a.z)), f.x);\n"
    "  vec4 s01 = mix(grade_lut_tex(ivec3(a.x,a.y,b.z)),\n"
    "                 grade_lut_tex(ivec3(b.x,a.y,b.z)), f.x);\n"
    "  vec4 s11 = mix(grade_lut_tex(ivec3(a.x,b.y,b.z)),\n"
    "                 grade_lut_tex(ivec3(b.x,b.y,b.z)), f.x);\n"
    "  return mix(mix(s00, s10, f.y), mix(s01, s11, f.y), f.z).rgb;\n"
    "}\n"
    "in vec2 v_uv; out vec4 frag;\n"
    // -------------------------------------------------------------------------
    // THE POINTWISE CHAIN, Windows SDR order, on display-referred LINEAR 709 o
    // (post Hable / headroom):
    //   grade (ICtCp I curve + gain) -> chroma tuner (Ct/Cp) -> hi-desat
    //   -> gamut constrain -> encode -> taste
    // Every stage is pointwise in the input colour, which is why the whole
    // chain can be baked into the grade LUT (and is what makes the LUT exact
    // up to trilinear interpolation). The exact path here is also the LUT's
    // quality reference: the probe renders |exact - LUT|.
    // -------------------------------------------------------------------------
    // Windows NlsShader.h map_radius, verbatim from nls_pass: identity inside the
    // protected centre, then a quintic Hermite rim back to 1 at the edge.
    "float nlsRadius(float r, float ratio0){\n"
    "  float ratio = mix(1.0, ratio0, clamp(uNlsStrength, 0.0, 1.0));\n"
    "  if (abs(ratio-1.0) <= 0.001) return r;\n"
    "  if (uNlsCenter <= 0.0001) {\n"
    "    float cv = (ratio > 1.0) ? min(uNlsCurve, ratio/max(ratio-1.0,0.001)) : uNlsCurve;\n"
    "    return ratio*r - (ratio-1.0)*pow(r, cv);\n"
    "  }\n"
    "  float cmax = (ratio > 1.0) ? max(0.0, min(0.94, 2.0/ratio - 1.0)) : 0.94;\n"
    "  float c = min(max(uNlsCenter, 0.0), cmax);\n"
    "  if (r <= c) return r*ratio;\n"
    "  float span = max(1.0-c, 0.02);\n"
    "  float t = clamp((r-c)/span, 0.0, 1.0);\n"
    "  float t2=t*t, t3=t2*t, t4=t3*t, t5=t4*t;\n"
    "  float h00=1.0-10.0*t3+15.0*t4-6.0*t5;\n"
    "  float h10=t-6.0*t3+8.0*t4-3.0*t5;\n"
    "  float h01=10.0*t3-15.0*t4+6.0*t5;\n"
    "  float h11=-4.0*t3+7.0*t4-3.0*t5;\n"
    "  float startPosition=c*ratio, startSlope=ratio;\n"
    "  float edgeSlope=max(0.30, 1.0-(ratio-1.0)*uNlsCurve);\n"
    "  if (c > 0.45 || ratio > 1.5)\n"
    "    edgeSlope=min(edgeSlope, 2.0*((1.0-startPosition)/span));\n"
    "  return h00*startPosition + h10*span*startSlope + h01 + h11*span*edgeSlope;\n"
    "}\n"
    "float nlsAxis(float t, float ratio){\n"
    "  float c = t*2.0-1.0;\n"
    "  float m = nlsRadius(abs(c), ratio);\n"
    "  return (c<0.0 ? -m : m)*0.5 + 0.5;\n"
    "}\n"
    // Panel uv -> the coordinate the separate warp would have sampled. `outside`
    // marks the black surround.
    "vec2 nlsMap(vec2 uv, out bool outside){\n"
    "  outside = false;\n"
    "  vec2 c = vec2(uv.x, 1.0 - uv.y);\n"
    "  c = vec2(0.5 + (c.x-0.5)*(1.0-clamp(uNlsCrop.x,0.0,1.0)),\n"
    "           0.5 + (c.y-0.5)*(1.0-clamp(uNlsCrop.y,0.0,1.0)));\n"
    "  if (c.x < uNlsOut.x || c.x > uNlsOut.z ||\n"
    "      c.y < uNlsOut.y || c.y > uNlsOut.w) { outside = true; return vec2(0.0); }\n"
    "  float tx = (c.x-uNlsOut.x)/max(uNlsOut.z-uNlsOut.x, 1e-4);\n"
    "  float ty = (c.y-uNlsOut.y)/max(uNlsOut.w-uNlsOut.y, 1e-4);\n"
    "  return vec2(uNlsActive.x + (uNlsActive.z-uNlsActive.x)*nlsAxis(tx, uNlsRatio.x),\n"
    "              uNlsActive.y + (uNlsActive.w-uNlsActive.y)*nlsAxis(ty, uNlsRatio.y));\n"
    "}\n"
    // FULL-RES post: the deband local correction (as a luma ratio, so chroma
    // is untouched), the MC lift, and the grain. `uv` is the SOURCE coordinate
    // the picture was sampled with, which is how the half-res fields are
    // indexed even when this pass is warping (fused NLS).
    "vec3 applyPost(vec3 col, vec2 uv){\n"
    "  float l = dot(col, vec3(0.2126, 0.7152, 0.0722));\n"
    "  if (uFieldOn > 0.5) {\n"
    "    vec4 f = texture(uField, uv);\n"
    // Use the proxy's local difference, not its absolute luma: colour/gamut
    // processing can offset the real picture from the grayscale proxy.
    "    float flatp = (uFieldThr > 0.0) ? step(abs(f.r), uFieldThr) : 0.0;\n"
    "    col *= mix(1.0, max(l + f.r, 0.0) / max(l, 1e-4), flatp) * f.g;\n"
    "    col = clamp(col, 0.0, 1.0);\n"
    "  }\n"
    "  if (uFieldGrain > 0.0) {\n"
    // MPC-BE's grain amount, synthesised per pixel: upsampled noise reads as
    // soft blotches, so this must stay full res. Three channels, as before.
    "    vec3 q = vec3(dot(uv, vec2(12.9898, 78.233)),\n"
    "                  dot(uv, vec2(39.3468, 11.135)),\n"
    "                  dot(uv, vec2(73.156, 52.235))) + uFieldClock * 0.0002;\n"
    "    vec3 n = fract(sin(q) * 43758.5453);\n"
    "    col += (uFieldGrain * 0.000122070313) * (n - 0.5);\n"
    "  }\n"
    "  return col;\n"
    "}\n"
    // TPDF, 1 LSB peak-to-peak at 10 bits: (u1+u2-1) * 0.5/1023. Integer hash,
    // no sin; one value shared by RGB so hue is untouched.
    "vec3 applyDither(vec3 c){\n"
    "  if (uDitherOn < 0.5) return c;\n"
    "  uint h = (uint(gl_FragCoord.x) * 1973u) ^\n"
    "           (uint(gl_FragCoord.y) * 9277u) ^\n"
    "           (uint(uDitherClock) * 26699u);\n"
    "  h ^= h >> 16; h *= 0x7feb352du; h ^= h >> 15; h *= 0x846ca68bu;\n"
    "  h ^= h >> 16;\n"
    "  float u1 = float(h & 0xffffu) * (1.0 / 65535.0);\n"
    "  h ^= h >> 16; h *= 0x7feb352du; h ^= h >> 15; h *= 0x846ca68bu;\n"
    "  h ^= h >> 16;\n"
    "  float u2 = float(h & 0xffffu) * (1.0 / 65535.0);\n"
    "  float d = (u1 + u2 - 1.0) * (0.5 / 1023.0);\n"
    "  return clamp(c + vec3(d), 0.0, 1.0);\n"
    "}\n"
    "void main(){\n"
    // The unpack pass rendered into an FBO, so the planes are stored
    // bottom-up; flip here or the picture comes out inverted.
    // In fused-NLS mode the coordinate is remapped first, so this pass IS the
    // warp: the sample lands where the separate warp would have fetched it.
    "  vec2 base = v_uv;\n"
    "  if (uNlsMap != 0) {\n"
    "    bool outside;\n"
    "    vec2 s = nlsMap(v_uv, outside);\n"
    "    if (outside) { frag = vec4(0.0, 0.0, 0.0, 1.0); return; }\n"
    "    base = s;\n"
    "  }\n"
    "  vec2 uv2 = vec2(base.x, (uFlipY != 0) ? (1.0 - base.y) : base.y);\n"
    // Two input families: YUV planes (VP ingest) or an RGB F16 texture whose
    // values are in the SOURCE domain (player: mpv render-API output with a
    // source-domain target â€” verified PQ passthrough). uSdrIn bypasses the
    // tone map for 8-bit BT.709 sources in either family.
    "  float r = 0.0, g = 0.0, b = 0.0;\n"
    "#ifndef ZION_CAPTURE\n"
    "  vec3 dvNits = vec3(0.0);\n"
    "#endif\n"
    "  if (uSrcRgb > 0.5) {\n"
    "    vec3 c3 = texture(uRgb, uv2).rgb;\n"
    "    r = c3.r; g = c3.g; b = c3.b;\n"
    "  } else {\n"
    "  ivec2 p = ivec2(clamp(uv2 * src, vec2(0.0), src - vec2(1.0)));\n"
    "  int cx = (uChroma444 != 0) ? p.x : (p.x >> 1);\n"
    "  int cy = (uChroma420 != 0) ? (p.y >> 1) : p.y;\n"
    "#ifdef P010_UINT\n"
    // P010 stores the 10-bit code in the high bits of a 16-bit word.
    "  float Y = float(texelFetch(uY, p, 0).r >> 6) / 1023.0;\n"
    "  uvec2 q = texelFetch(uUV, ivec2(cx, cy), 0).rg;\n"
    "  vec2 uv = vec2(float(q.r >> 6), float(q.g >> 6)) / 1023.0;\n"
    "#else\n"
    "  float Y = texelFetch(uY, p, 0).r;\n"
    "  vec2 uv = texelFetch(uUV, ivec2(cx, cy), 0).rg;\n"
    "#endif\n"
    "#ifndef P010_UINT\n"
    "  if (uSharpen > 0.0) {\n"
    "    int xl = max(p.x-1,0), xr = min(p.x+1,int(src.x)-1);\n"
    "    int yu = max(p.y-1,0), yd = min(p.y+1,int(src.y)-1);\n"
    "    float nb = (texelFetch(uY,ivec2(xl,p.y),0).r +\n"
    "                texelFetch(uY,ivec2(xr,p.y),0).r +\n"
    "                texelFetch(uY,ivec2(p.x,yu),0).r +\n"
    "                texelFetch(uY,ivec2(p.x,yd),0).r) * 0.25;\n"
    "    Y = clamp(Y + uSharpen * 2.0 * (Y - nb), 0.0, 1.0);\n"
    "  }\n"
    "#endif\n"
    "#ifndef ZION_CAPTURE\n"
    "  if (uDvOn > 0.5) {\n"
    // DOLBY VISION: the RPU reshaping maps the sample code divided by
    // 2^BL_bit_depth (pivots are stored the same way), then the FEL residual is
    // composed, then the RPU's own YCbCr->RGB matrix replaces the BT.2020
    // limited-range one. The final LMS round trip is libplacebo's DV colour
    // transform, minus its PQ encode/decode pair (we go straight to nits).
    "    vec3 sigc = clamp(vec3(Y, uv.r, uv.g) * uDvCodeScale, uDvPivLo, uDvPivHi);\n"
    "    vec3 sig = sigc;\n"
    "    vec3 ex = sigc;\n"
    "    if (uDvLutOn > 0.5) sig = dv_lut_sample(sigc);\n"
    "    if (uDvLutOn <= 0.5 || uDvLutProbe > 0.0) {\n"
    "      ex.x = dv_reshape(0, sigc.x, uDvN0, uDvPiv0, uDvC0, sigc);\n"
    "      ex.y = dv_reshape(1, sigc.y, uDvN1, uDvPiv1, uDvC1, sigc);\n"
    "      ex.z = dv_reshape(2, sigc.z, uDvN2, uDvPiv2, uDvC2, sigc);\n"
    "      if (uDvLutOn <= 0.5) sig = ex;\n"
    "    }\n"
    "    if (uDvLutProbe > 0.0) {\n"
    "      frag = vec4(abs(ex - sig) * uDvLutProbe, 1.0);\n"
    "      return;\n"
    "    }\n"
    "    if (uDvNlq > 0.5) {\n"
    // Enhancement layer, sampled as the integer codes the NLQ reads. EL is
    // 1080p against a 2160p BL, so the coord is scaled by uElScale.
    "      ivec2 ep = ivec2(floor(vec2(p) * uElScale));\n"
    "      float eY; vec2 eC;\n"
    "      if (uElFloat != 0) {\n"
    "        eY = texelFetch(uElYf, ep, 0).r * 1023.0;\n"
    // The unpacked float UV plane is HALF height, exactly like the integer
    // plane, so both branches index chroma by the half-height row.
    "        eC = texelFetch(uElUVf, ivec2(ep.x >> 1, ep.y >> 1), 0).rg * 1023.0;\n"
    "      } else {\n"
    "        eY = float(texelFetch(uElY, ep, 0).r >> 6);\n"
    "        uvec2 eq = texelFetch(uElUV, ivec2(ep.x >> 1, ep.y >> 1), 0).rg;\n"
    "        eC = vec2(float(eq.r >> 6), float(eq.g >> 6));\n"
    "      }\n"
    "      vec3 elc = vec3(eY, eC.x, eC.y);\n"
    // LINEAR_DZ dequantization, verbatim from sh_dovi_compose_nlq.
    "      vec3 rr = floor(elc - uDvNlqOff + 0.5);\n"
    "      vec3 res = sign(rr) * ((abs(rr) - 0.5) * uDvNlqSlope + uDvNlqThr);\n"
    // Probe: the dequantized residual (and the EL codes that produced it) as
    // pixels. R = 0.5 + res*4, G = eY/1023, B = (eC.x)/1023. Comparing two
    // captures shows whether the EL values or the residual differ.
    "      if (uResProbe > 0.5) {\n"
    "        frag = vec4(0.5 + clamp(res, -uDvNlqMax, uDvNlqMax) * 4.0,\n"
    "                    1.0);\n"
    "        if (uResProbe > 1.5) frag = vec4(eY / 1023.0, eC.x / 1023.0,\n"
    "                                        eC.y / 1023.0, 1.0);\n"
    "        return;\n"
    "      }\n"
    "      sig = clamp(sig + clamp(res, -uDvNlqMax, uDvNlqMax), 0.0, 1.0);\n"
    "    } else { sig = clamp(sig, 0.0, 1.0); }\n"
    "    vec3 dvc = uDvYcc * (sig - uDvYccOff);\n"
    "    r = dvc.r; g = dvc.g; b = dvc.b;\n"
    // pq_eotf returns NORMALISED linear (the LUT is built /10000), so scale to
    // nits after the LMS round trip.
    "    dvNits = DOVI_LMS2RGB * (uDvLms * vec3(pq_eotf(dvc.r), pq_eotf(dvc.g), pq_eotf(dvc.b))) * 10000.0;\n"
    "  } else\n"
    "#endif\n"
    "  {\n"
    "  float yl = (Y * 1023.0 - 64.0) / 876.0;\n"
    "  float cb = (uv.r * 1023.0 - 512.0) / 896.0;\n"
    "  float cr = (uv.g * 1023.0 - 512.0) / 896.0;\n"
    "  if (uInputBt709 > 0.5) {\n"
    "    r = yl + 1.5748 * cr;\n"
    "    g = yl - 0.187324 * cb - 0.468124 * cr;\n"
    "    b = yl + 1.8556 * cb;\n"
    "  } else {\n"
    "    r = yl + 1.4746 * cr;\n"
    "    g = yl - 0.16455 * cb - 0.57135 * cr;\n"
    "    b = yl + 1.8814 * cb;\n"
    "  }\n"
    "  }\n"
    "  }\n"
    "  if (uSdrIn > 0.5) {\n"
    "    vec3 sc = clamp(vec3(r, g, b), 0.0, 1.0);\n"
    "    if (uFieldOn > 0.5 || uFieldGrain > 0.0) sc = applyPost(sc, uv2);\n"
    // DISPLAY TARGET on the SDR path: the final display-referred re-encode,
    // exactly where Windows' final pass does it. Follow source is identity.
    "    sc = dispEncodeSdr(sc);\n"
    "    frag = vec4(applyDither(sc), 1.0);\n"
    "    return;\n"
    "  }\n"
    // 1. PRE-CURVE: the Unplugged (Reference/Hable) curve, deterministic â€”
    //    exactly PredictDeliveredRelLinear's REFERENCE case:
    //      m = clamp(hable((nits/sdrN)*trim) / hable(ceiling/sdrN), 0, 1)
    //    The divisor is the CEILING the shader uses (4.8 x sdrNits when the
    //    source sends no usable MaxCLL), not the measured peak.
    // The Unplugged curve operates on I (ICtCp intensity), NOT per channel:
    // a per-channel curve raises saturation and shifts hue wherever the
    // channels diverge, and clipping them independently turns faces lavender.
    // STAGE -1: pure HDR10 passthrough â€” emit the PQ-encoded BT.2020 signal
    // untouched: no matrix, no curve, no encode.
    "  if (uPassthrough > 0.5) {\n"
    "    frag = vec4(applyDither(clamp(vec3(r, g, b), 0.0, 1.0)), 1.0);\n"
    "    return;\n"
    "  }\n"
    "  vec3 o;\n"
    "#ifdef ZION_CAPTURE\n"
    "  if (uToneLutOn > 0.5 && uCurveOn > 0.5) {\n"
    "    vec3 m = vec3(captureTone(r),captureTone(g),captureTone(b));\n"
    "    o = zionOutput(m);\n"
    "  } else\n"
    "#endif\n"
    "  {\n"
    "    vec3 nits;\n"
    "#ifndef ZION_CAPTURE\n"
    "    if (uDvOn > 0.5) { nits = dvNits; }\n"
    "    else\n"
    "#endif\n"
    "    { nits = vec3(pq_eotf(r),pq_eotf(g),pq_eotf(b))*10000.0; }\n"
    "    o = zionTone(nits);\n"
    "  }\n"
    // THE POINTWISE CHAIN. Everything from here to the output code is
    // zionChain(): grade -> chroma -> gamut -> encode -> taste. With the grade
    // LUT on, the same function is baked into an N^3 atlas and sampled once;
    // with it off, it runs per pixel and is the LUT's quality reference.
    "  vec3 outc;\n"
    "  if (uGradeLutOn > 0.5) {\n"
    "    outc = grade_lut_sample(pow(clamp(o, 0.0, 1.0), vec3(1.0 / 2.2)));\n"
    "    if (uGradeLutProbe > 0.0) {\n"
    "      vec3 ex = zionChain(o);\n"
    "      frag = vec4(abs(ex - outc) * uGradeLutProbe, 1.0);\n"
    "      return;\n"
    "    }\n"
    "  } else {\n"
    "    outc = zionChain(o);\n"
    "  }\n"
    "  if (uFieldOn > 0.5 || uFieldGrain > 0.0) outc = applyPost(outc, uv2);\n"
    // DISPLAY TARGET: the last display-referred stage. The chain's output is
    // 2.2 code; the target transfer re-encodes it. Follow source / 2.2 skip.
    "  outc = dispEncode(outc);\n"
    "  frag = vec4(applyDither(outc), 1.0);\n"
    "}\n";

// ---- MMR 3-D LUT build pass ------------------------------------------------
//
// One fragment per LUT cell. The full RPU reshape (all components, MMR and
// polynomial segments) is evaluated EXACTLY at the cell centre; the main pass
// interpolates between centres. Rebuilt whenever the per-frame RPU mapping
// changes. RGBA32F atlas: G x G tiles of N x N cells.
static const char *VS_LUT =
    "#version 300 es\n"
    "void main(){ vec2 p = vec2(float((gl_VertexID << 1) & 2),\n"
    "                          float(gl_VertexID & 2));\n"
    "  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); }\n";

static const char *FS_DV_LUT =
    "#version 300 es\n"
    "precision highp float;\n"
    "precision highp int;\n"
    "uniform vec3 uDvPivLo, uDvPivHi;\n"
    "uniform int uDvN0, uDvN1, uDvN2;\n"
    "uniform float uDvPiv0[9], uDvPiv1[9], uDvPiv2[9];\n"
    "uniform vec3 uDvC0[8], uDvC1[8], uDvC2[8];\n"
    "uniform int uDvMmrOn;\n"
    "uniform sampler2D uDvMmr;\n"
    "uniform float uDvLutN, uDvLutG;\n"
    "uniform vec3 uDvLutLo, uDvLutHi;\n"
    "out vec4 frag;\n"
    "float dv_mmr(int row, vec3 sig){\n"
    "  vec4 t0 = texelFetch(uDvMmr, ivec2(0, row), 0);\n"
    "  float s = t0.x;\n"
    "  vec4 sigX; sigX.xyz = sig.xxy * sig.yzz; sigX.w = sigX.x * sig.z;\n"
    "  s += dot(texelFetch(uDvMmr, ivec2(1, row), 0).xyz, sig);\n"
    "  s += dot(texelFetch(uDvMmr, ivec2(2, row), 0), sigX);\n"
    "  if (t0.y >= 2.0) {\n"
    "    vec3 sig2 = sig * sig; vec4 sigX2 = sigX * sigX;\n"
    "    s += dot(texelFetch(uDvMmr, ivec2(3, row), 0).xyz, sig2);\n"
    "    s += dot(texelFetch(uDvMmr, ivec2(4, row), 0), sigX2);\n"
    "    if (t0.y >= 3.0) {\n"
    "      s += dot(texelFetch(uDvMmr, ivec2(5, row), 0).xyz, sig2 * sig);\n"
    "      s += dot(texelFetch(uDvMmr, ivec2(6, row), 0), sigX2 * sigX);\n"
    "    }\n"
    "  }\n"
    "  return s;\n"
    "}\n"
    "float dv_reshape(int c, float s, int n, float piv[9], vec3 co[8],\n"
    "                 vec3 sig){\n"
    "  int idx = 0;\n"
    "  if (n > 2) {\n"
    "    for (int k = 1; k < 8; k++) if (k < n - 1 && s >= piv[k]) idx = k;\n"
    "  }\n"
    "  if (uDvMmrOn != 0) {\n"
    "    if (texelFetch(uDvMmr, ivec2(0, c * 8 + idx), 0).y >= 0.5)\n"
    "      return clamp(dv_mmr(c * 8 + idx, sig), 0.0, 1.0);\n"
    "  }\n"
    "  vec3 pc = co[0];\n"
    "  if (n > 2) { for (int k = 1; k < 8; k++) if (k == idx) pc = co[k]; }\n"
    "  return clamp((pc.z * s + pc.y) * s + pc.x, 0.0, 1.0);\n"
    "}\n"
    "void main(){\n"
    "  ivec2 px = ivec2(gl_FragCoord.xy);\n"
    "  int N = int(uDvLutN); int G = int(uDvLutG);\n"
    "  int z = (px.y / N) * G + (px.x / N);\n"
    "  if (z >= N) { frag = vec4(0.0); return; }\n"
    "  vec3 cell = vec3(float(px.x - (px.x / N) * N),\n"
    "                   float(px.y - (px.y / N) * N), float(z));\n"
    "  vec3 s = uDvLutLo +\n"
    "           (cell + 0.5) / uDvLutN * (uDvLutHi - uDvLutLo);\n"
    "  vec3 sigc = clamp(s, uDvPivLo, uDvPivHi);\n"
    "  vec3 sig;\n"
    "  sig.x = dv_reshape(0, sigc.x, uDvN0, uDvPiv0, uDvC0, sigc);\n"
    "  sig.y = dv_reshape(1, sigc.y, uDvN1, uDvPiv1, uDvC1, sigc);\n"
    "  sig.z = dv_reshape(2, sigc.z, uDvN2, uDvPiv2, uDvC2, sigc);\n"
    "  frag = vec4(sig, 1.0);\n"
    "}\n";

// ---- grade 3-D LUT build pass ---------------------------------------------
//
// One fragment per cell, evaluating zionChain() EXACTLY at the cell centre in
// the display-referred linear 709 cube. The fused pass interpolates between
// centres. This is the SAME text the exact path runs (ZION_SHADER_CORE), so
// the only difference between the two is trilinear interpolation; the probe
// (uGradeLutProbe) renders that difference in code units.
//
// The uniforms mirror FS_PLANAR. They are declared here because the builder is
// a separate program; any name the core reads must exist in both.
static const char *FS_GRADE_LUT =
    "#version 300 es\n"
    "precision highp float;\n"
    "precision highp int;\n"
    "uniform sampler2D uPQLut; uniform sampler2D uPQEncT;\n"
    "uniform float uMLOn, uMLg, uMLS, uMLR, uMLToe, uMLKnee, uMLGuard;\n"
    "uniform float uMLHiKnee, uGamutCap, uMLHiDesat, uMLBlackFloor;\n"
    "uniform float uChromaOn, uChromaNeutral, uChromaFire, uChromaKnee, uChromaSkin;\n"
    "uniform sampler2D uSkinLut; uniform vec4 uSkinUV;\n"
    "uniform float uTasteOn, uTasteShadow, uTastePunch;\n"
    "uniform float uGamutOn;\n"
    "uniform float uGamutMap709;\n"
    ZION_SHADER_CORE
    "uniform float uGradeLutN, uGradeLutG;\n"
    "out vec4 frag;\n"
    "void main(){\n"
    "  ivec2 px = ivec2(gl_FragCoord.xy);\n"
    "  int N = int(uGradeLutN); int G = int(uGradeLutG);\n"
    "  int z = (px.y / N) * G + (px.x / N);\n"
    "  if (z >= N) { frag = vec4(0.0); return; }\n"
    "  vec3 cell = vec3(float(px.x - (px.x / N) * N),\n"
    "                   float(px.y - (px.y / N) * N), float(z));\n"
    "  vec3 s = (cell + 0.5) / uGradeLutN;\n"
    "  frag = vec4(zionChain(pow(s, vec3(2.2))),1.0);\n"
    "}\n";

