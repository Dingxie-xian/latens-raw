#pragma once

namespace flash::rawpipeline {

// Scene-referred display exposure meter, inspired by RawLens' adaptive exposure
// baseline ("geometric mean to middle grey") and its highlight headroom guards.
// It only returns one global linear gain; no local tone curve or enhancement.
struct ExposureMeterOptions {
    // Scene-linear level middle grey should land on (RawLens baseline uses 0.18).
    float middleGreyTarget = 0.18f;
    // Hard cap: the p99.5 peak (max RGB channel) after gain stays within this
    // many stops above middle grey. RawLens' absolute 1.0 guard assumes its
    // normalized RAW white; our linear sRGB keeps highlight headroom above 1.0,
    // so the cap is relative to middle grey. 7.5 EV = p99.5 peak <= 0.18 * 181.
    float highlightHeadroomEv = 7.5f;
    // Soft cap: the p95 peak after gain stays within this many stops above
    // middle grey. 5.5 EV = p95 peak <= 0.18 * 45.3.
    float highlightSoftHeadroomEv = 5.5f;
    // User exposure compensation in stops, added after metering.
    float biasEv = 0.0f;
    // Largest brightening the automatic meter may add (stops).
    float maxLiftEv = 4.0f;
    // Largest darkening the automatic meter may apply (stops).
    float maxDarkenEv = 4.0f;
};

struct ExposureMeterResult {
    // Linear gain for DisplayTransformOptions.exposureGain (2^correctionEv).
    float exposureGain = 1.0f;
    // log2(exposureGain): meterEv + biasEv.
    float correctionEv = 0.0f;
    // Final automatic meter EV before biasEv, including guard caps and clamps.
    float meterEv = 0.0f;
    // Scene geometric-mean luminance -> middle grey EV before guards and clamps.
    float baselineEv = 0.0f;
    // Geometric mean of the sampled scene-linear luminance.
    float logAverageLuminance = 0.0f;
    // Peak channel percentiles of the samples, before gain.
    float highlightP95 = 0.0f;
    float highlightP995 = 0.0f;
    int sampleCount = 0;
};

// Analyze interleaved scene-linear RGB Float32 (sensor orientation, luma in
// linear sRGB Rec.709 weights). Fewer than 64 valid samples returns gain 1.
// Headroom guards only cap brightening; a small blown highlight does not make
// the meter darken the whole frame. Throws std::invalid_argument on bad input.
ExposureMeterResult meterExposure(
    const float* linearRgb, int width, int height, const ExposureMeterOptions& options = {});

} // namespace flash::rawpipeline
