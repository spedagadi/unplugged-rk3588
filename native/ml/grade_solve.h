// Port of the DirectX renderer's band controller:
//   GradeChainDelivered  (DX11VideoProcessor.cpp ~2356) - analytic model of the
//                        grade chain, in I_norm (normalised PQ) space
//   SolveGrade           (~2395) - Gauss-Newton joint solve for the three
//                        actuators (S slope, G gamma, R rolloff) against three
//                        delivered-fraction-of-white band targets
//
// Copied to keep the board's behaviour identical to the Windows oracle; the
// comments that explain WHY (slope not pedestal, base+correction rather than
// replacement, probe in the direction with room) live with the code.
#pragma once

float GradeChainDelivered(float w, float S, float G, float R, float kneeShadow,
                          float guard, float kneeHi, float sdrNits, float baseG,
                          float baseR);

void SolveGrade(const float wAnchor[3], const float wTarget[3],
                float kneeShadow, float guard, float kneeHi, float sdrNits,
                float baseG, float baseR, float &outS, float &outG, float &outR);