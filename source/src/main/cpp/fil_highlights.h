// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "raw_develop.h"

namespace flash::rawpipeline {

// The input and output mosaic use white-balanced CFA values, before lens shading.
// Reconstruction weight ramps from 0 at 0.95 * clip to 1 at clip; at or above
// clip the result matches the original opposed reconstruction.
void reconstructFilHighlights(float* bayer, const BayerRaster& raster,
                              const std::array<float, 3>& clip);

} // namespace flash::rawpipeline
