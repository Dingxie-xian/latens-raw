// SPDX-License-Identifier: GPL-3.0-only
#include "chroma_pipeline.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <utility>

namespace flash::rawpipeline {
namespace {

using vkcompute::Buffer;
using vkcompute::BufferMemory;
using vkcompute::ceilDiv;
using vkcompute::check;
using vkcompute::computeBarrier;
using vkcompute::createComputePipeline;

constexpr uint32_t kLocal = 16;
constexpr uint32_t kBindingCount = 10;
constexpr VkAccessFlags kShaderAccess = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;

enum Pipeline : size_t {
    kMean = 0, kBias, kPre, kAtrous, kShrink, kFinal, kPipelineCount,
};
constexpr std::array<const char*, kPipelineCount> kShaderNames{
    "chroma_mean.comp", "chroma_bias.comp", "chroma_pre.comp",
    "chroma_atrous.comp", "chroma_shrink.comp", "chroma_final.comp",
};

// The full-resolution RGB plane is split into two row bands so each storage buffer stays
// within maxStorageBufferRange (128 MB on Adreno 740 for 4096x3072). Even band rows keep
// every 2x2 block inside one band.
uint32_t rgbBandRows(int height) {
    if (height < 4) return uint32_t(height);
    const uint32_t rows = (uint32_t(height) / 2u) & ~1u;
    return rows >= 2u ? rows : uint32_t(height);
}

} // namespace

struct ChromaPipeline::Buffers {
    Buffers(VkDevice device, const VkPhysicalDeviceMemoryProperties& memory, int width, int height, int bandRows,
            size_t shadingFloats)
        : rgbTop(device, memory, size_t(bandRows) * width * 3 * sizeof(float), BufferMemory::Readback),
          rgbBottom(device, memory, size_t(std::max(1, height - bandRows)) * width * 3 * sizeof(float),
                    BufferMemory::Readback),
          mean(device, memory, size_t((width + 1) / 2) * ((height + 1) / 2) * 4 * sizeof(float), BufferMemory::Device),
          delta(device, memory, size_t((width + 1) / 2) * ((height + 1) / 2) * 4 * sizeof(float), BufferMemory::Device),
          planeA(device, memory, size_t((width + 1) / 2) * ((height + 1) / 2) * 4 * sizeof(float), BufferMemory::Device),
          planeB(device, memory, size_t((width + 1) / 2) * ((height + 1) / 2) * 4 * sizeof(float), BufferMemory::Device),
          accum(device, memory, size_t((width + 1) / 2) * ((height + 1) / 2) * 4 * sizeof(float), BufferMemory::Device),
          noisyY(device, memory, size_t((width + 1) / 2) * ((height + 1) / 2) * sizeof(float), BufferMemory::Device),
          detail(device, memory, size_t((width + 1) / 2) * ((height + 1) / 2) * 2 * sizeof(float), BufferMemory::Device),
          shading(device, memory, std::max<size_t>(1, shadingFloats) * sizeof(float), BufferMemory::Upload) {}

    Buffer rgbTop;
    Buffer rgbBottom;
    Buffer mean;
    Buffer delta;
    Buffer planeA;
    Buffer planeB;
    Buffer accum;
    Buffer noisyY;
    Buffer detail;
    Buffer shading;
};

ChromaPipeline::ChromaPipeline(VkDevice device, VkPipelineCache cache, const VkPhysicalDeviceProperties& properties,
                               const VkPhysicalDeviceMemoryProperties& memory, VkDeviceSize bufferLimit)
    : device_(device), cache_(cache), limits_(properties.limits), memory_(memory), bufferLimit_(bufferLimit) {
    if (limits_.maxPerStageDescriptorStorageBuffers < kBindingCount ||
        limits_.maxPushConstantsSize < sizeof(Constants)) {
        throw std::runtime_error("This Vulkan device does not support the chroma denoise pipeline.");
    }
    try {
        std::array<VkDescriptorSetLayoutBinding, kBindingCount> bindings{};
        for (uint32_t i = 0; i < kBindingCount; ++i) {
            bindings[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        }
        VkDescriptorSetLayoutCreateInfo setInfo{};
        setInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        setInfo.bindingCount = bindings.size();
        setInfo.pBindings = bindings.data();
        check(vkCreateDescriptorSetLayout(device_, &setInfo, nullptr, &setLayout_), "Create chroma descriptor layout");

        const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Constants)};
        VkPipelineLayoutCreateInfo layoutInfo{};
        layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        layoutInfo.setLayoutCount = 1;
        layoutInfo.pSetLayouts = &setLayout_;
        layoutInfo.pushConstantRangeCount = 1;
        layoutInfo.pPushConstantRanges = &range;
        check(vkCreatePipelineLayout(device_, &layoutInfo, nullptr, &layout_), "Create chroma pipeline layout");

        const VkDescriptorPoolSize count{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kBindingCount * 2};
        VkDescriptorPoolCreateInfo poolInfo{};
        poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        poolInfo.maxSets = 2;
        poolInfo.poolSizeCount = 1;
        poolInfo.pPoolSizes = &count;
        check(vkCreateDescriptorPool(device_, &poolInfo, nullptr, &pool_), "Create chroma descriptor pool");
        const std::array<VkDescriptorSetLayout, 2> setLayouts{setLayout_, setLayout_};
        VkDescriptorSetAllocateInfo allocate{};
        allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        allocate.descriptorPool = pool_;
        allocate.descriptorSetCount = setLayouts.size();
        allocate.pSetLayouts = setLayouts.data();
        check(vkAllocateDescriptorSets(device_, &allocate, sets_.data()), "Allocate chroma descriptors");

        for (size_t i = 0; i < pipelines_.size(); ++i) {
            pipelines_[i] = createComputePipeline(device_, cache_, layout_, kShaderNames[i]);
        }
    } catch (...) {
        release();
        throw;
    }
}

ChromaPipeline::~ChromaPipeline() { release(); }

void ChromaPipeline::release() {
    buffers_.reset();
    for (auto pipeline : pipelines_) if (pipeline) vkDestroyPipeline(device_, pipeline, nullptr);
    if (pool_) vkDestroyDescriptorPool(device_, pool_, nullptr);
    if (layout_) vkDestroyPipelineLayout(device_, layout_, nullptr);
    if (setLayout_) vkDestroyDescriptorSetLayout(device_, setLayout_, nullptr);
}

void ChromaPipeline::configure(int width, int height, size_t shadingFloats) {
    if (!buffers_ || width != width_ || height != height_ || shadingFloats != shadingFloats_) {
        const int hw = (width + 1) / 2;
        const int hh = (height + 1) / 2;
        const uint32_t bandRows = rgbBandRows(height);
        const size_t topBytes = size_t(bandRows) * width * 3 * sizeof(float);
        const size_t bottomBytes = size_t(std::max(1, height - int(bandRows))) * width * 3 * sizeof(float);
        const size_t full = size_t(width) * height;
        const size_t half = size_t(hw) * hh;
        if (std::max(topBytes, bottomBytes) > bufferLimit_ || full * sizeof(float) > bufferLimit_ ||
            half * 4 * sizeof(float) > bufferLimit_) {
            throw std::runtime_error("Chroma denoise image exceeds this Vulkan device's storage buffer size.");
        }
        if (ceilDiv(uint32_t(width), kLocal) > limits_.maxComputeWorkGroupCount[0] ||
            ceilDiv(uint32_t(height), kLocal) > limits_.maxComputeWorkGroupCount[1]) {
            throw std::runtime_error("Chroma denoise image exceeds this Vulkan device's dispatch limits.");
        }
        buffers_ = std::make_unique<Buffers>(device_, memory_, width, height, int(bandRows), shadingFloats);
        updateDescriptors();
        width_ = width;
        height_ = height;
        shadingFloats_ = shadingFloats;
    }
}

void ChromaPipeline::updateDescriptors() {
    std::array<VkDescriptorBufferInfo, kBindingCount> base{
        buffers_->rgbTop.descriptor(), buffers_->mean.descriptor(), buffers_->delta.descriptor(),
        buffers_->planeA.descriptor(), buffers_->planeB.descriptor(), buffers_->accum.descriptor(),
        buffers_->noisyY.descriptor(), buffers_->detail.descriptor(), buffers_->rgbBottom.descriptor(),
        buffers_->shading.descriptor(),
    };
    for (size_t set = 0; set < sets_.size(); ++set) {
        auto infos = base;
        // Set 1 swaps the ping-pong planes for odd a-trous scales.
        if (set == 1) std::swap(infos[3], infos[4]);
        std::array<VkWriteDescriptorSet, kBindingCount> writes{};
        for (uint32_t i = 0; i < kBindingCount; ++i) {
            writes[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, sets_[set], i, 0, 1,
                         VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &infos[i], nullptr};
        }
        vkUpdateDescriptorSets(device_, writes.size(), writes.data(), 0, nullptr);
    }
}

void ChromaPipeline::upload(std::vector<float>& rgb, int width, int height,
                            const std::array<float, 3>& whiteBalance, const ChromaNoiseModel& noise,
                            const BayerRaster& raster, const ShadingGrid& shading,
                            const std::array<float, 9>& matrix) {
    if (width < 2 || height < 2 || rgb.size() != size_t(width) * size_t(height) * 3) {
        throw std::invalid_argument("Invalid chroma denoise input dimensions.");
    }
    const size_t gainCount = shading.gains.empty() ? 0 : shading.gains.size();
    const size_t xAxisOffset = 9 + gainCount;
    const size_t yAxisOffset = xAxisOffset + (gainCount ? size_t(width) * 4 : 0);
    const size_t shadingFloats = gainCount ? yAxisOffset + size_t(height) * 4 : 9;
    configure(width, height, shadingFloats);
    const uint32_t bandRows = rgbBandRows(height);
    const size_t topCount = size_t(bandRows) * width * 3;
    std::memcpy(buffers_->rgbTop.mapped(), rgb.data(), topCount * sizeof(float));
    buffers_->rgbTop.flush();
    std::memcpy(buffers_->rgbBottom.mapped(), rgb.data() + topCount, (rgb.size() - topCount) * sizeof(float));
    buffers_->rgbBottom.flush();
    auto* shade = static_cast<float*>(buffers_->shading.mapped());
    std::copy(matrix.begin(), matrix.end(), shade);
    if (gainCount) {
        std::copy(shading.gains.begin(), shading.gains.end(), shade + 9);
        float* xAxis = shade + xAxisOffset;
        for (int x = 0; x < width; ++x) {
            const auto sample = shadingSample(x + raster.activeX, raster.activeWidth, shading.columns);
            xAxis[x * 4] = float(sample.lower * 4);
            xAxis[x * 4 + 1] = float(sample.upper * 4);
            xAxis[x * 4 + 2] = sample.fraction;
            xAxis[x * 4 + 3] = 0.0f;
        }
        float* yAxis = shade + yAxisOffset;
        for (int y = 0; y < height; ++y) {
            const auto sample = shadingSample(y + raster.activeY, raster.activeHeight, shading.rows);
            yAxis[y * 4] = float(sample.lower * shading.columns * 4);
            yAxis[y * 4 + 1] = float(sample.upper * shading.columns * 4);
            yAxis[y * 4 + 2] = sample.fraction;
            yAxis[y * 4 + 3] = 0.0f;
        }
    }
    buffers_->shading.flush();
    constants_ = {
        {uint32_t(width), uint32_t(height), uint32_t((width + 1) / 2), uint32_t((height + 1) / 2)},
        {whiteBalance[0], whiteBalance[1], whiteBalance[2], 0.0f},
        {noise.a, noise.b, 0.0f, 0.0f},
        {1.0f, 0.2f, 1.0f, 30.0f},
        {0.23f, 0.22f, 0.96f, 2.0f},
        {1.0f, 36.0f, 0.0f, 0.0f},
        {0u, 0u, bandRows, 0u},
        {uint32_t(gainCount), uint32_t(xAxisOffset), uint32_t(yAxisOffset), 0u},
    };
}

void ChromaPipeline::record(VkCommandBuffer command) const {
    const uint32_t width = uint32_t(width_);
    const uint32_t height = uint32_t(height_);
    const uint32_t hw = (width + 1) / 2;
    const uint32_t hh = (height + 1) / 2;
    const uint32_t fullX = ceilDiv(width, kLocal), fullY = ceilDiv(height, kLocal);
    const uint32_t halfX = ceilDiv(hw, kLocal), halfY = ceilDiv(hh, kLocal);
    Constants constants = constants_;
    const auto dispatch = [&](size_t pipeline, VkDescriptorSet set, uint32_t x, uint32_t y) {
        vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipelines_[pipeline]);
        vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set, 0, nullptr);
        vkCmdPushConstants(command, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Constants), &constants);
        vkCmdDispatch(command, x, y, 1);
        computeBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, kShaderAccess);
    };
    dispatch(kMean, sets_[0], halfX, halfY);
    dispatch(kBias, sets_[0], halfX, halfY);
    dispatch(kPre, sets_[0], halfX, halfY);
    for (uint32_t s = 0; s < 6; ++s) {
        const VkDescriptorSet set = sets_[s & 1u];
        constants.ctl[0] = s;
        constants.ctl[1] = 0u;
        dispatch(kAtrous, set, halfX, halfY);
        constants.ctl[1] = s == 5u ? 1u : 0u;
        dispatch(kShrink, set, halfX, halfY);
    }
    constants.ctl[0] = 0u;
    constants.ctl[1] = 0u;
    dispatch(kFinal, sets_[0], fullX, fullY);
}

void ChromaPipeline::readback(std::vector<float>& rgb) const {
    buffers_->rgbTop.invalidate();
    buffers_->rgbBottom.invalidate();
    const uint32_t bandRows = rgbBandRows(height_);
    const size_t topCount = size_t(bandRows) * width_ * 3;
    const auto* top = static_cast<const float*>(buffers_->rgbTop.mapped());
    const auto* bottom = static_cast<const float*>(buffers_->rgbBottom.mapped());
    std::copy(top, top + topCount, rgb.begin());
    std::copy(bottom, bottom + (rgb.size() - topCount), rgb.begin() + topCount);
}

} // namespace flash::rawpipeline
