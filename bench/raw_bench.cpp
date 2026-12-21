#include "chroma_denoise.h"
#include "fil_highlights.h"
#include "raw_trace.h"
#include "single_frame.h"
#include "vulkan/raw_vulkan.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <sys/resource.h>
#include <time.h>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sched.h>
#include <stdexcept>
#include <string>
#include <thread>

using namespace flash::rawpipeline;

struct Fixture {
    std::string name;
    BayerRaster raster{};
    int iso, white;
    std::array<float, 4> black{};
    std::array<float, 3> balance{};
    std::array<float, 9> matrix{};
    ChromaNoiseModel noise{0.0008f, 2.0e-6f};
    ShadingGrid shading;
    std::vector<uint8_t> data;
    int rowStride = 0, pixelStride = 0;

    explicit Fixture(const std::string& directory) : name(directory.substr(directory.find_last_of('/') + 1)) {
        std::ifstream params(directory + "/meta.txt");
        params >> raster.width >> raster.height >> iso >> white;
        for (auto& code : raster.cfa) params >> code;
        for (auto& offset : black) params >> offset;
        for (auto& gain : balance) params >> gain;
        params >> shading.columns >> shading.rows;
        shading.gains.resize(size_t(shading.columns) * shading.rows * 4);
        for (auto& gain : shading.gains) params >> gain;
        for (auto& value : matrix) params >> value;
        if (!params || raster.width < 2 || raster.height < 2) throw std::runtime_error("Invalid fixture " + directory);
        raster.activeWidth = raster.width;
        raster.activeHeight = raster.height;
        for (int site = 0; site < 4; ++site) {
            const int c = raster.cfa[site];
            raster.shadingChannels[site] = c == 0 ? 0 : (c == 2 ? 3 : 1 + (site >> 1));
        }
        rowStride = raster.width * 2;
        pixelStride = 2;
        // Optional crop phase and padded/odd byte-stride extension for adapter checks.
        if (params >> rowStride >> pixelStride >> raster.activeX >> raster.activeY >>
            raster.activeWidth >> raster.activeHeight) {
            for (int site = 0; site < 4; ++site) {
                if (raster.cfa[site] == 1) raster.shadingChannels[site] = 1 + (((site >> 1) + raster.activeY) & 1);
            }
        } else {
            rowStride = raster.width * 2;
            pixelStride = 2;
        }
        data.resize(size_t(raster.height - 1) * rowStride + size_t(raster.width - 1) * pixelStride + 2);
        std::ifstream file(directory + "/frame.raw16", std::ios::binary);
        file.read(reinterpret_cast<char*>(data.data()), data.size());
        if (!file) throw std::runtime_error("Missing fixture RAW " + directory);
    }

    RawPlane plane(bool lsc = true) const {
        return {data.data(), data.size(), rowStride, pixelStride, black, white, lsc ? shading : ShadingGrid{}};
    }
};

constexpr std::array kBackends{RawDevelopmentBackend::Cpu, RawDevelopmentBackend::VulkanRaw, RawDevelopmentBackend::Vulkan};

void writeFloats(const std::string& path, const std::vector<float>& samples) {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(samples.data()), samples.size() * sizeof(float));
    if (!out) throw std::runtime_error("Output write failed " + path);
}

void compare(const std::string& label, const std::vector<float>& first, const std::vector<float>& second) {
    if (first.size() != second.size() || first.empty()) throw std::runtime_error("Output size mismatch " + label);
    double sum = 0;
    float maxError = 0;
    size_t changed = 0;
    size_t overOne = 0;
    for (size_t i = 0; i < first.size(); ++i) {
        if (!std::isfinite(first[i]) || !std::isfinite(second[i])) throw std::runtime_error("Nonfinite output " + label);
        const float error = std::abs(first[i] - second[i]);
        maxError = std::max(maxError, error);
        sum += error;
        changed += error > 1e-5f;
        overOne += first[i] > 1;
    }
    std::cout << label << " values=" << first.size() << " max=" << maxError
              << " mean=" << sum / first.size() << " above_1e-5=" << changed << " above_one=" << overOne << '\n';
}

void parity(const Fixture& fixture, const std::string& directory) {
    const auto plain = fixture.plane(false);
    SingleDevelopTimings times;
    auto gpu = developSingleVulkan(plain, fixture.raster, fixture.balance, true, SingleVulkanOutput::Bayer, times);
    std::vector<float> cpu(gpu.samples.size()), without(gpu.samples.size());
    int clipped = 0;
    for (int y = 0; y < fixture.raster.height; ++y) {
        for (int x = 0; x < fixture.raster.width; ++x) {
            const int site = (y & 1) * 2 + (x & 1);
            const auto* code = plain.samples + size_t(y) * plain.rowStride + size_t(x) * plain.pixelStride;
            const auto at = size_t(y) * fixture.raster.width + x;
            const int value = code[0] | (code[1] << 8);
            clipped += value >= plain.whiteLevel;
            without[at] = std::max(0.0f, (value - plain.blackLevels[site]) / (plain.whiteLevel - plain.blackLevels[site]));
            cpu[at] = without[at] * fixture.balance[fixture.raster.cfa[site]];
        }
    }
    reconstructFilHighlights(cpu.data(), fixture.raster,
                             {0.987f * fixture.balance[0], 0.987f * fixture.balance[1], 0.987f * fixture.balance[2]});
    for (int y = 0; y < fixture.raster.height; ++y) {
        for (int x = 0; x < fixture.raster.width; ++x) {
            cpu[size_t(y) * fixture.raster.width + x] /= fixture.balance[fixture.raster.cfa[(y & 1) * 2 + (x & 1)]];
        }
    }
    if (clipped != gpu.saturatedPhotosites) throw std::runtime_error("Bayer saturation count mismatch");
    auto gpuOff = developSingleVulkan(plain, fixture.raster, fixture.balance, false, SingleVulkanOutput::Bayer, times);
    compare("FIL_OFF " + fixture.name, gpuOff.samples, without);
    compare("FIL_CPU_GPU " + fixture.name, cpu, gpu.samples);
    compare("FIL_ON_OFF " + fixture.name, gpu.samples, gpuOff.samples);
    std::vector<float>().swap(gpuOff.samples);
    std::vector<float>().swap(without);
    std::vector<float>().swap(cpu);
    std::ifstream reference(directory + "/output.fil.bayer", std::ios::binary);
    if (reference) {
        std::vector<float> expected(gpu.samples.size());
        reference.read(reinterpret_cast<char*>(expected.data()), expected.size() * sizeof(float));
        if (!reference) throw std::runtime_error("Truncated reference " + directory);
        compare("FIL_PACKAGE " + fixture.name, gpu.samples, expected);
    }
    std::vector<float>().swap(gpu.samples);

    SingleFrameTimings report;
    const auto plane = fixture.plane(true);
    auto baseline = processSingleFrame(plane, fixture.raster, fixture.balance, fixture.matrix, fixture.noise,
                                       RawDevelopmentBackend::Cpu, true, report);
    for (const auto backend : {RawDevelopmentBackend::VulkanRaw, RawDevelopmentBackend::Vulkan}) {
        auto actual = processSingleFrame(plane, fixture.raster, fixture.balance, fixture.matrix, fixture.noise,
                                         backend, true, report);
        if (baseline.saturatedPhotosites != clipped || actual.saturatedPhotosites != clipped) {
            throw std::runtime_error("RGB saturation count mismatch");
        }
        compare("RGB " + fixture.name + " backend=" + std::to_string(int(backend)), actual.rgb, baseline.rgb);
    }
}

void benchmark(const Fixture& fixture, int runs, int variant, const std::string& dump) {
    const bool highlights = std::getenv("RAW_BENCH_NO_HIGHLIGHTS") == nullptr;
    const auto raw = fixture.plane(std::getenv("RAW_BENCH_NO_SHADING") == nullptr);
    const bool inspect = std::getenv("RAW_BENCH_INSPECT") != nullptr;
    const long restMs = std::getenv("RAW_BENCH_REST_MS") ? std::stol(std::getenv("RAW_BENCH_REST_MS")) : 40;
    const auto cpuTimeMs = [] {
        timespec cpu{};
        clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &cpu);
        return double(cpu.tv_sec) * 1000.0 + double(cpu.tv_nsec) / 1e6;
    };
    std::cout << "scene,run,request,backend,iso,saturated,prepare_ms,highlight_ms,lsc_ms,rcd_ms,transfer_ms,denoise_ms,color_ms,wall_ms,cpu_ms,rss_hwm_kib\n";
    for (int run = 0; run < runs; ++run) {
        const size_t count = variant >= 0 ? 1 : kBackends.size();
        for (size_t slot = 0; slot < count; ++slot) {
            const auto backend = variant >= 0 ? static_cast<RawDevelopmentBackend>(variant) : kBackends[(run + slot) % kBackends.size()];
            SingleFrameTimings elapsed;
            const double cpuStart = cpuTimeMs();
            const auto start = PipelineClock::now();
            auto result = processSingleFrame(raw, fixture.raster, fixture.balance, fixture.matrix, fixture.noise, backend, highlights, elapsed);
            const double wall = elapsedMs(start);
            const double cpu = cpuTimeMs() - cpuStart;
            rusage usage{};
            getrusage(RUSAGE_SELF, &usage);
            const auto& dev = elapsed.development;
            std::cout << fixture.name << ',' << run << ',' << int(backend) << ',' << int(result.backend) << ',' << fixture.iso << ','
                      << result.saturatedPhotosites << ',' << dev.prepareMs << ',' << dev.highlightMs << ',' << dev.shadingMs << ','
                      << dev.demosaicMs << ',' << dev.transferMs << ',' << elapsed.denoiseMs << ',' << elapsed.colorMs << ',' << wall << ',' << cpu << ',' << usage.ru_maxrss << '\n';
            if (!dump.empty() && run + 1 == runs) writeFloats(dump, result.rgb);
            if (inspect && run + 1 == runs) {
                size_t negative = 0, aboveOne = 0, nonfinite = 0;
                float low = std::numeric_limits<float>::infinity();
                float high = -low;
                for (float value : result.rgb) {
                    if (!std::isfinite(value)) {
                        ++nonfinite;
                        continue;
                    }
                    negative += value < 0.0f;
                    aboveOne += value > 1.0f;
                    low = std::min(low, value);
                    high = std::max(high, value);
                }
                std::cerr << "RGB samples=" << result.rgb.size() << " negative=" << negative
                          << " aboveOne=" << aboveOne << " nonfinite=" << nonfinite
                          << " min=" << low << " max=" << high << '\n';
                if (nonfinite) throw std::runtime_error("Nonfinite fixture output");
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(restMs));
        }
    }
}

void checkNumerics() {
    constexpr int width = 67;
    constexpr int height = 19;
    std::vector<float> rgb(size_t(width) * height * 3);
    for (size_t i = 0; i < rgb.size(); ++i) {
        rgb[i] = float((i * 47 + i / 9) % 251) / 120.0f - 0.15f;
    }
    rgb[7 * 3] = 0.0f;
    rgb[8 * 3 + 1] = -0.0f;
    rgb[9 * 3 + 2] = 1.5f;
    rgb[10 * 3] = -0.4f;
    const ChromaNoiseModel noise{0.0008f, 2.0e-6f};
    denoiseChroma(rgb, width, height, {1.0f, 1.0f, 1.0f}, noise);
    int nonfinite = 0;
    for (float value : rgb) nonfinite += !std::isfinite(value);
    if (nonfinite) throw std::runtime_error("Nonfinite denoise output for " + std::to_string(nonfinite) + " samples");
    std::cout << "PASS chroma denoise sanity " << rgb.size() << " FP32 components, all finite.\n";
}

namespace {

// Optional worker-core pinning for timing runs: RAW_BENCH_AFFINITY=3-7 (inclusive CPU range).
void applyAffinityFromEnv() {
    const char* spec = std::getenv("RAW_BENCH_AFFINITY");
    if (!spec || !*spec) return;
    cpu_set_t set;
    CPU_ZERO(&set);
    const char* dash = std::strchr(spec, '-');
    const int first = std::atoi(spec);
    const int last = dash ? std::atoi(dash + 1) : first;
    for (int cpu = first; cpu <= last; ++cpu) CPU_SET(cpu, &set);
    if (sched_setaffinity(0, sizeof(set), &set) != 0) std::perror("sched_setaffinity");
}

} // namespace

int main(int argc, char** argv) {
    applyAffinityFromEnv();
    try {
        if (argc == 2 && std::string(argv[1]) == "numerics") {
            checkNumerics();
            return 0;
        }
        if (argc < 3) throw std::invalid_argument("fil_bench FIXTURE {parity|RUNS} [BACKEND] [RGB OUTPUT]");
        const Fixture fixture(argv[1]);
        std::cout << std::fixed << std::setprecision(9);
        if (std::string(argv[2]) == "parity") {
            parity(fixture, argv[1]);
        } else {
            benchmark(fixture, std::stoi(argv[2]), argc >= 4 ? std::stoi(argv[3]) : -1, argc >= 5 ? argv[4] : "");
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
