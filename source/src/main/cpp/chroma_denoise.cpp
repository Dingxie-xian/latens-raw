// Chroma-only denoise ported to CPU from rawr's ChromaDenoise (adityawarmanfw/rawr,
// native/raw_denoise: ChromaDenoise.cpp + shaders/chroma_*.comp/glsl, GPL-3.0-only).
// The GPU passes are fused into one half-resolution pass sequence: the half-resolution
// variance-stabilised (U', V', Y') plane, six a-trous scales with locally adaptive Wiener
// shrinkage, then a full-resolution luma-guided upsample that never changes the pixel's
// linear luma. Camera2 lens-shading gains are applied after this stage, so g = 1 here.
#include "chroma_denoise.h"

#include "raw_parallel.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace flash::rawpipeline {
namespace {

constexpr int kScales = 6;
// rawr ChromaParams defaults, with the coarse-band threshold multiplier (lumaThreshold)
// set to 1 instead of 1000: the 1000 setting discards the mid/coarse chroma detail (bands
// 3-6), which is the colour variation skin shading relies on.
constexpr float kThreshold = 1.0f;
constexpr float kChromaEdge = 0.2f;
constexpr float kGuideEdge = 1.0f;
constexpr float kUpsampleEdge = 30.0f;
constexpr float kLumaThreshold = 1.0f;
// rawr chroma_final luma-reference branch: negative = Wiener-gated luma reference (rawr default).
constexpr float kKeepReal = 36.0f;
constexpr float kLumaFine = 2.0f;

constexpr float kInvSqrt2 = 0.70710678118654752f;
constexpr float kInvSqrt3 = 0.57735026918962576f;
constexpr float kInvSqrt6 = 0.40824829046386302f;

constexpr float kSigU[kScales] = {0.294f, 0.149f, 0.075f, 0.038f, 0.020f, 0.011f};
constexpr float kSigV[kScales] = {0.247f, 0.120f, 0.059f, 0.030f, 0.016f, 0.008f};
constexpr float kLowU = 0.017f;
constexpr float kLowV = 0.010f;
constexpr float kFineU = 0.23f;
constexpr float kFineV = 0.22f;
constexpr float kFineY = 0.96f;
constexpr float kClipFadeLo = 0.15f;
constexpr float kClipFadeHi = 0.30f;
constexpr float kInvSqrt2Pi = 0.3989422804f;

constexpr float kB3[5] = {1.0f / 16.0f, 4.0f / 16.0f, 6.0f / 16.0f, 4.0f / 16.0f, 1.0f / 16.0f};

struct Rgb {
    float r, g, b;
};

struct Plane {
    float u, v, y;
};

struct HalfMean {
    float r, g, b, zero;
};

float clampf(float value, float low, float high) {
    return std::min(std::max(value, low), high);
}

float smoothstep(float low, float high, float value) {
    const float t = clampf((value - low) / (high - low), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

float levelVariance(int scale) {
    float u = kLowU * kLowU;
    float v = kLowV * kLowV;
    for (int j = scale; j < kScales; ++j) {
        u += kSigU[j] * kSigU[j];
        v += kSigV[j] * kSigV[j];
    }
    return 0.5f * (u + v);
}

// Offline VST/axes helpers: white balance scales the noise model and the signal together,
// matching rawr's chroma_common.glsl.
struct Transform {
    float noiseA;
    float noiseB;
    std::array<float, 3> wb;

    float vstForward(float x, int channel) const {
        const float w = wb[channel];
        const float ap = noiseA * w;
        const float bp = noiseB * w * w;
        const float z = x * w;
        return 2.0f * std::sqrt(std::max(z / ap + bp / (ap * ap), 0.0f));
    }

    float vstInverse(float v, int channel) const {
        const float w = wb[channel];
        const float ap = noiseA * w;
        const float bp = noiseB * w * w;
        const float z = ap * v * v * 0.25f - bp / ap;
        return z / w;
    }
};

Plane toAxes(float r, float g, float b) {
    return {(r - b) * kInvSqrt2, (2.0f * g - r - b) * kInvSqrt6, (r + g + b) * kInvSqrt3};
}

Rgb fromAxes(float u, float v, float y) {
    const float base = y * kInvSqrt3;
    return {base + u * kInvSqrt2 - v * kInvSqrt6, base + 2.0f * v * kInvSqrt6,
            base - u * kInvSqrt2 - v * kInvSqrt6};
}

// rawr chroma_common.glsl: Abramowitz-Stegun erf approximation and black-clip bias solve.
float erfApprox(float x) {
    const float t = 1.0f / (1.0f + 0.3275911f * std::abs(x));
    float y = 1.0f - (((((1.061405429f * t - 1.453152027f) * t + 1.421413741f) * t - 0.284496736f) * t +
                       0.254829592f) * t) * std::exp(-x * x);
    return x < 0.0f ? -y : y;
}

float clippedMean(float mu, float a, float b) {
    const float sigma = std::sqrt(std::max(a * std::max(mu, 0.0f) + b, 1e-12f));
    const float z = mu / sigma;
    return mu * 0.5f * (1.0f + erfApprox(z * kInvSqrt2)) + sigma * kInvSqrt2Pi * std::exp(-0.5f * z * z);
}

float clipBiasDelta(float m, float a, float b) {
    float mu = m;
    for (int i = 0; i < 10; ++i) {
        const float sigma = std::sqrt(std::max(a * std::max(mu, 0.0f) + b, 1e-12f));
        const float phi = 0.5f * (1.0f + erfApprox(mu / sigma * kInvSqrt2));
        mu = std::max(mu + (m - clippedMean(mu, a, b)) / std::max(phi, 0.15f), 0.0f);
    }
    return mu - m;
}

int clampIndex(int value, int high) {
    return std::min(std::max(value, 0), high);
}

// exp2 of a non-positive value (rawr only uses exp2(-max(e, 0)) and the
// luma-guided upsample weight exp2(-dg^2 * ku)). The exponent field gives
// 2^floor(x) * (1 + fraction); the mantissa correction brings the relative
// error under 0.7% without a libm call per tap.
float fastExp2(float x) {
    const float clamped = std::max(x, -126.0f);
    union {
        uint32_t i;
        float f;
    } value;
    value.i = uint32_t(int((clamped + 127.0f) * 8388608.0f));
    const float fraction = float(value.i & 0x7fffffu) * (1.0f / 8388608.0f);
    return value.f * (1.0f + fraction * (1.0f - fraction) * -0.2288f);
}

} // namespace

void denoiseChroma(
    std::vector<float>& rgb, int width, int height, const std::array<float, 3>& whiteBalance,
    const ChromaNoiseModel& noise
) {
    if (!noise.valid() || width < 2 || height < 2 ||
        !(whiteBalance[0] > 0.0f && whiteBalance[1] > 0.0f && whiteBalance[2] > 0.0f) ||
        rgb.size() != size_t(width) * size_t(height) * 3 || width > std::numeric_limits<int>::max() - 1 ||
        height > std::numeric_limits<int>::max() - 1) {
        return;
    }
    const int hw = (width + 1) / 2;
    const int hh = (height + 1) / 2;
    const size_t halfCount = size_t(hw) * size_t(hh);
    const size_t fullCount = size_t(width) * size_t(height);
    [[maybe_unused]] const int workers = rawWorkers(fullCount);
    const Transform transform{noise.a, noise.b, whiteBalance};

    std::vector<Plane> fine(halfCount);
    std::vector<Plane> coarse(halfCount);
    std::vector<Plane> accum(halfCount);
    std::vector<float> confidence(halfCount, 1.0f);
    std::vector<HalfMean> mean;

    // ---- chroma_mean + chroma_bias: black-clip bias correction (single frames only) ----
    {
        mean.resize(halfCount);
        #pragma omp parallel for schedule(static) num_threads(workers) if(workers > 1)
        for (int y = 0; y < hh; ++y) {
            for (int x = 0; x < hw; ++x) {
                const int px = std::min(x * 2, width - 1);
                const int py = std::min(y * 2, height - 1);
                const int px1 = std::min(px + 1, width - 1);
                const int py1 = std::min(py + 1, height - 1);
                HalfMean value{};
                const int xs[2] = {px, px1};
                const int ys[2] = {py, py1};
                for (int j = 0; j < 2; ++j) {
                    for (int i = 0; i < 2; ++i) {
                        const float* pixel = rgb.data() + (size_t(ys[j]) * width + xs[i]) * 3;
                        value.r += pixel[0];
                        value.g += pixel[1];
                        value.b += pixel[2];
                        value.zero += float(pixel[0] <= 0.0f) + float(pixel[1] <= 0.0f) + float(pixel[2] <= 0.0f);
                    }
                }
                value.r *= 0.25f;
                value.g *= 0.25f;
                value.b *= 0.25f;
                value.zero /= 12.0f;
                mean[size_t(y) * hw + x] = value;
            }
        }
        constexpr float kGaussianDenominator = 2.0f * 1.6f * 1.6f;
        std::array<float, 49> gaussian{};
        float totalGaussian = 0.0f;
        for (int j = -3; j <= 3; ++j) {
            for (int i = -3; i <= 3; ++i) {
                const float w = std::exp(-float(i * i + j * j) / kGaussianDenominator);
                gaussian[size_t((j + 3) * 7 + i + 3)] = w;
                totalGaussian += w;
            }
        }
        #pragma omp parallel for schedule(static) num_threads(workers) if(workers > 1)
        for (int y = 0; y < hh; ++y) {
            for (int x = 0; x < hw; ++x) {
                float ar = 0.0f, ag = 0.0f, ab = 0.0f, az = 0.0f;
                for (int j = -3; j <= 3; ++j) {
                    const int yy = clampIndex(y + j * 2, hh - 1);
                    for (int i = -3; i <= 3; ++i) {
                        const int xx = clampIndex(x + i * 2, hw - 1);
                        const float w = gaussian[size_t((j + 3) * 7 + i + 3)];
                        const auto& m = mean[size_t(yy) * hw + xx];
                        ar += w * m.r;
                        ag += w * m.g;
                        ab += w * m.b;
                        az += w * m.zero;
                    }
                }
                const float weightSum = totalGaussian;
                ar /= weightSum;
                ag /= weightSum;
                ab /= weightSum;
                az /= weightSum;
                const float gate = smoothstep(0.0f, 0.02f, az);
                Rgb delta{};
                if (gate > 0.0f) {
                    delta.r = clipBiasDelta(ar, noise.a, noise.b) * gate;
                    delta.g = clipBiasDelta(ag, noise.a, noise.b) * gate;
                    delta.b = clipBiasDelta(ab, noise.a, noise.b) * gate;
                }
                const size_t index = size_t(y) * hw + x;
                // Reuse the fine plane for the clip-bias delta until chroma_pre writes it.
                fine[index] = {delta.r, delta.g, delta.b};
                confidence[index] = 1.0f - smoothstep(kClipFadeLo, kClipFadeHi, az);
            }
        }
        // The clip-bias correction is added to the source pixels once; every later pass reads
        // the corrected values (the GPU applies it on every load instead).
        #pragma omp parallel for schedule(static) num_threads(workers) if(workers > 1)
        for (int y = 0; y < height; ++y) {
            const size_t halfRow = size_t(y / 2) * hw;
            for (int x = 0; x < width; ++x) {
                const Plane& delta = fine[halfRow + size_t(x / 2)];
                float* pixel = rgb.data() + (size_t(y) * width + x) * 3;
                pixel[0] += delta.u;
                pixel[1] += delta.v;
                pixel[2] += delta.y;
            }
        }
        std::vector<HalfMean>().swap(mean);
    }

    // ---- chroma_pre: half-resolution VST (U', V', Y') and the noisy luma reference ----
    #pragma omp parallel for schedule(static) num_threads(workers) if(workers > 1)
    for (int y = 0; y < hh; ++y) {
        for (int x = 0; x < hw; ++x) {
            const int px = std::min(x * 2, width - 1);
            const int py = std::min(y * 2, height - 1);
            const int px1 = std::min(px + 1, width - 1);
            const int py1 = std::min(py + 1, height - 1);
            const int xs[2] = {px, px1};
            const int ys[2] = {py, py1};
            Plane sum{0.0f, 0.0f, 0.0f};
            for (int j = 0; j < 2; ++j) {
                for (int i = 0; i < 2; ++i) {
                    const float* pixel = rgb.data() + (size_t(ys[j]) * width + xs[i]) * 3;
                    const Plane axes = toAxes(
                        transform.vstForward(pixel[0], 0), transform.vstForward(pixel[1], 1),
                        transform.vstForward(pixel[2], 2)
                    );
                    sum.u += axes.u;
                    sum.v += axes.v;
                    sum.y += axes.y;
                }
            }
            const size_t index = size_t(y) * hw + x;
            const float conf = confidence[index];
            fine[index] = {sum.u * 0.25f * conf, sum.v * 0.25f * conf, sum.y * 0.25f};
            accum[index] = {0.0f, 0.0f, sum.y * 0.25f};
        }
    }

    // The final pass only needs the noisy half-resolution Y' (fine-band reference).
    std::vector<float> noisyY(halfCount);
    for (size_t i = 0; i < halfCount; ++i) noisyY[i] = accum[i].y;

    // ---- six a-trous scales + Wiener shrinkage of the chroma detail layers ----
    for (int s = 0; s < kScales; ++s) {
        const int mult = 1 << s;
        const float invL2 = 1.0f / levelVariance(s);
        #pragma omp parallel for schedule(static) num_threads(workers) if(workers > 1)
        for (int y = 0; y < hh; ++y) {
            for (int x = 0; x < hw; ++x) {
                const Plane center = fine[size_t(y) * hw + x];
                float weightSum = 0.0f;
                Plane sum{0.0f, 0.0f, 0.0f};
                for (int jj = 0; jj < 5; ++jj) {
                    const int yy = clampIndex(y + mult * (jj - 2), hh - 1);
                    for (int ii = 0; ii < 5; ++ii) {
                        const int xx = clampIndex(x + mult * (ii - 2), hw - 1);
                        const Plane sample = fine[size_t(yy) * hw + xx];
                        const float du = center.u - sample.u;
                        const float dv = center.v - sample.v;
                        const float dy = center.y - sample.y;
                        const float e = (du * du + dv * dv) * invL2 * kChromaEdge + dy * dy * kGuideEdge - 9.0f;
                        const float w = kB3[jj] * kB3[ii] * (e > 20.0f ? 0.0f : fastExp2(-std::max(e, 0.0f)));
                        weightSum += w;
                        sum.u += w * sample.u;
                        sum.v += w * sample.v;
                        sum.y += w * sample.y;
                    }
                }
                coarse[size_t(y) * hw + x] = {sum.u / weightSum, sum.v / weightSum, sum.y / weightSum};
            }
        }
        const int step = std::max(1, mult / 2);
        const float invSigU = 1.0f / kSigU[s];
        const float invSigV = 1.0f / kSigV[s];
        const float kk = kThreshold * (s >= 2 ? kLumaThreshold : 1.0f);
        const bool last = s == kScales - 1;
        #pragma omp parallel for schedule(static) num_threads(workers) if(workers > 1)
        for (int y = 0; y < hh; ++y) {
            for (int x = 0; x < hw; ++x) {
                const size_t index = size_t(y) * hw + x;
                const float du = fine[index].u - coarse[index].u;
                const float dv = fine[index].v - coarse[index].v;
                float energy = 0.0f;
                float weightSum = 0.0f;
                for (int j = -2; j <= 2; ++j) {
                    const int yy = clampIndex(y + j * step, hh - 1);
                    for (int i = -2; i <= 2; ++i) {
                        const int xx = clampIndex(x + i * step, hw - 1);
                        const size_t q = size_t(yy) * hw + xx;
                        const float qu = (fine[q].u - coarse[q].u) * invSigU;
                        const float qv = (fine[q].v - coarse[q].v) * invSigV;
                        const float w = (std::abs(i) == 2 || std::abs(j) == 2) ? 1.0f
                                        : ((i == 0 && j == 0) ? 3.0f : 2.0f);
                        energy += w * 0.5f * (qu * qu + qv * qv);
                        weightSum += w;
                    }
                }
                energy /= weightSum;
                const float gain = std::max(0.0f, 1.0f - kk * kk / std::max(energy, 1e-6f));
                const float amountU = gain * du;
                const float amountV = gain * dv;
                if (last) {
                    const float totalU = accum[index].u + amountU;
                    const float totalV = accum[index].v + amountV;
                    // Last scale: accum holds the final denoised plane (U', V', smooth Y').
                    accum[index] = {coarse[index].u + totalU, coarse[index].v + totalV, coarse[index].y};
                } else {
                    accum[index].u += amountU;
                    accum[index].v += amountV;
                }
            }
        }
        fine.swap(coarse);
    }
    std::vector<Plane>().swap(fine);
    std::vector<Plane>().swap(coarse);

    // ---- chroma_final: fine-band luma reference and full-resolution colour ratios ----
    std::vector<float> fineBand(fullCount);
    #pragma omp parallel for schedule(static) num_threads(workers) if(workers > 1)
    for (int y = 0; y < height; ++y) {
        const float fpY = (float(y) + 0.5f) * 0.5f - 0.5f;
        const int iy = static_cast<int>(std::floor(fpY));
        const float fy = fpY - float(iy);
        for (int x = 0; x < width; ++x) {
            const float* pixel = rgb.data() + (size_t(y) * width + x) * 3;
            const Plane axes = toAxes(
                transform.vstForward(pixel[0], 0), transform.vstForward(pixel[1], 1),
                transform.vstForward(pixel[2], 2)
            );
            const float fpX = (float(x) + 0.5f) * 0.5f - 0.5f;
            const int ix = static_cast<int>(std::floor(fpX));
            const float fx = fpX - float(ix);
            float smoothY = 0.0f;
            for (int j = 0; j < 2; ++j) {
                const int yy = clampIndex(iy + j, hh - 1);
                const float wy = j == 0 ? 1.0f - fy : fy;
                for (int i = 0; i < 2; ++i) {
                    const int xx = clampIndex(ix + i, hw - 1);
                    const float wx = i == 0 ? 1.0f - fx : fx;
                    smoothY += wx * wy * noisyY[size_t(yy) * hw + xx];
                }
            }
            fineBand[size_t(y) * width + x] = axes.y - smoothY;
        }
    }

    #pragma omp parallel for schedule(static) num_threads(workers) if(workers > 1)
    for (int y = 0; y < height; ++y) {
        const float fpY = (float(y) + 0.5f) * 0.5f - 0.5f;
        const int iy = static_cast<int>(std::floor(fpY));
        const float fy = fpY - float(iy);
        for (int x = 0; x < width; ++x) {
            float* pixel = rgb.data() + (size_t(y) * width + x) * 3;
            const Plane axes = toAxes(
                transform.vstForward(pixel[0], 0), transform.vstForward(pixel[1], 1),
                transform.vstForward(pixel[2], 2)
            );
            const float fpX = (float(x) + 0.5f) * 0.5f - 0.5f;
            const int ix = static_cast<int>(std::floor(fpX));
            const float fx = fpX - float(ix);
            float weightSum = 0.0f, plainU = 0.0f, plainV = 0.0f, lumaSum = 0.0f;
            float guidedU = 0.0f, guidedV = 0.0f;
            for (int j = 0; j < 2; ++j) {
                const int yy = clampIndex(iy + j, hh - 1);
                const float wy = j == 0 ? 1.0f - fy : fy;
                for (int i = 0; i < 2; ++i) {
                    const int xx = clampIndex(ix + i, hw - 1);
                    const float wl = (i == 0 ? 1.0f - fx : fx) * wy;
                    const Plane r = accum[size_t(yy) * hw + xx];
                    const float dg = axes.y - r.y;
                    const float w = wl * fastExp2(-dg * dg * kUpsampleEdge);
                    guidedU += w * r.u;
                    guidedV += w * r.v;
                    weightSum += w;
                    plainU += wl * r.u;
                    plainV += wl * r.v;
                    lumaSum += wl * r.y;
                }
            }
            float uvU = weightSum > 1e-4f ? guidedU / weightSum : plainU;
            float uvV = weightSum > 1e-4f ? guidedV / weightSum : plainV;
            const size_t halfIndex = size_t(std::min(y / 2, hh - 1)) * hw + std::min(x / 2, hw - 1);
            const float conf = confidence[halfIndex];
            if (kKeepReal > 0.0f) {
                const float dcU = (axes.u - uvU) / kFineU;
                const float dcV = (axes.v - uvV) / kFineV;
                const float keep = smoothstep(kKeepReal, 2.25f * kKeepReal, dcU * dcU + dcV * dcV);
                const float blend = keep * conf;
                uvU += (axes.u - uvU) * blend;
                uvV += (axes.v - uvV) * blend;
            }
            float n = 0.0f;
            for (int j = -1; j <= 1; ++j) {
                const int yy = clampIndex(y + j, height - 1);
                for (int i = -1; i <= 1; ++i) {
                    const int xx = clampIndex(x + i, width - 1);
                    const float d = fineBand[size_t(yy) * width + xx] / kFineY;
                    const float w = float((i == 0 ? 2 : 1) * (j == 0 ? 2 : 1));
                    n += w * d * d;
                }
            }
            n /= 16.0f;
            const float ysRef = lumaSum + std::max(0.0f, 1.0f - kLumaFine * kLumaFine / std::max(n, 1e-6f)) *
                                              fineBand[size_t(y) * width + x];
            const Rgb smooth = fromAxes(uvU, uvV, ysRef);
            const float smoothRgb[3] = {
                std::max(transform.vstInverse(smooth.r, 0) * whiteBalance[0], 0.0f),
                std::max(transform.vstInverse(smooth.g, 1) * whiteBalance[1], 0.0f),
                std::max(transform.vstInverse(smooth.b, 2) * whiteBalance[2], 0.0f),
            };
            float smoothSum = smoothRgb[0] + smoothRgb[1] + smoothRgb[2];
            const float originalSum = std::max(
                pixel[0] * whiteBalance[0] + pixel[1] * whiteBalance[1] + pixel[2] * whiteBalance[2], 0.0f
            );
            if (smoothSum > 1e-7f) {
                const float scale = originalSum / smoothSum;
                pixel[0] = smoothRgb[0] * scale;
                pixel[1] = smoothRgb[1] * scale;
                pixel[2] = smoothRgb[2] * scale;
            } else {
                pixel[0] = originalSum / 3.0f;
                pixel[1] = originalSum / 3.0f;
                pixel[2] = originalSum / 3.0f;
            }
            // smoothRgb is in the white-balanced domain; divide the gains back out.
            pixel[0] /= whiteBalance[0];
            pixel[1] /= whiteBalance[1];
            pixel[2] /= whiteBalance[2];
        }
    }
}

} // namespace flash::rawpipeline
