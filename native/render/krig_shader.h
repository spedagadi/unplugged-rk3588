// SPDX-License-Identifier: LGPL-3.0-or-later
// Adapted from KrigBilateral by Shiandow, published by igv:
// https://gist.github.com/igv/a015fc885d5c22e6891820ad89555637
// Revision 038064821c5f768dfc6c00261535018d5932cdd5.
// GLES3 port: explicit texel addressing, generated unrolled solve, guarded
// pivots, and explicit chroma siting. See third_party/krig/ for license texts.
//
// This library is free software; you can redistribute it and/or modify it
// under the terms of the GNU Lesser General Public License as published by
// the Free Software Foundation; either version 3, or any later version.
// This library is distributed WITHOUT ANY WARRANTY; without even the implied
// warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

#pragma once

#include <cstdio>
#include <string>

namespace uq {

static const char *kKrigGuide = R"GLSL(
precision highp float;
precision highp int;
uniform sampler2D uInput;
uniform int uAxis;
uniform float uChromaX;
uniform float uChromaY;
out vec4 frag;
float kernel(float x) {
    return dot(vec3(0.42659, -0.49656, 0.076849),
               cos(vec3(0.0, 1.0, 2.0) * 3.14159265359 * (x + 1.0)));
}
void main() {
    ivec2 dst = ivec2(gl_FragCoord.xy);
    ivec2 size = textureSize(uInput, 0);
    float center = uAxis == 1 ? float(dst.y) * 2.0 + uChromaY
                              : float(dst.x) * 2.0 + uChromaX;
    int low = int(ceil(center - 2.0));
    int high = int(floor(center + 2.0));
    vec2 avg = vec2(0.0);
    float weight = 0.0;
    for (int k = low; k <= high; ++k) {
        ivec2 p = uAxis == 1 ? ivec2(dst.x, k) : ivec2(k, dst.y);
        vec2 v = texelFetch(uInput, clamp(p, ivec2(0), size - 1), 0).rg;
        float w = kernel((float(k) - center) * 0.5);
        avg += w * vec2(v.x, v.x * v.x);
        weight += w;
    }
    avg /= weight;
    float variance = abs(avg.y - avg.x * avg.x);
    if (uAxis == 0) {
        ivec2 p = ivec2(int(floor(center + 0.5)), dst.y);
        variance += texelFetch(uInput, clamp(p, ivec2(0), size - 1), 0).g;
    }
    frag = vec4(avg.x, variance, 0.0, 1.0);
}
)GLSL";

static std::string krigReconstructSource() {
    std::string source = R"GLSL(
precision highp float;
precision highp int;
uniform sampler2D uY;
uniform sampler2D uUV;
uniform sampler2D uGuide;
uniform float uChromaX;
uniform float uChromaY;
out vec4 frag;
const float noise = 256.0 / (255.0 * 255.0);
const vec2 coords[9] = vec2[9](
    vec2(-1,-1), vec2(-1,0), vec2(-1,1), vec2(0,-1),
    vec2(0,1), vec2(1,-1), vec2(1,0), vec2(1,1), vec2(0,0));
int indexOf(int i, int j) {
    int lo = min(i,j), hi = max(i,j);
    return lo * 8 + hi - lo * (lo + 1) / 2;
}
float covariance(vec2 a, vec2 b, vec2 distance, float localVar, float variance) {
    float d = a.x - b.x;
    return inversesqrt(1.0 + (a.y + b.y) / variance) *
           exp(-0.5 * (d*d / (localVar + a.y + b.y) +
                       dot(distance, distance) / 2.25));
}
void main() {
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    // Textures are bottom-up: source top siting maps to luma row 1, not 0.
    vec2 position = (vec2(pixel) - vec2(uChromaX, uChromaY)) * 0.5;
    vec2 anchor = floor(position + 0.5);
    vec2 offset = position - anchor;
    ivec2 size = textureSize(uUV, 0);
    vec4 X[9];
    vec4 total = vec4(0.0);
)GLSL";
    char line[1024];
    for (int i = 0; i < 9; ++i) {
        std::snprintf(line, sizeof line,
            "{ ivec2 p=clamp(ivec2(anchor+coords[%d]),ivec2(0),size-1);"
            "X[%d]=vec4(texelFetch(uGuide,p,0).rg,texelFetch(uUV,p,0).rg);"
            "vec2 w=clamp(1.5-abs(coords[%d]),0.0,1.0);"
            "total+=w.x*w.y*vec4(X[%d].x,X[%d].x*X[%d].x,X[%d].y,1.0); }\n",
            i,i,i,i,i,i,i);
        source += line;
    }
    source += R"GLSL(
    total.xyz /= total.w;
    float localVar = abs(total.y - total.x*total.x) + noise;
    float variance = localVar + total.z;
    float y = texelFetch(uY, pixel, 0).r;
    float matrix[36];
    float rhs[8];
    float centerCov[9];
    float centerTarget = inversesqrt(1.0 + X[8].y / variance) *
        exp(-0.5 * ((X[8].x-y)*(X[8].x-y) / (localVar+X[8].y) +
                     dot(offset,offset) / 2.25));
)GLSL";
    for (int i = 0; i < 9; ++i) {
        std::snprintf(line,sizeof line,
            "centerCov[%d]=covariance(X[%d].xy,X[8].xy,coords[%d],localVar,variance);\n",
            i,i,i);
        source += line;
    }
    for (int i = 0; i < 8; ++i) {
        std::snprintf(line,sizeof line,
            "{ vec2 delta=coords[%d]-offset; float d=X[%d].x-y;"
            "float target=inversesqrt(1.0+X[%d].y/variance)*"
            "exp(-0.5*(d*d/(localVar+X[%d].y)+dot(delta,delta)/2.25));"
            "rhs[%d]=target-centerTarget-centerCov[%d]+centerCov[8]; }\n",
            i,i,i,i,i,i);
        source += line;
        for (int j = i; j < 8; ++j) {
            std::snprintf(line,sizeof line,
                "matrix[indexOf(%d,%d)]=covariance(X[%d].xy,X[%d].xy,"
                "coords[%d]-coords[%d],localVar,variance)"
                "-centerCov[%d]-centerCov[%d]+centerCov[8];\n",
                i,j,i,j,i,j,i,j);
            source += line;
        }
    }
    // Constant indices are essential on Mali: dynamic arrays spill the solve
    // to memory. This emits the upstream unrolled elimination/backsolve.
    for (int k = 0; k < 7; ++k) {
        for (int i = k+1; i < 8; ++i) {
            std::snprintf(line,sizeof line,
                "{ float factor=matrix[indexOf(%d,%d)]/"
                "max(matrix[indexOf(%d,%d)],1e-6); rhs[%d]-=rhs[%d]*factor;\n",
                k,i,k,k,i,k);
            source += line;
            for (int j = i; j < 8; ++j) {
                std::snprintf(line,sizeof line,
                    "matrix[indexOf(%d,%d)]-=matrix[indexOf(%d,%d)]*factor;\n",
                    i,j,k,j);
                source += line;
            }
            source += "}\n";
        }
    }
    source += "vec2 result=X[8].zw;\n";
    for (int i = 7; i >= 0; --i) {
        for (int j = i+1; j < 8; ++j) {
            std::snprintf(line,sizeof line,
                "rhs[%d]-=matrix[indexOf(%d,%d)]*rhs[%d];\n",i,i,j,j);
            source += line;
        }
        std::snprintf(line,sizeof line,
            "rhs[%d]/=max(matrix[indexOf(%d,%d)],1e-6);"
            "result+=rhs[%d]*(X[%d].zw-X[8].zw);\n",i,i,i,i,i);
        source += line;
    }
    source += "frag=vec4(result,0.0,1.0); }\n";
    return source;
}

} // namespace uq
