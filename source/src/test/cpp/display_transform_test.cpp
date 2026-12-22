#include "display_transform.h"

#include <cmath>
#include <cstdint>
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

float oetf(float linear) {
    return linear <= 0.0031308f ? 12.92f * linear
                                : 1.055f * std::pow(linear, 1.0f / 2.4f) - 0.055f;
}

uint8_t quantize(float linear) {
    const float encoded = oetf(linear);
    return static_cast<uint8_t>(std::floor(encoded * 255.0f + 0.5f));
}

} // namespace

int main() {
    const DisplayTransformOptions base{1.0f, 1.0f, false};

    // Below the default knee (0.60), every channel passes through unchanged.
    {
        const auto out = photographicNeutralSrgb({0.5f, 0.25f, 0.1f}, base);
        expectNear(out[0], oetf(0.5f), 1e-6f, "mid-tone red is unchanged");
        expectNear(out[1], oetf(0.25f), 1e-6f, "mid-tone green is unchanged");
        expectNear(out[2], oetf(0.1f), 1e-6f, "mid-tone blue is unchanged");
    }

    // The shoulder strength moves the knee from 0.76 to 0.60.
    {
        const DisplayTransformOptions softKnee{1.0f, 0.0f, false};
        const auto shallow = photographicNeutralSrgb({0.75f, 0.3f, 0.1f}, softKnee);
        expectNear(shallow[0], oetf(0.75f), 1e-6f, "shoulder 0 knee 0.76 keeps 0.75 unchanged");
        expectNear(shallow[1], oetf(0.3f), 1e-6f, "shoulder 0 leaves 0.3 unchanged");
        const auto defaultShoulder = photographicNeutralSrgb({0.75f, 0.3f, 0.1f}, base);
        expect(defaultShoulder[0] < shallow[0] - 1e-4f, "shoulder 1 compresses 0.75");
        // Far over the knee RawLens' path-to-white mixes every channel towards the
        // mapped peak; the lower channels end up brighter than they started.
        const auto desaturated = photographicNeutralSrgb({4.0f, 0.3f, 0.1f}, base);
        expect(desaturated[1] > oetf(0.3f), "path-to-white lifts the other channels of a bright pixel");
        expect(desaturated[1] < desaturated[0], "over the knee channels stay below the peak");
        const auto belowKnee = photographicNeutralSrgb({0.59f, 0.3f, 0.1f}, base);
        expectNear(belowKnee[1], oetf(0.3f), 1e-6f, "pixels under the knee are untouched");
    }

    // Continuity at the knee and monotonicity through the shoulder.
    {
        const auto before = photographicNeutralSrgb({0.6f, 0.2f, 0.1f}, base);
        const auto after = photographicNeutralSrgb({0.6001f, 0.2f, 0.1f}, base);
        expectNear(before[0], after[0], 1e-3f, "compression is continuous at the knee");
        float previous = -1.0f;
        for (const float peak : {0.6f, 0.8f, 1.0f, 2.0f, 8.0f, 64.0f}) {
            const auto out = photographicNeutralSrgb({peak, 0.0f, 0.0f}, base);
            expect(out[0] > previous, "peak channel increases monotonically");
            previous = out[0];
        }
    }

    // Very bright values approach white instead of clipping a saturated hue.
    {
        const auto out = photographicNeutralSrgb({1.0e6f, 5.0e5f, 2.5e5f}, base);
        expectNear(out[0], 1.0f, 1e-5f, "extreme red maps to white");
        expectNear(out[1], 1.0f, 1e-5f, "extreme green maps to white");
        expectNear(out[2], 1.0f, 1e-5f, "extreme blue maps to white");
    }

    // Negative values become black; NaN and infinity cannot leak into the output.
    {
        const auto negative = photographicNeutralSrgb({-1.0f, 0.0f, 0.0f}, base);
        expectNear(negative[0], 0.0f, 0.0f, "negative values clamp to black");
        const auto nan = photographicNeutralSrgb(
            {std::numeric_limits<float>::quiet_NaN(), 0.5f, 0.1f}, base);
        expectNear(nan[0], 0.0f, 0.0f, "NaN becomes black");
        expectNear(nan[1], oetf(0.5f), 1e-6f, "other channels survive a NaN neighbour");
        const auto inf = photographicNeutralSrgb(
            {std::numeric_limits<float>::infinity(), 0.5f, 0.1f}, base);
        expect(inf[0] > 0.99f, "positive infinity saturates towards white");
    }

    // Exposure gain scales scene values before the same transform.
    {
        const DisplayTransformOptions gain{2.0f, 1.0f, false};
        const auto out = photographicNeutralSrgb({0.2f, 0.1f, 0.05f}, gain);
        expectNear(out[0], oetf(0.4f), 1e-6f, "exposure gain scales linear values");
        expectNear(out[1], oetf(0.2f), 1e-6f, "exposure gain scales green");
    }

    // 8-bit quantization without dither equals rounding the encoded float value.
    {
        const std::vector<float> image{0.0f, 0.25f, 0.5f, 2.0f, -1.0f, 0.25f};
        std::vector<uint8_t> out(6);
        encodeDisplaySrgb8(image.data(), 2, 1, base, out.data());
        expect(out[0] == 0 && out[1] == quantize(0.25f) && out[2] == quantize(0.5f),
               "pixel under the knee quantizes like the sRGB OETF");
        const auto compressed = photographicNeutralSrgb({2.0f, -1.0f, 0.25f}, base);
        expect(out[3] == static_cast<uint8_t>(std::floor(compressed[0] * 255.0f + 0.5f)) &&
                   out[4] == static_cast<uint8_t>(std::floor(compressed[1] * 255.0f + 0.5f)) &&
                   out[5] == static_cast<uint8_t>(std::floor(compressed[2] * 255.0f + 0.5f)),
               "single-pixel and raster paths agree");
    }

    // Dither is deterministic, bounded to +/-1 code, and does not bias the mean.
    {
        constexpr int width = 1024;
        std::vector<float> image(size_t(width) * 3);
        for (int x = 0; x < width; ++x) {
            image[size_t(x) * 3] = image[size_t(x) * 3 + 1] = image[size_t(x) * 3 + 2] = 0.5f;
        }
        std::vector<uint8_t> first(size_t(width) * 3), second(first.size());
        const DisplayTransformOptions dither{1.0f, 1.0f, true};
        encodeDisplaySrgb8(image.data(), width, 1, dither, first.data());
        encodeDisplaySrgb8(image.data(), width, 1, dither, second.data());
        expect(first == second, "dither output is deterministic");
        const uint8_t plain = quantize(0.5f);
        int changed = 0;
        long sum = 0;
        for (int x = 0; x < width; ++x) {
            for (int channel = 0; channel < 3; ++channel) {
                const int code = first[size_t(x) * 3 + channel];
                expect(std::abs(code - int(plain)) <= 1, "dither changes a code by at most one");
                if (code != plain) ++changed;
                sum += code;
            }
        }
        expect(changed > 0, "dither varies near quantization boundaries");
        expectNear(float(sum) / float(width * 3), oetf(0.5f) * 255.0f, 0.25f,
                   "dither preserves the mean level");
    }

    // Invalid options and buffers fail fast.
    {
        expect(throwsInvalid([&] {
            photographicNeutralSrgb({0.5f, 0.5f, 0.5f}, {-1.0f, 1.0f, false});
        }), "negative exposure gain is rejected");
        expect(throwsInvalid([&] {
            photographicNeutralSrgb({0.5f, 0.5f, 0.5f}, {std::numeric_limits<float>::quiet_NaN(), 1.0f, false});
        }), "NaN exposure gain is rejected");
        expect(throwsInvalid([&] {
            photographicNeutralSrgb({0.5f, 0.5f, 0.5f}, {1.0f, 1.5f, false});
        }), "out-of-range highlight shoulder is rejected");
        expect(throwsInvalid([&] {
            photographicNeutralSrgb({0.5f, 0.5f, 0.5f}, {1.0f, std::numeric_limits<float>::infinity(), false});
        }), "infinite highlight shoulder is rejected");
        const float pixel[3]{0.5f, 0.5f, 0.5f};
        uint8_t out[3];
        expect(throwsInvalid([&] { encodeDisplaySrgb8(pixel, 0, 1, base, out); }),
               "zero width is rejected");
        expect(throwsInvalid([&] { encodeDisplaySrgb8(nullptr, 1, 1, base, out); }),
               "null input is rejected");
        expect(throwsInvalid([&] { encodeDisplaySrgb8(pixel, 1, 1, base, nullptr); }),
               "null output is rejected");
    }

    if (failures != 0) {
        std::fprintf(stderr, "%d display transform check(s) failed\n", failures);
        return 1;
    }
    std::printf("display transform tests passed\n");
    return 0;
}
