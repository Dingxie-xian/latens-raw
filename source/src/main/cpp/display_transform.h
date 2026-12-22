#pragma once

#include <array>
#include <cstdint>

namespace flash::rawpipeline {

// Scene-linear sRGB -> sRGB 8-bit display encoding, adapted from RawLens'
// "Basic" / Photographic neutral mapper (agx_srgb8.glsl basic_encoded):
// Khronos PBR Neutral highlight compression without the PBR shadow offset.
struct DisplayTransformOptions {
    // Linear exposure gain applied before the highlight shoulder. Finite, >= 0.
    float exposureGain = 1.0f;
    // RawLens u_highlight_shoulder in [0, 1]; knee = 0.76 - 0.16 * shoulder.
    // RawLens' default is 1 (knee 0.60); 0 gives the Khronos PBR Neutral knee 0.76.
    float highlightShoulder = 1.0f;
    // Add the RawLens +/-0.5 LSB hash dither before 8-bit quantization.
    bool dither = true;
};

// One scene-linear sRGB pixel -> sRGB-encoded values in [0, 1]. The dither flag
// is not used here; it applies to encodeDisplaySrgb8's 8-bit quantization.
std::array<float, 3> photographicNeutralSrgb(
    const std::array<float, 3>& linearRgb, const DisplayTransformOptions& options);

// Interleaved row-major scene-linear RGB Float32 (width * height * 3 samples) ->
// interleaved row-major 8-bit sRGB RGB (width * height * 3 bytes). The source
// keeps negative and above-one values; they are mapped by the display transform.
void encodeDisplaySrgb8(
    const float* linearRgb, int width, int height, const DisplayTransformOptions& options,
    uint8_t* destinationRgb8);

} // namespace flash::rawpipeline
