#pragma once

#include "chroma_denoise.h"
#include "raw_develop.h"

namespace flash::rawpipeline {

struct SingleFrameTimings {
    SingleDevelopTimings development;
    double denoiseMs = 0;
    double colorMs = 0;
};

SingleDevelopedFrame processSingleFrame(
    const RawPlane& raw, const BayerRaster& raster, const std::array<float, 3>& whiteBalance,
    const std::array<float, 9>& matrix, const ChromaNoiseModel& noise, RawDevelopmentBackend backend,
    bool highlights, SingleFrameTimings& timings
);

} // namespace flash::rawpipeline
