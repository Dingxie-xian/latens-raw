#pragma once

#include "../chroma_denoise.h"
#include "../raw_develop.h"
#include "vulkan_compute.h"

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace flash::rawpipeline {

// GPU port of the rawr ChromaDenoise CPU reference in chroma_denoise.cpp. All intermediate
// planes stay on the Vulkan device; rgb is uploaded before record() and read back by
// readback(). Mirrors the CPU pass order and constants so both paths can be compared.
class ChromaPipeline {
public:
    ChromaPipeline(VkDevice device, VkPipelineCache cache, const VkPhysicalDeviceProperties& properties,
                   const VkPhysicalDeviceMemoryProperties& memory, VkDeviceSize bufferLimit);
    ~ChromaPipeline();
    ChromaPipeline(const ChromaPipeline&) = delete;
    ChromaPipeline& operator=(const ChromaPipeline&) = delete;

    void upload(std::vector<float>& rgb, int width, int height, const std::array<float, 3>& whiteBalance,
                const ChromaNoiseModel& noise, const BayerRaster& raster, const ShadingGrid& shading,
                const std::array<float, 9>& matrix);
    void record(VkCommandBuffer command) const;
    void readback(std::vector<float>& rgb) const;

private:
    struct Buffers;

    struct Constants {
        std::array<uint32_t, 4> dims;  // width, height, half width, half height
        std::array<float, 4> wb;       // white balance gains
        std::array<float, 4> noise;    // noise model a, b
        std::array<float, 4> edge;     // threshold, chroma edge, guide edge, upsample edge
        std::array<float, 4> fine;     // fine U, fine V, fine Y, luma fine
        std::array<float, 4> misc;     // coarse band threshold, keep-real threshold
        std::array<uint32_t, 4> ctl;   // scale, last scale
        std::array<uint32_t, 4> aux;   // shading gain count, x/y-axis offsets
    };
    static_assert(sizeof(Constants) == 128);

    void configure(int width, int height, size_t shadingFloats);
    void updateDescriptors();
    void release();

    VkDevice device_;
    VkPipelineCache cache_;
    VkPhysicalDeviceLimits limits_;
    VkPhysicalDeviceMemoryProperties memory_;
    VkDeviceSize bufferLimit_;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    std::array<VkDescriptorSet, 2> sets_{};
    std::array<VkPipeline, 6> pipelines_{};
    std::unique_ptr<Buffers> buffers_;
    Constants constants_{};
    int width_ = 0;
    int height_ = 0;
    size_t shadingFloats_ = 0;
};

} // namespace flash::rawpipeline
