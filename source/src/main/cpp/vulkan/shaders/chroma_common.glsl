// SPDX-License-Identifier: GPL-3.0-only
// Shared definitions for the GPU port of rawr ChromaDenoise (adityawarmanfw/rawr,
// native/raw_denoise, GPL-3.0-only). The CPU reference lives in chroma_denoise.cpp; every
// pass below mirrors its arithmetic in the normalised RAW domain (pre lens shading,
// pre white balance applied only inside the VST, as in rawr's chroma_common.glsl).
layout(push_constant) uniform ChromaParams {
    uvec4 dims;  // x = width, y = height, z = half width, w = half height
    vec4 wb;     // xyz = white balance gains
    vec4 noise;  // x = a, y = b (green-channel sensor noise model)
    vec4 edge;   // x = threshold, y = chroma edge, z = guide edge, w = upsample edge
    vec4 fine;   // x = fine U, y = fine V, z = fine Y, w = luma fine
    vec4 misc;   // x = coarse-band threshold multiplier, y = keep-real threshold
    uvec4 ctl;   // x = a-trous scale, y = last scale, z = rows in the first RGB band
} p;

// Full-resolution RGB is split into two row bands so each storage buffer stays within the
// device's maxStorageBufferRange (128 MB on Adreno 740 for a 4096x3072 frame). Band rows are
// even, so 2x2 sampling never straddles the boundary.
layout(std430, set = 0, binding = 0) buffer RgbTop { float rgbTop[]; };
layout(std430, set = 0, binding = 9) buffer RgbBottom { float rgbBottom[]; };

uint rgbOffset(uint x, uint y) {
    return ((y < p.ctl.z ? y : y - p.ctl.z) * p.dims.x + x) * 3u;
}

vec3 loadRgb(uint x, uint y) {
    uint i = rgbOffset(x, y);
    if (y < p.ctl.z) return vec3(rgbTop[i], rgbTop[i + 1u], rgbTop[i + 2u]);
    return vec3(rgbBottom[i], rgbBottom[i + 1u], rgbBottom[i + 2u]);
}

void storeRgb(uint x, uint y, vec3 v) {
    uint i = rgbOffset(x, y);
    if (y < p.ctl.z) {
        rgbTop[i] = v.x; rgbTop[i + 1u] = v.y; rgbTop[i + 2u] = v.z;
    } else {
        rgbBottom[i] = v.x; rgbBottom[i + 1u] = v.y; rgbBottom[i + 2u] = v.z;
    }
}

const float kInvSqrt2 = 0.70710678118654752;
const float kInvSqrt3 = 0.57735026918962576;
const float kInvSqrt6 = 0.40824829046386302;
const float kInvSqrt2Pi = 0.3989422804;

const float kSigU[6] = float[6](0.294, 0.149, 0.075, 0.038, 0.020, 0.011);
const float kSigV[6] = float[6](0.247, 0.120, 0.059, 0.030, 0.016, 0.008);
const float kLowU = 0.017, kLowV = 0.010;
const float kClipFadeLo = 0.15, kClipFadeHi = 0.30;

vec3 toAxes(vec3 v) {
    return vec3((v.r - v.b) * kInvSqrt2, (2.0 * v.g - v.r - v.b) * kInvSqrt6, (v.r + v.g + v.b) * kInvSqrt3);
}

vec3 fromAxes(vec3 a) {
    float y = a.z * kInvSqrt3;
    return vec3(y + a.x * kInvSqrt2 - a.y * kInvSqrt6,
                y + 2.0 * a.y * kInvSqrt6,
                y - a.x * kInvSqrt2 - a.y * kInvSqrt6);
}

// VST forward/inverse: white balance scales signal and noise model together.
vec3 vstForward(vec3 x) {
    vec3 w = p.wb.xyz;
    vec3 ap = p.noise.x * w;
    vec3 bp = p.noise.y * w * w;
    vec3 z = x * w;
    return 2.0 * sqrt(max(z / ap + bp / (ap * ap), vec3(0.0)));
}

vec3 vstInverse(vec3 v) {
    vec3 w = p.wb.xyz;
    vec3 ap = p.noise.x * w;
    vec3 bp = p.noise.y * w * w;
    vec3 z = ap * v * v * 0.25 - bp / ap;
    return z / w;
}

float levelVariance(int s) {
    float u = kLowU * kLowU, v = kLowV * kLowV;
    for (int j = s; j < 6; j++) {
        u += kSigU[j] * kSigU[j];
        v += kSigV[j] * kSigV[j];
    }
    return 0.5 * (u + v);
}

// Abramowitz-Stegun erf approximation and the black-clip bias solve, identical to
// rawr chroma_common.glsl and the CPU reference.
float erfApprox(float x) {
    float t = 1.0 / (1.0 + 0.3275911 * abs(x));
    float y = 1.0 - (((((1.061405429 * t - 1.453152027) * t + 1.421413741) * t - 0.284496736) * t +
                        0.254829592) * t) * exp(-x * x);
    return x < 0.0 ? -y : y;
}

float clippedMean(float mu, float a, float b) {
    float sigma = sqrt(max(a * max(mu, 0.0) + b, 1e-12));
    float z = mu / sigma;
    return mu * 0.5 * (1.0 + erfApprox(z * kInvSqrt2)) + sigma * kInvSqrt2Pi * exp(-0.5 * z * z);
}

float clipBiasDelta(float m, float a, float b) {
    float mu = m;
    for (int i = 0; i < 10; i++) {
        float sigma = sqrt(max(a * max(mu, 0.0) + b, 1e-12));
        float phi = 0.5 * (1.0 + erfApprox(mu / sigma * kInvSqrt2));
        mu = max(mu + (m - clippedMean(mu, a, b)) / max(phi, 0.15), 0.0);
    }
    return mu - m;
}
