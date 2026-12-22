// SPDX-License-Identifier: GPL-3.0-or-later
// Adapted from RawLens agx_srgb8.glsl basic_encoded (RawLens revision
// 42b61383831a2b23030ce03b7e44e66fdfad8650, GPL-3.0-or-later), whose highlight
// compression comes from Khronos PBR Neutral (Apache-2.0).
#include "display_transform.h"

#include "raw_parallel.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace flash::rawpipeline {
namespace {

void validateOptions(const DisplayTransformOptions& options) {
    if (!std::isfinite(options.exposureGain) || options.exposureGain < 0.0f) {
        throw std::invalid_argument("Display exposure gain must be finite and non-negative.");
    }
    if (!std::isfinite(options.highlightShoulder) || options.highlightShoulder < 0.0f ||
        options.highlightShoulder > 1.0f) {
        throw std::invalid_argument("Display highlight shoulder must be finite and between 0 and 1.");
    }
}

float clamp01(float value) {
    return value < 0.0f ? 0.0f : (value > 1.0f ? 1.0f : value);
}

float srgbOetf(float linear) {
    return linear <= 0.0031308f ? 12.92f * linear
                                : 1.055f * std::pow(linear, 1.0f / 2.4f) - 0.055f;
}

// The raster path evaluates far too many sRGB OETFs for a libm powf call per
// channel. A uniform linear-interpolated table over [0, 1] stays within ~2e-5
// of the exact OETF everywhere (under 0.01 of one 8-bit code), and the
// single-pixel entry point keeps using the exact powf formula.
constexpr int kOetfTableSize = 4096;

struct OetfTable {
    std::array<float, kOetfTableSize + 1> values;
    OetfTable() {
        for (int i = 0; i <= kOetfTableSize; ++i) {
            const float linear = static_cast<float>(i) / kOetfTableSize;
            values[i] = linear <= 0.0031308f
                ? 12.92f * linear
                : 1.055f * std::pow(linear, 1.0f / 2.4f) - 0.055f;
        }
    }
};

const float* oetfTable() {
    static const OetfTable table;
    return table.values.data();
}

float srgbOetfFast(float linear, const float* table) {
    const float position = linear * kOetfTableSize;
    const int index = static_cast<int>(position);
    if (index >= kOetfTableSize) return table[kOetfTableSize];
    const float fraction = position - static_cast<float>(index);
    return table[index] + (table[index + 1] - table[index]) * fraction;
}

// RawLens basic_encoded without the sRGB OETF. `knee` is derived from the
// shoulder strength once per image. Non-finite samples cannot pass through the
// ratio: NaN is treated as zero and positive infinity saturates towards white.
// The result is clamped to [0, 1] and still scene-linear.
void toneMapLinear(float r, float g, float b, float gain, float knee, float* scene) {
    float values[3] = {r * gain, g * gain, b * gain};
    for (float& value : values) {
        if (std::isnan(value) || value <= 0.0f) value = 0.0f;
        else if (std::isinf(value)) value = 1.0e6f;
    }
    const float peak = std::max(values[0], std::max(values[1], values[2]));
    if (peak > knee) {
        const float d = 1.0f - knee;
        const float mapped = 1.0f - d * (d / (peak + d - knee));
        const float scale = mapped / peak;
        for (float& value : values) value *= scale;
        const float white = 1.0f - 1.0f / (1.0f + 0.15f * (peak - mapped));
        for (float& value : values) value += (mapped - value) * white;
    }
    for (int channel = 0; channel < 3; ++channel) {
        scene[channel] = clamp01(values[channel]);
    }
}

// RawLens hash01 over a fixed per-pixel base. The three channels share the
// pixel term. Quantization happens in the 0..255 code space so the clamp and
// the +/-0.5 code hash share one multiply-add.
uint8_t quantize(float encoded, bool dither, uint32_t pixelBase, uint32_t channel) {
    float value = clamp01(encoded) * 255.0f;
    if (dither) {
        uint32_t bits = pixelBase + channel * 0x68bc21ebu;
        bits ^= bits >> 16;
        bits *= 0x7feb352du;
        bits ^= bits >> 15;
        const float hash = static_cast<float>((bits >> 8) & 0x00ffffffu) * (1.0f / 16777216.0f);
        value += hash - 0.5f;
    }
    value = value < 0.0f ? 0.0f : (value > 255.0f ? 255.0f : value);
    return static_cast<uint8_t>(std::floor(value + 0.5f));
}

} // namespace

std::array<float, 3> photographicNeutralSrgb(
    const std::array<float, 3>& linearRgb, const DisplayTransformOptions& options) {
    validateOptions(options);
    float linear[3];
    const float knee = 0.76f - 0.16f * options.highlightShoulder;
    toneMapLinear(linearRgb[0], linearRgb[1], linearRgb[2], options.exposureGain, knee, linear);
    return {srgbOetf(linear[0]), srgbOetf(linear[1]), srgbOetf(linear[2])};
}

void encodeDisplaySrgb8(
    const float* linearRgb, int width, int height, const DisplayTransformOptions& options,
    uint8_t* destinationRgb8) {
    validateOptions(options);
    if (width <= 0 || height <= 0) throw std::invalid_argument("Display output dimensions must be positive.");
    if (!linearRgb || !destinationRgb8) throw std::invalid_argument("Display output buffers must not be null.");

    const float knee = 0.76f - 0.16f * options.highlightShoulder;
    const float* table = oetfTable();
    [[maybe_unused]] const int workers = rawWorkers(size_t(width) * height);
    #pragma omp parallel for schedule(dynamic, 16) num_threads(workers) if(workers > 1)
    for (int y = 0; y < height; ++y) {
        const float* row = linearRgb + size_t(y) * width * 3;
        uint8_t* out = destinationRgb8 + size_t(y) * width * 3;
        const uint32_t rowBase = uint32_t(y) * 0x05491333u;
        for (int x = 0; x < width; ++x) {
            float linear[3];
            toneMapLinear(row[x * 3], row[x * 3 + 1], row[x * 3 + 2], options.exposureGain, knee, linear);
            const uint32_t pixelBase = uint32_t(x) * 0x1f123bb5u + rowBase;
            for (uint32_t channel = 0; channel < 3; ++channel) {
                const float encoded = srgbOetfFast(linear[channel], table);
                out[x * 3 + int(channel)] = quantize(encoded, options.dither, pixelBase, channel);
            }
        }
    }
}

} // namespace flash::rawpipeline
