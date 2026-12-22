// Statistical exposure meter: geometric-mean luminance to middle grey with
// highlight headroom caps. The baseline/guard idea follows RawLens'
// AdaptiveDevelopmentExposure; the implementation is independent and does not
// include its learned scene exposure model.
#include "exposure_meter.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <stdexcept>
#include <vector>

namespace flash::rawpipeline {
namespace {

constexpr size_t kMaxSamples = 65536;
constexpr size_t kMinSamples = 64;
// RawLens clamps each log sample at 2^-14 before averaging.
constexpr double kLogFloor = 6.103515625e-5;
constexpr double kLn2 = 0.6931471805599453;

double log2(double value) {
    return std::log(value) / kLn2;
}

void validateOptions(const ExposureMeterOptions& options) {
    if (!std::isfinite(options.middleGreyTarget) || options.middleGreyTarget <= 0.0f) {
        throw std::invalid_argument("Exposure middle grey target must be finite and positive.");
    }
    if (!std::isfinite(options.highlightHeadroomEv) || options.highlightHeadroomEv <= 0.0f) {
        throw std::invalid_argument("Exposure highlight headroom EV must be finite and positive.");
    }
    if (!std::isfinite(options.highlightSoftHeadroomEv) || options.highlightSoftHeadroomEv <= 0.0f) {
        throw std::invalid_argument("Exposure soft highlight headroom EV must be finite and positive.");
    }
    if (!std::isfinite(options.biasEv)) {
        throw std::invalid_argument("Exposure bias EV must be finite.");
    }
    if (!std::isfinite(options.maxLiftEv) || options.maxLiftEv < 0.0f ||
        !std::isfinite(options.maxDarkenEv) || options.maxDarkenEv < 0.0f) {
        throw std::invalid_argument("Exposure EV limits must be finite and non-negative.");
    }
}

float percentile(const std::vector<float>& sorted, double fraction) {
    const double position = (double(sorted.size() - 1)) * fraction;
    const size_t index = position <= 0.0 ? 0 : size_t(position);
    return sorted[std::min(index, sorted.size() - 1)];
}

} // namespace

ExposureMeterResult meterExposure(
    const float* linearRgb, int width, int height, const ExposureMeterOptions& options) {
    validateOptions(options);
    if (width <= 0 || height <= 0) {
        throw std::invalid_argument("Exposure metering dimensions must be positive.");
    }
    if (!linearRgb) throw std::invalid_argument("Exposure metering source must not be null.");

    const size_t pixels = size_t(width) * size_t(height);
    const size_t stride = std::max<size_t>(1, (pixels + kMaxSamples - 1) / kMaxSamples);
    std::vector<float> peaks;
    peaks.reserve(std::min(pixels, kMaxSamples));
    double logSum = 0.0;
    size_t count = 0;

    for (size_t index = 0; index < pixels; index += stride) {
        const float* pixel = linearRgb + index * 3;
        const float red = pixel[0];
        const float green = pixel[1];
        const float blue = pixel[2];
        if (!std::isfinite(red) || !std::isfinite(green) || !std::isfinite(blue)) continue;
        const double luma = 0.2126 * red + 0.7152 * green + 0.0722 * blue;
        logSum += std::log(std::max(luma, kLogFloor));
        peaks.push_back(std::max(0.0f, std::max(red, std::max(green, blue))));
        ++count;
    }

    ExposureMeterResult result;
    result.sampleCount = int(count);
    if (count < kMinSamples) return result;

    const double logAverage = std::exp(logSum / double(count));
    result.logAverageLuminance = float(logAverage);
    const double baselineEv = log2(double(options.middleGreyTarget) / logAverage);
    result.baselineEv = float(baselineEv);

    std::sort(peaks.begin(), peaks.end());
    const double p95 = percentile(peaks, 0.95);
    const double p995 = percentile(peaks, 0.995);
    result.highlightP95 = float(p95);
    result.highlightP995 = float(p995);

    const double middleGrey = log2(double(options.middleGreyTarget));
    double meterEv = baselineEv;
    if (p95 > 0.0) {
        const double softCap = middleGrey + double(options.highlightSoftHeadroomEv) - log2(p95);
        // Guards only limit brightening: an already-bright highlight must not
        // darken the rest of the frame (protects shadow/midtone SSS detail).
        meterEv = std::min(meterEv, std::max(0.0, softCap));
    }
    if (p995 > 0.0) {
        const double hardCap = middleGrey + double(options.highlightHeadroomEv) - log2(p995);
        meterEv = std::min(meterEv, std::max(0.0, hardCap));
    }
    meterEv = std::min(meterEv, double(options.maxLiftEv));
    meterEv = std::max(meterEv, -double(options.maxDarkenEv));
    result.meterEv = float(meterEv);

    const double correctionEv = meterEv + double(options.biasEv);
    const double gain = std::exp2(correctionEv);
    if (!std::isfinite(correctionEv) || !std::isfinite(gain)) {
        throw std::invalid_argument("Exposure correction EV or gain must be finite.");
    }
    result.correctionEv = float(correctionEv);
    result.exposureGain = float(gain);
    return result;
}

} // namespace flash::rawpipeline
