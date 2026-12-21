#pragma once

#include <array>
#include <vector>

namespace flash::rawpipeline {

// Green-channel sensor noise model in the normalised RAW domain:
// variance = a * signal + b, where signal = (code - black) / (white - black).
struct ChromaNoiseModel {
    float a = 0.0f;
    float b = 0.0f;

    bool valid() const { return a > 0.0f && b >= 0.0f; }
};

// Chroma-only denoise ported from rawr's ChromaDenoise (adityawarmanfw/rawr, GPL-3.0-only; see
// THIRD_PARTY_LICENSES.md). Input is demosaiced, camera-linear, pre-white-balance, pre-lens-shading
// float RGB in the normalised RAW domain. Luma is left untouched. whiteBalance is the frame's white
// balance gains; only the luma weighting of the colour ratios uses it (a uniform gain cancels).
void denoiseChroma(
    std::vector<float>& rgb, int width, int height, const std::array<float, 3>& whiteBalance,
    const ChromaNoiseModel& noise
);

} // namespace flash::rawpipeline
