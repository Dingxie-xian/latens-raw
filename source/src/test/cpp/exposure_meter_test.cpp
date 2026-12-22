#include "exposure_meter.h"

#include <cmath>
#include <cstdio>
#include <functional>
#include <limits>
#include <stdexcept>
#include <vector>

using namespace flash::rawpipeline;

namespace {

int failures = 0;

void expect(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++failures;
    }
}

void expectNear(float actual, float expected, float tolerance, const char* message) {
    if (!(std::fabs(actual - expected) <= tolerance)) {
        std::fprintf(stderr, "FAIL: %s (got %.8f, want %.8f)\n", message, actual, expected);
        ++failures;
    }
}

bool throwsInvalid(const std::function<void()>& action) {
    try {
        action();
    } catch (const std::invalid_argument&) {
        return true;
    }
    return false;
}

std::vector<float> uniform(float level, int width, int height) {
    return std::vector<float>(size_t(width) * height * 3, level);
}

} // namespace

int main() {
    // Uniform middle grey needs no correction and reports the sample statistics.
    {
        const auto image = uniform(0.18f, 128, 128);
        const auto result = meterExposure(image.data(), 128, 128);
        expect(result.sampleCount == 128 * 128, "small images use every pixel");
        expectNear(result.baselineEv, 0.0f, 1e-5f, "0.18 grey has zero baseline EV");
        expectNear(result.meterEv, 0.0f, 1e-5f, "0.18 grey has zero meter EV");
        expectNear(result.correctionEv, 0.0f, 1e-5f, "0.18 grey has zero correction EV");
        expectNear(result.exposureGain, 1.0f, 1e-5f, "0.18 grey keeps gain 1");
        expectNear(result.logAverageLuminance, 0.18f, 1e-5f, "geometric mean matches the grey");
        expectNear(result.highlightP95, 0.18f, 1e-5f, "uniform p95 peak matches grey");
        expectNear(result.highlightP995, 0.18f, 1e-5f, "uniform p99.5 peak matches grey");
    }

    // Dark and bright uniform frames move by whole stops to middle grey.
    {
        const auto dark = uniform(0.045f, 64, 64);
        const auto darkResult = meterExposure(dark.data(), 64, 64);
        expectNear(darkResult.correctionEv, 2.0f, 1e-4f, "dark grey lifts by +2 EV");
        expectNear(darkResult.exposureGain, 4.0f, 1e-4f, "dark grey gain is 4");

        const auto bright = uniform(0.72f, 64, 64);
        const auto brightResult = meterExposure(bright.data(), 64, 64);
        expectNear(brightResult.correctionEv, -2.0f, 1e-4f, "bright grey darkens by -2 EV");
        expectNear(brightResult.exposureGain, 0.25f, 1e-4f, "bright grey gain is 1/4");
    }

    // Automatic lift and darkening are clamped by the EV limits.
    {
        const auto veryDark = uniform(0.0045f, 64, 64);
        const auto darkResult = meterExposure(veryDark.data(), 64, 64);
        expectNear(darkResult.correctionEv, 4.0f, 1e-5f, "lift clamps at maxLiftEv");
        expectNear(darkResult.exposureGain, 16.0f, 1e-4f, "clamped lift gain is 16");

        const auto veryBright = uniform(3.0f, 64, 64);
        const auto brightResult = meterExposure(veryBright.data(), 64, 64);
        expectNear(brightResult.correctionEv, -4.0f, 1e-5f, "darken clamps at -maxDarkenEv");
        expectNear(brightResult.exposureGain, 0.0625f, 1e-6f, "clamped darken gain is 1/16");
    }

    // A broad bright area caps brightening at the soft headroom guard.
    {
        constexpr int width = 100;
        constexpr int height = 100;
        std::vector<float> image(size_t(width) * height * 3);
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                const float level = y >= 90 ? 4.0f : 0.05f; // 10% bright region
                const size_t i = (size_t(y) * width + x) * 3;
                image[i] = image[i + 1] = image[i + 2] = level;
            }
        }
        const auto result = meterExposure(image.data(), width, height);
        const float expectedSoft = 5.5f + std::log2(0.18f / 4.0f);
        const float expectedHard = 7.5f + std::log2(0.18f / 4.0f);
        expect(result.baselineEv > 1.2f, "dark background would otherwise be brightened");
        expectNear(result.highlightP95, 4.0f, 1e-6f, "p95 sees the broad bright area");
        expectNear(result.highlightP995, 4.0f, 1e-6f, "p99.5 sees the broad bright area");
        expectNear(result.meterEv, expectedSoft, 1e-4f, "soft headroom caps the lift");
        expectNear(result.exposureGain, std::exp2(expectedSoft), 1e-4f, "soft-capped gain matches");
        expect(result.meterEv < expectedHard, "soft cap is the tighter limit here");
    }

    // A small extreme patch hits the hard guard, which stops the lift at 0 EV.
    {
        constexpr int width = 100;
        constexpr int height = 100;
        std::vector<float> image(size_t(width) * height * 3);
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                const float level = (y == 0 && x < 100) ? 100.0f : 0.05f; // 1% extreme spots
                const size_t i = (size_t(y) * width + x) * 3;
                image[i] = image[i + 1] = image[i + 2] = level;
            }
        }
        const auto result = meterExposure(image.data(), width, height);
        expectNear(result.highlightP95, 0.05f, 1e-6f, "p95 does not see a 1% patch");
        expectNear(result.highlightP995, 100.0f, 1e-6f, "p99.5 sees a 1% patch");
        expect(result.baselineEv > 1.5f, "dark scene asks for a lift");
        expectNear(result.meterEv, 0.0f, 1e-5f, "hard guard stops the lift at 0 EV");
        expectNear(result.exposureGain, 1.0f, 1e-5f, "a small bright patch does not darken the frame");
    }

    // The hard guard leaves a positive but reduced lift when the tail is above
    // the middle-grey headroom budget.
    {
        constexpr int width = 100;
        constexpr int height = 100;
        std::vector<float> image(size_t(width) * height * 3);
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                const float level = (y == 0 && x < 100) ? 20.0f : 0.05f; // 1% bright spots
                const size_t i = (size_t(y) * width + x) * 3;
                image[i] = image[i + 1] = image[i + 2] = level;
            }
        }
        const auto result = meterExposure(image.data(), width, height);
        const float expectedHard = 7.5f + std::log2(0.18f / 20.0f);
        expect(result.baselineEv > expectedHard, "baseline would lift past the hard budget");
        expectNear(result.meterEv, expectedHard, 1e-4f, "hard headroom caps the lift");
        expectNear(result.exposureGain, std::exp2(expectedHard), 1e-4f, "hard-capped gain matches");
        expect(result.meterEv > 0.0f, "hard guard keeps a positive lift");
    }

    // User exposure compensation is applied after the automatic meter.
    {
        const auto image = uniform(0.18f, 64, 64);
        const ExposureMeterOptions options{0.18f, 7.5f, 5.5f, 1.5f, 4.0f, 4.0f};
        const auto result = meterExposure(image.data(), 64, 64, options);
        expectNear(result.meterEv, 0.0f, 1e-5f, "bias leaves the automatic meter EV alone");
        expectNear(result.correctionEv, 1.5f, 1e-5f, "bias adds stops to the correction");
        expectNear(result.exposureGain, std::exp2(1.5f), 1e-4f, "bias scales the gain");
    }

    // Large images sample at most 65536 pixels.
    {
        const auto image = uniform(0.18f, 1024, 1024);
        const auto result = meterExposure(image.data(), 1024, 1024);
        expect(result.sampleCount == 65536, "large images stop at 65536 samples");
        expectNear(result.correctionEv, 0.0f, 1e-5f, "sampled grey still meters to 0 EV");
    }

    // Non-finite pixels are skipped instead of poisoning the statistics.
    {
        constexpr int width = 64;
        constexpr int height = 64;
        auto image = uniform(0.18f, width, height);
        for (size_t i = 0; i < 1024; ++i) {
            image[i * 3] = std::numeric_limits<float>::quiet_NaN();
            image[i * 3 + 1] = std::numeric_limits<float>::infinity();
            image[i * 3 + 2] = -std::numeric_limits<float>::infinity();
        }
        const auto result = meterExposure(image.data(), width, height);
        expect(result.sampleCount == width * height - 1024, "non-finite pixels are skipped");
        expectNear(result.correctionEv, 0.0f, 1e-5f, "valid grey pixels still meter to 0 EV");

        auto allNaN = uniform(std::numeric_limits<float>::quiet_NaN(), width, height);
        const auto empty = meterExposure(allNaN.data(), width, height);
        expect(empty.sampleCount == 0, "all non-finite image has no samples");
        expectNear(empty.exposureGain, 1.0f, 0.0f, "no samples falls back to gain 1");
    }

    // Negative scene values are clamped at the log floor, not NaN.
    {
        const auto negative = uniform(-1.0f, 64, 64);
        const auto result = meterExposure(negative.data(), 64, 64);
        expectNear(result.correctionEv, 4.0f, 1e-5f, "all-negative frame clamps at maxLiftEv");
        expect(result.exposureGain > 1.0f, "negative frame produces a finite positive gain");
    }

    // Fewer than 64 samples returns an identity gain.
    {
        const float pixel[3]{0.18f, 0.18f, 0.18f};
        const auto result = meterExposure(pixel, 1, 1);
        expect(result.sampleCount == 1, "tiny image reports its one sample");
        expectNear(result.exposureGain, 1.0f, 0.0f, "tiny image keeps gain 1");
        expectNear(result.correctionEv, 0.0f, 0.0f, "tiny image keeps 0 EV");
    }

    // Invalid options and buffers fail fast.
    {
        const auto image = uniform(0.18f, 64, 64);
        expect(throwsInvalid([&] {
            meterExposure(image.data(), 64, 64, {0.0f, 7.5f, 5.5f, 0.0f, 4.0f, 4.0f});
        }), "zero middle grey target is rejected");
        expect(throwsInvalid([&] {
            meterExposure(image.data(), 64, 64,
                          {0.18f, std::numeric_limits<float>::quiet_NaN(), 5.5f, 0.0f, 4.0f, 4.0f});
        }), "NaN highlight headroom EV is rejected");
        expect(throwsInvalid([&] {
            meterExposure(image.data(), 64, 64, {0.18f, 7.5f, -0.1f, 0.0f, 4.0f, 4.0f});
        }), "negative soft headroom EV is rejected");
        expect(throwsInvalid([&] {
            meterExposure(image.data(), 64, 64,
                          {0.18f, 7.5f, 5.5f, std::numeric_limits<float>::infinity(), 4.0f, 4.0f});
        }), "infinite bias EV is rejected");
        expect(throwsInvalid([&] {
            meterExposure(image.data(), 64, 64, {0.18f, 7.5f, 5.5f, 0.0f, -1.0f, 4.0f});
        }), "negative max lift is rejected");
        expect(throwsInvalid([&] {
            meterExposure(image.data(), 64, 64, {0.18f, 7.5f, 5.5f, 0.0f, 4.0f, -1.0f});
        }), "negative max darken is rejected");
        expect(throwsInvalid([&] { meterExposure(nullptr, 64, 64); }), "null source is rejected");
        expect(throwsInvalid([&] { meterExposure(image.data(), 0, 64); }), "zero width is rejected");
        expect(throwsInvalid([&] { meterExposure(image.data(), 64, 0); }), "zero height is rejected");
    }

    if (failures != 0) {
        std::fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    std::puts("exposure_meter tests passed");
    return 0;
}
