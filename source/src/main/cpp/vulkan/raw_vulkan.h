#pragma once

#include "../chroma_denoise.h"
#include "../display_transform.h"
#include "../raw_develop.h"

namespace flash::rawpipeline {

std::array<DevelopedFrame, 2> developRawPairVulkan(
    const RawPlane& reference, const RawPlane& highlight, const BayerRaster& raster, RawDemosaic demosaic,
    bool gpuDemosaic
);

enum class SingleVulkanOutput { Bayer, CpuRcd, GpuRcd };

SingleBayerVulkan developSingleVulkan(const RawPlane& raw, const BayerRaster& raster,
    const std::array<float, 3>& whiteBalance, bool highlights, SingleVulkanOutput output, SingleDevelopTimings& timings);

// GPU port of denoiseChroma. Throws std::runtime_error when the shared Vulkan context is
// unavailable or the device cannot host the pipeline; the caller may fall back to the CPU path.
// The final pass also applies the RGB-domain lens shading and the linear colour matrix.
// Returns false (without touching rgb) when the inputs are not denoisable, matching denoiseChroma.
bool denoiseChromaVulkan(std::vector<float>& rgb, int width, int height,
    const std::array<float, 3>& whiteBalance, const ChromaNoiseModel& noise,
    const BayerRaster& raster, const ShadingGrid& shading, const std::array<float, 9>& matrix);

// GPU display encoding: scene-linear sRGB Float32 -> sRGB 8-bit RGB, mirroring
// encodeDisplaySrgb8 in display_transform.cpp. Returns false when the device cannot host
// the pipeline or the inputs are invalid, so the caller can keep its CPU path.
bool encodeDisplaySrgb8Vulkan(const std::vector<float>& linearRgb, int width, int height,
    const DisplayTransformOptions& options, uint8_t* destinationRgb8);

} // namespace flash::rawpipeline
