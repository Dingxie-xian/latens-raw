#include "single_frame.h"

#include "raw_parallel.h"
#include "linear_color.h"
#include "raw_trace.h"
#include "vulkan/raw_vulkan.h"

#include <new>
#include <stdexcept>

#if defined(__ANDROID__)
#include <android/log.h>
#endif

namespace flash::rawpipeline {
namespace {

void logGpuFallback(const char* message) {
#if defined(__ANDROID__)
    __android_log_print(ANDROID_LOG_WARN, "FlashRawPipeline", "GPU chroma denoise failed, using CPU: %s", message);
#else
    (void)message;
#endif
}

} // namespace

SingleDevelopedFrame processSingleFrame(
    const RawPlane& raw, const BayerRaster& raster, const std::array<float, 3>& whiteBalance,
    const std::array<float, 9>& matrix, const ChromaNoiseModel& noise, RawDevelopmentBackend backend,
    bool highlights, SingleFrameTimings& timings
) {
    auto developed = developSingleRaw(raw, raster, whiteBalance, backend, highlights, timings.development);
    bool gpuColourDone = false;
    {
        TraceSection trace("Flash chroma denoise");
        const auto started = PipelineClock::now();
        if (developed.backend != RawDevelopmentBackend::Cpu) {
            try {
                gpuColourDone = denoiseChromaVulkan(developed.rgb, raster.width, raster.height, whiteBalance,
                                                    noise, raster, raw.shading, matrix);
            } catch (const std::runtime_error& error) {
                // The Vulkan context was created for development; an unsupported device still
                // falls back to the CPU port instead of failing the frame.
                logGpuFallback(error.what());
                denoiseChroma(developed.rgb, raster.width, raster.height, whiteBalance, noise);
            } catch (const std::bad_alloc&) {
                logGpuFallback("out of memory");
                denoiseChroma(developed.rgb, raster.width, raster.height, whiteBalance, noise);
            }
        } else {
            denoiseChroma(developed.rgb, raster.width, raster.height, whiteBalance, noise);
        }
        timings.denoiseMs = elapsedMs(started);
    }
    if (!gpuColourDone) {
        {
            // Lens shading follows denoising so the noise model sees unshaded sensor values.
            TraceSection trace("Flash lens shading");
            const auto started = PipelineClock::now();
            applyRgbShading(developed.rgb, raster, raw.shading);
            timings.development.shadingMs = elapsedMs(started);
        }
        {
            TraceSection trace("Flash linear color transform");
            const auto started = PipelineClock::now();
            const size_t samples = developed.rgb.size();
            [[maybe_unused]] const int workers = rawWorkers(samples / 3);
            #pragma omp parallel for schedule(static) num_threads(workers) if(workers > 1)
            for (size_t i = 0; i < samples; i += 3) {
                transformLinearRgb(developed.rgb.data() + i, matrix);
            }
            timings.colorMs = elapsedMs(started);
        }
    } else {
        // The GPU final pass applied lens shading and the colour matrix inside denoiseMs.
        timings.development.shadingMs = 0;
        timings.colorMs = 0;
    }
    return developed;
}

} // namespace flash::rawpipeline
