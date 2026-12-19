// SPDX-License-Identifier: MIT
#pragma once
#include "qw_engine.h"
#include "qw_neural_backend.h"
#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <stdexcept>
#include <vector>
#include <vulkan/vulkan.h>

namespace qw {

// Vulkan compute backend for the original QW Engine 10-shader pipeline
// (8 core interpolation stages + 2-pass GPU-resident Camera Warp reduction).
// - Loads compiled SPIR-V shaders from <exe_dir>/shaders/*.spv.
// - Keeps all intermediate feature, pyramid, flow, occlusion, and camera-motion
//   SSBO buffers strictly GPU-resident (zero CPU readback, zero extra fence wait).
// - Computes motion estimation & camera reduction ONCE per source pair (A, B)
//   and reuses them across all arbitrary-phase synthesis passes (2x, 3x, 4x).
struct QwTimestampHook {
    VkQueryPool pool = VK_NULL_HANDLE;
    PFN_vkCmdWriteTimestamp cmdWriteTimestamp = nullptr;
    uint32_t baseQuery = 1;
    void mark(VkCommandBuffer cmd, uint32_t offset) const {
        if (pool != VK_NULL_HANDLE && cmdWriteTimestamp != nullptr) {
            cmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, pool, baseQuery + offset);
        }
    }
};

class QwVulkanEngine {
public:
    static constexpr unsigned kStageCount = 10;

    struct GpuImage {
        VkImage image = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        uint32_t width = 0;
        uint32_t height = 0;
        VkFormat format = VK_FORMAT_UNDEFINED;
        VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    };

    struct GpuBuffer {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkDeviceSize size = 0;
    };

    struct Dispatch {
        PFN_vkGetDeviceProcAddr getDeviceProcAddr = nullptr;
        PFN_vkCreateShaderModule createShaderModule = nullptr;
        PFN_vkDestroyShaderModule destroyShaderModule = nullptr;
        PFN_vkCreateDescriptorSetLayout createDescriptorSetLayout = nullptr;
        PFN_vkDestroyDescriptorSetLayout destroyDescriptorSetLayout = nullptr;
        PFN_vkCreatePipelineLayout createPipelineLayout = nullptr;
        PFN_vkDestroyPipelineLayout destroyPipelineLayout = nullptr;
        PFN_vkCreateComputePipelines createComputePipelines = nullptr;
        PFN_vkDestroyPipeline destroyPipeline = nullptr;
        PFN_vkCreateDescriptorPool createDescriptorPool = nullptr;
        PFN_vkDestroyDescriptorPool destroyDescriptorPool = nullptr;
        PFN_vkAllocateDescriptorSets allocateDescriptorSets = nullptr;
        PFN_vkUpdateDescriptorSets updateDescriptorSets = nullptr;
        PFN_vkCreateSampler createSampler = nullptr;
        PFN_vkDestroySampler destroySampler = nullptr;
        PFN_vkCreateImage createImage = nullptr;
        PFN_vkDestroyImage destroyImage = nullptr;
        PFN_vkGetImageMemoryRequirements getImageMemoryRequirements = nullptr;
        PFN_vkAllocateMemory allocateMemory = nullptr;
        PFN_vkFreeMemory freeMemory = nullptr;
        PFN_vkBindImageMemory bindImageMemory = nullptr;
        PFN_vkCreateImageView createImageView = nullptr;
        PFN_vkDestroyImageView destroyImageView = nullptr;
        PFN_vkCreateBuffer createBuffer = nullptr;
        PFN_vkDestroyBuffer destroyBuffer = nullptr;
        PFN_vkGetBufferMemoryRequirements getBufferMemoryRequirements = nullptr;
        PFN_vkBindBufferMemory bindBufferMemory = nullptr;
        PFN_vkGetPhysicalDeviceMemoryProperties getPhysicalDeviceMemoryProperties = nullptr;
        PFN_vkCmdBindPipeline cmdBindPipeline = nullptr;
        PFN_vkCmdBindDescriptorSets cmdBindDescriptorSets = nullptr;
        PFN_vkCmdPushConstants cmdPushConstants = nullptr;
        PFN_vkCmdDispatch cmdDispatch = nullptr;
        PFN_vkCmdPipelineBarrier cmdPipelineBarrier = nullptr;
        PFN_vkCmdFillBuffer cmdFillBuffer = nullptr;

        bool load(VkDevice dev, PFN_vkGetDeviceProcAddr gdpa,
                  PFN_vkGetPhysicalDeviceMemoryProperties gpMem) {
            getDeviceProcAddr = gdpa;
            getPhysicalDeviceMemoryProperties = gpMem;
            auto sym = [&](auto& fn, const char* name) {
                fn = reinterpret_cast<std::decay_t<decltype(fn)>>(gdpa(dev, name));
                return fn != nullptr;
            };
            return sym(createShaderModule, "vkCreateShaderModule") &&
                   sym(destroyShaderModule, "vkDestroyShaderModule") &&
                   sym(createDescriptorSetLayout, "vkCreateDescriptorSetLayout") &&
                   sym(destroyDescriptorSetLayout, "vkDestroyDescriptorSetLayout") &&
                   sym(createPipelineLayout, "vkCreatePipelineLayout") &&
                   sym(destroyPipelineLayout, "vkDestroyPipelineLayout") &&
                   sym(createComputePipelines, "vkCreateComputePipelines") &&
                   sym(destroyPipeline, "vkDestroyPipeline") &&
                   sym(createDescriptorPool, "vkCreateDescriptorPool") &&
                   sym(destroyDescriptorPool, "vkDestroyDescriptorPool") &&
                   sym(allocateDescriptorSets, "vkAllocateDescriptorSets") &&
                   sym(updateDescriptorSets, "vkUpdateDescriptorSets") &&
                   sym(createSampler, "vkCreateSampler") &&
                   sym(destroySampler, "vkDestroySampler") &&
                   sym(createImage, "vkCreateImage") &&
                   sym(destroyImage, "vkDestroyImage") &&
                   sym(getImageMemoryRequirements, "vkGetImageMemoryRequirements") &&
                   sym(allocateMemory, "vkAllocateMemory") &&
                   sym(freeMemory, "vkFreeMemory") &&
                   sym(bindImageMemory, "vkBindImageMemory") &&
                   sym(createImageView, "vkCreateImageView") &&
                   sym(destroyImageView, "vkDestroyImageView") &&
                   sym(createBuffer, "vkCreateBuffer") &&
                   sym(destroyBuffer, "vkDestroyBuffer") &&
                   sym(getBufferMemoryRequirements, "vkGetBufferMemoryRequirements") &&
                   sym(bindBufferMemory, "vkBindBufferMemory") &&
                   sym(cmdBindPipeline, "vkCmdBindPipeline") &&
                   sym(cmdBindDescriptorSets, "vkCmdBindDescriptorSets") &&
                   sym(cmdPushConstants, "vkCmdPushConstants") &&
                   sym(cmdDispatch, "vkCmdDispatch") &&
                   sym(cmdPipelineBarrier, "vkCmdPipelineBarrier") &&
                   sym(cmdFillBuffer, "vkCmdFillBuffer") &&
                   getPhysicalDeviceMemoryProperties != nullptr;
        }
    };

    QwEngineConfig config{};
    uint64_t cachedPairAId = 0;
    uint64_t cachedPairBId = 0;
    bool pairPrepared = false;
    bool lastCameraWarpDispatched = false;
    CameraWarpFallbackReason lastCameraWarpFallback = CameraWarpFallbackReason::disabled;
    uint64_t motionEstPasses = 0;
    uint64_t motionReuseHits = 0;
    uint64_t synthesisPasses = 0;
    uint64_t camReducePasses = 0;
    uint64_t resolutionSwitchCount = 0;

    ~QwVulkanEngine() { shutdown(); }

    bool isAvailable() const noexcept { return initialized_; }
    uint32_t outputWidth() const noexcept { return width_; }
    uint32_t outputHeight() const noexcept { return height_; }
    uint32_t allocatedWidth() const noexcept { return allocW_; }
    uint32_t allocatedHeight() const noexcept { return allocH_; }
    uint32_t processingWidth() const noexcept { return procWidth_; }
    uint32_t processingHeight() const noexcept { return procHeight_; }
    float requestedScale() const noexcept { return requestedScale_; }
    float budgetScale() const noexcept { return budgetScale_; }
    float processingScale() const noexcept { return procScale_; }
    float actualScaleX() const noexcept { return actualScaleX_; }
    float actualScaleY() const noexcept { return actualScaleY_; }
    uint32_t currentTileCount() const noexcept { return tileCount_; }
    uint32_t allocatedTileCount() const noexcept { return allocatedTileCount_; }
    uint64_t descriptorUpdateCount = 0;
    uint64_t descriptorCacheHits = 0;
    uint64_t sceneCutReducePasses = 0;

    bool initialize(VkPhysicalDevice phys, VkDevice dev,
                    PFN_vkGetDeviceProcAddr gdpa,
                    PFN_vkGetPhysicalDeviceMemoryProperties gpMem,
                    const std::filesystem::path& shaderDir) {
        shutdown();
        phys_ = phys;
        device_ = dev;
        if (!vk_.load(dev, gdpa, gpMem)) return false;

        static constexpr const char* kShaderFiles[kStageCount] = {
            "qw_prepare.comp.spv",
            "qw_pyramid.comp.spv",
            "qw_motion_est.comp.spv",
            "qw_motion_refine.comp.spv",
            "qw_occlusion.comp.spv",
            "qw_cam_reduce.comp.spv",
            "qw_cam_finalize.comp.spv",
            "qw_camera_warp.comp.spv",
            "qw_synthesize.comp.spv",
            "qw_reconstruct.comp.spv"
        };

        VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sci.magFilter = VK_FILTER_LINEAR;
        sci.minFilter = VK_FILTER_LINEAR;
        sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        if (vk_.createSampler(device_, &sci, nullptr, &sampler_) != VK_SUCCESS) {
            shutdown();
            return false;
        }

        // Per-stage binding counts:
        // 0: prepare     (2 sampled, 2 storage_img, 0 ssbo)
        // 1: pyramid     (1 sampled, 1 storage_img, 0 ssbo)
        // 2: motion_est  (3 sampled, 1 storage_img, 0 ssbo)
        // 3: refine      (3 sampled, 1 storage_img, 0 ssbo)
        // 4: occlusion   (3 sampled, 1 storage_img, 0 ssbo)
        // 5: cam_reduce  (4 sampled, 0 storage_img, 1 ssbo)
        // 6: cam_final   (0 sampled, 0 storage_img, 2 ssbo)
        // 7: cam_warp    (2 sampled, 1 storage_img, 1 ssbo)
        // 8: synthesize  (4 sampled, 1 storage_img, 1 ssbo)
        // 9: reconstruct (4 sampled, 1 storage_img, 0 ssbo)
        const uint32_t sampledCounts[kStageCount] = {2, 1, 3, 3, 3, 4, 0, 2, 4, 4};
        const uint32_t storageImgCounts[kStageCount] = {2, 1, 1, 1, 1, 0, 0, 1, 1, 1};
        const uint32_t ssboCounts[kStageCount] = {0, 0, 0, 0, 0, 1, 2, 1, 1, 0};

        std::array<VkDescriptorPoolSize, 3> poolSizes{{
            {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 64},
            {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 32},
            {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 10}
        }};
        VkDescriptorPoolCreateInfo dpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpci.maxSets = kStageCount + 12;
        dpci.poolSizeCount = 3;
        dpci.pPoolSizes = poolSizes.data();
        if (vk_.createDescriptorPool(device_, &dpci, nullptr, &descPool_) != VK_SUCCESS) {
            shutdown();
            return false;
        }

        for (unsigned s = 0; s < kStageCount; ++s) {
            auto spv = loadSpv(shaderDir / kShaderFiles[s]);
            if (spv.empty()) {
                shutdown();
                return false;
            }
            VkShaderModuleCreateInfo smci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            smci.codeSize = spv.size() * sizeof(uint32_t);
            smci.pCode = spv.data();
            VkShaderModule mod = VK_NULL_HANDLE;
            if (vk_.createShaderModule(device_, &smci, nullptr, &mod) != VK_SUCCESS) {
                shutdown();
                return false;
            }

            std::vector<VkDescriptorSetLayoutBinding> sb;
            const uint32_t sc = sampledCounts[s];
            const uint32_t st = storageImgCounts[s];
            const uint32_t ss = ssboCounts[s];
            for (uint32_t i = 0; i < sc + st + ss; ++i) {
                VkDescriptorSetLayoutBinding b{};
                b.binding = i;
                b.descriptorType = (i < sc)
                    ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
                    : (i < sc + st ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
                b.descriptorCount = 1;
                b.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
                sb.push_back(b);
            }
            VkDescriptorSetLayoutCreateInfo dlci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
            dlci.bindingCount = static_cast<uint32_t>(sb.size());
            dlci.pBindings = sb.data();
            if (vk_.createDescriptorSetLayout(device_, &dlci, nullptr, &setLayouts_[s]) != VK_SUCCESS) {
                vk_.destroyShaderModule(device_, mod, nullptr);
                shutdown();
                return false;
            }

            VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, 64};
            VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
            plci.setLayoutCount = 1;
            plci.pSetLayouts = &setLayouts_[s];
            plci.pushConstantRangeCount = 1;
            plci.pPushConstantRanges = &pcr;
            if (vk_.createPipelineLayout(device_, &plci, nullptr, &pipeLayouts_[s]) != VK_SUCCESS) {
                vk_.destroyShaderModule(device_, mod, nullptr);
                shutdown();
                return false;
            }

            VkComputePipelineCreateInfo cpci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
            cpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
            cpci.stage.module = mod;
            cpci.stage.pName = "main";
            cpci.layout = pipeLayouts_[s];
            const VkResult prc = vk_.createComputePipelines(device_, VK_NULL_HANDLE, 1, &cpci, nullptr, &pipelines_[s]);
            vk_.destroyShaderModule(device_, mod, nullptr);
            if (prc != VK_SUCCESS) {
                shutdown();
                return false;
            }

            VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            dsai.descriptorPool = descPool_;
            dsai.descriptorSetCount = 1;
            dsai.pSetLayouts = &setLayouts_[s];
            if (vk_.allocateDescriptorSets(device_, &dsai, &descSets_[s]) != VK_SUCCESS) {
                shutdown();
                return false;
            }
        }

        auto allocExtraSet = [&](uint32_t stageIdx, VkDescriptorSet& outSet) -> bool {
            VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            ai.descriptorPool = descPool_;
            ai.descriptorSetCount = 1;
            ai.pSetLayouts = &setLayouts_[stageIdx];
            return vk_.allocateDescriptorSets(device_, &ai, &outSet) == VK_SUCCESS;
        };
        if (!allocExtraSet(1, descSetPyramidB_) ||
            !allocExtraSet(1, descSetPyramidQtrA_) ||
            !allocExtraSet(1, descSetPyramidQtrB_) ||
            !allocExtraSet(1, descSetPyramidEighthA_) ||
            !allocExtraSet(1, descSetPyramidEighthB_) ||
            !allocExtraSet(2, descSetMotionEighth_) ||
            !allocExtraSet(2, descSetMotionQtr_)) {
            shutdown();
            return false;
        }

        initialized_ = true;
        return true;
    }

    bool resize(uint32_t w, uint32_t h) {
        if (!initialized_ || w < 16 || h < 16) return false;
        if (w == width_ && h == height_ && featA_.image != VK_NULL_HANDLE) return true;
        invalidatePair();
        destroyImagesAndBuffers();
        width_ = w;
        height_ = h;
        // Alpha 5.3 Rev 4 (M-05): Size internal motion/feature/pyramid/occlusion images to the
        // maximum achievable processing dimensions (budget-capped when useFixedPixelBudget is on),
        // keeping synthImg_ at full output resolution. Eliminates wasted 4K/1440p/1080p VRAM.
        const auto maxPlan = AdaptiveResolutionControl::computeProcessingPlan(
            w, h, 1.00f, config.useFixedPixelBudget, config.motionPixelBudget);
        allocW_ = std::max(16u, maxPlan.procW);
        allocH_ = std::max(16u, maxPlan.procH);
        halfW_ = std::max(1u, allocW_ / 2);
        halfH_ = std::max(1u, allocH_ / 2);
        quarterW_ = std::max(1u, halfW_ / 2);
        quarterH_ = std::max(1u, halfH_ / 2);
        eighthW_ = std::max(1u, quarterW_ / 2);
        eighthH_ = std::max(1u, quarterH_ / 2);
        // AUD-01 / QW-06: allocate tileStatsBuf_ for the max allocated tile count
        // so scaling up within the budget can never write out of bounds on GPU.
        maxTileGroupsX_ = (halfW_ + 15) / 16;
        maxTileGroupsY_ = (halfH_ + 15) / 16;
        allocatedTileCount_ = std::max(1u, maxTileGroupsX_ * maxTileGroupsY_);
        updateProcessingDims(requestedScale_);
        cachedCamWarpZeroed_ = false;
        descCache_.clear();

        const VkImageUsageFlags rwUsage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        bool ok = createImage(featA_, allocW_, allocH_, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage) &&
                  createImage(featB_, allocW_, allocH_, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage) &&
                  createImage(halfA_, halfW_, halfH_, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage) &&
                  createImage(halfB_, halfW_, halfH_, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage) &&
                  createImage(quarterA_, quarterW_, quarterH_, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage) &&
                  createImage(quarterB_, quarterW_, quarterH_, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage) &&
                  createImage(eighthA_, eighthW_, eighthH_, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage) &&
                  createImage(eighthB_, eighthW_, eighthH_, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage) &&
                  createImage(flowEighth_, eighthW_, eighthH_, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage) &&
                  createImage(flowQuarter_, quarterW_, quarterH_, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage) &&
                  createImage(flowRaw_, halfW_, halfH_, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage) &&
                  createImage(flowRefined_, halfW_, halfH_, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage) &&
                  createImage(flowWarped_, halfW_, halfH_, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage) &&
                  createImage(occConf_, allocW_, allocH_, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage) &&
                  createImage(synthImg_, width_, height_, VK_FORMAT_R8G8B8A8_UNORM, rwUsage) &&
                  createBuffer(tileStatsBuf_, VkDeviceSize(allocatedTileCount_) * 32) &&
                  createBuffer(camMotionBuf_, 64);
        if (!ok) {
            destroyImagesAndBuffers();
            return false;
        }
        cachedPairAId = cachedPairBId = 0;
        pairPrepared = false;
        return true;
    }

    // Alpha 5.2: Update active internal processing resolution WITHOUT reallocating
    // GPU images or buffers. Invalidates incompatible cached motion pairs safely.
    bool setProcessingScale(float scale) {
        if (!initialized_ || width_ == 0 || height_ == 0) return false;
        const auto plan = AdaptiveResolutionControl::computeProcessingPlan(
            width_, height_, scale, config.useFixedPixelBudget, config.motionPixelBudget);
        // Clamp to allocated internal image bounds (never exceed allocW_ x allocH_).
        const uint32_t targetW = std::min(plan.procW, allocW_);
        const uint32_t targetH = std::min(plan.procH, allocH_);
        const uint32_t targetHalfW = std::max(1u, targetW / 2);
        const uint32_t targetHalfH = std::max(1u, targetH / 2);
        const uint32_t targetTiles = std::max(1u, ((targetHalfW + 15) / 16) * ((targetHalfH + 15) / 16));
        if (targetTiles > allocatedTileCount_) {
            // Defensive invariant check (AUD-01 / QW-06): never allow out-of-bounds tile reduction.
            return false;
        }
        const bool changed = (targetW != procWidth_ || targetH != procHeight_);
        requestedScale_ = plan.requestedScale;
        budgetScale_ = plan.budgetScale;
        procScale_ = plan.effectiveScale;
        if (!changed) {
            actualScaleX_ = width_ > 0 ? float(procWidth_) / float(width_) : 1.0f;
            actualScaleY_ = height_ > 0 ? float(procHeight_) / float(height_) : 1.0f;
            return false;
        }
        invalidatePair();
        updateProcessingDims(plan.effectiveScale);
        ++resolutionSwitchCount;
        return true;
    }

    // Executes motion estimation and GPU-resident Camera Warp reduction ONCE per
    // source pair (idA, idB). Reused across all generated phases of the pair.
    bool preparePair(VkCommandBuffer cmd, VkImageView viewA, VkImageView viewB,
                     uint64_t idA, uint64_t idB, bool allowCameraWarp = true,
                     const QwTimestampHook* ts = nullptr) {
        if (!initialized_ || width_ == 0) return false;
        const bool runCamWarp = config.experimentalCameraWarp && allowCameraWarp;
        if (!config.experimentalCameraWarp) {
            lastCameraWarpFallback = CameraWarpFallbackReason::disabled;
        } else if (!allowCameraWarp) {
            lastCameraWarpFallback = CameraWarpFallbackReason::gpuOverload;
        } else {
            lastCameraWarpFallback = CameraWarpFallbackReason::none;
        }
        if (pairPrepared && cachedPairAId == idA && cachedPairBId == idB && idA != 0 && idB != 0) {
            ++motionReuseHits;
            if (ts) ts->mark(cmd, 0); // end of core motion (reused)
            if (runCamWarp != lastCameraWarpDispatched) {
                if (runCamWarp) {
                    VkImageMemoryBarrier bWarp = barrier(flowWarped_, VK_IMAGE_LAYOUT_GENERAL);
                    vk_.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                           0, 0, nullptr, 0, nullptr, 1, &bWarp);
                }
                dispatchCameraWarpStages(cmd, runCamWarp, ts);
                lastCameraWarpDispatched = runCamWarp;
            } else {
                if (ts) {
                    ts->mark(cmd, 1);
                    ts->mark(cmd, 2);
                }
            }
            return true;
        }
        // Sequence jump / non-consecutive pair: never carry stale motion state.
        if (pairPrepared && idA != cachedPairBId) {
            invalidatePair();
        }

        const bool usePyramid = config.usePyramidMotion && procEighthW_ >= 2 && procEighthH_ >= 2;
        if (usePyramid) {
            std::array<VkImageMemoryBarrier, 13> initBarriers{};
            GpuImage* targets[13] = {
                &featA_, &featB_, &halfA_, &halfB_,
                &quarterA_, &quarterB_, &eighthA_, &eighthB_,
                &flowEighth_, &flowQuarter_, &flowRaw_, &flowRefined_, &occConf_
            };
            for (size_t i = 0; i < 13; ++i) {
                initBarriers[i] = barrier(*targets[i], VK_IMAGE_LAYOUT_GENERAL);
            }
            vk_.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                   0, 0, nullptr, 0, nullptr, 13, initBarriers.data());
        } else {
            std::array<VkImageMemoryBarrier, 7> initBarriers{};
            GpuImage* targets[7] = {&featA_, &featB_, &halfA_, &halfB_, &flowRaw_, &flowRefined_, &occConf_};
            for (size_t i = 0; i < 7; ++i) {
                initBarriers[i] = barrier(*targets[i], VK_IMAGE_LAYOUT_GENERAL);
            }
            vk_.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                   0, 0, nullptr, 0, nullptr, 7, initBarriers.data());
        }

        const float featUvSX = float(procWidth_) / float(std::max(1u, allocW_));
        const float featUvSY = float(procHeight_) / float(std::max(1u, allocH_));
        const float featUvMX = (float(procWidth_) - 0.5f) / float(std::max(1u, allocW_));
        const float featUvMY = (float(procHeight_) - 0.5f) / float(std::max(1u, allocH_));
        const float flowUvSX = float(procHalfW_) / float(halfW_);
        const float flowUvSY = float(procHalfH_) / float(halfH_);
        const float flowUvMX = (float(procHalfW_) - 0.5f) / float(halfW_);
        const float flowUvMY = (float(procHalfH_) - 0.5f) / float(halfH_);
        const float qtrUvSX = float(procQuarterW_) / float(std::max(1u, quarterW_));
        const float qtrUvSY = float(procQuarterH_) / float(std::max(1u, quarterH_));
        const float qtrUvMX = (float(procQuarterW_) - 0.5f) / float(std::max(1u, quarterW_));
        const float qtrUvMY = (float(procQuarterH_) - 0.5f) / float(std::max(1u, quarterH_));
        const float eigUvSX = float(procEighthW_) / float(std::max(1u, eighthW_));
        const float eigUvSY = float(procEighthH_) / float(std::max(1u, eighthH_));
        const float eigUvMX = (float(procEighthW_) - 0.5f) / float(std::max(1u, eighthW_));
        const float eigUvMY = (float(procEighthH_) - 0.5f) / float(std::max(1u, eighthH_));

        // Stage 0: Prepare (reads full-res external inputs, writes procWidth_ x procHeight_)
        bindSet(0, {viewA, viewB}, {featA_.view, featB_.view}, {});
        struct { uint32_t w, h; float hud, pad; } p0{procWidth_, procHeight_, config.hudDiffThreshold, 0.0f};
        dispatchStage(cmd, 0, procWidth_, procHeight_, &p0, sizeof(p0));

        VkImageMemoryBarrier bFeat[2] = {
            barrier(featA_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL),
            barrier(featB_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
        };
        vk_.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               0, 0, nullptr, 0, nullptr, 2, bFeat);

        // Stage 1: Pyramid L1 downsample (feat -> half)
        struct { uint32_t w, h; float uvSX, uvSY, uvMX, uvMY; } p1Half{
            procHalfW_, procHalfH_, featUvSX, featUvSY, featUvMX, featUvMY
        };
        bindSetTo(descSets_[1], {featA_.view}, {halfA_.view}, {});
        dispatchStageWithSet(cmd, 1, descSets_[1], procHalfW_, procHalfH_, &p1Half, sizeof(p1Half));
        bindSetTo(descSetPyramidB_, {featB_.view}, {halfB_.view}, {});
        dispatchStageWithSet(cmd, 1, descSetPyramidB_, procHalfW_, procHalfH_, &p1Half, sizeof(p1Half));

        VkImageMemoryBarrier bHalf[2] = {
            barrier(halfA_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL),
            barrier(halfB_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
        };
        vk_.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               0, 0, nullptr, 0, nullptr, 2, bHalf);

        struct MotionPush {
            uint32_t w, h;
            int32_t r;
            uint32_t searchMode;
            uint32_t useCoarse;
            float coarseUvSX, coarseUvSY, coarseUvMX, coarseUvMY;
            float maxSearchPx;
        };
        static_assert(sizeof(MotionPush) == 40, "MotionPush must match qw_motion_est.comp");

        if (usePyramid) {
            // Stage 1b: Pyramid L2 downsample (half -> quarter)
            struct { uint32_t w, h; float uvSX, uvSY, uvMX, uvMY; } p1Qtr{
                procQuarterW_, procQuarterH_, flowUvSX, flowUvSY, flowUvMX, flowUvMY
            };
            bindSetTo(descSetPyramidQtrA_, {halfA_.view}, {quarterA_.view}, {});
            dispatchStageWithSet(cmd, 1, descSetPyramidQtrA_, procQuarterW_, procQuarterH_, &p1Qtr, sizeof(p1Qtr));
            bindSetTo(descSetPyramidQtrB_, {halfB_.view}, {quarterB_.view}, {});
            dispatchStageWithSet(cmd, 1, descSetPyramidQtrB_, procQuarterW_, procQuarterH_, &p1Qtr, sizeof(p1Qtr));

            VkImageMemoryBarrier bQtr[2] = {
                barrier(quarterA_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL),
                barrier(quarterB_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
            };
            vk_.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                   0, 0, nullptr, 0, nullptr, 2, bQtr);

            // Stage 1c: Pyramid L3 downsample (quarter -> eighth)
            struct { uint32_t w, h; float uvSX, uvSY, uvMX, uvMY; } p1Eig{
                procEighthW_, procEighthH_, qtrUvSX, qtrUvSY, qtrUvMX, qtrUvMY
            };
            bindSetTo(descSetPyramidEighthA_, {quarterA_.view}, {eighthA_.view}, {});
            dispatchStageWithSet(cmd, 1, descSetPyramidEighthA_, procEighthW_, procEighthH_, &p1Eig, sizeof(p1Eig));
            bindSetTo(descSetPyramidEighthB_, {quarterB_.view}, {eighthB_.view}, {});
            dispatchStageWithSet(cmd, 1, descSetPyramidEighthB_, procEighthW_, procEighthH_, &p1Eig, sizeof(p1Eig));

            VkImageMemoryBarrier bEig[2] = {
                barrier(eighthA_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL),
                barrier(eighthB_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
            };
            vk_.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                   0, 0, nullptr, 0, nullptr, 2, bEig);

            // Stage 2a: Exhaustive coarse search at L3 (1/8 proc res -> +-32 full-res px reach)
            bindSetTo(descSetMotionEighth_, {eighthA_.view, eighthB_.view, eighthA_.view}, {flowEighth_.view}, {});
            MotionPush p2Eig{procEighthW_, procEighthH_, std::clamp(config.motionSearchRadius, 0, 4), 0u, 0u,
                             0.0f, 0.0f, 0.0f, 0.0f, 8.0f};
            dispatchStageWithSet(cmd, 2, descSetMotionEighth_, procEighthW_, procEighthH_, &p2Eig, sizeof(p2Eig));

            VkImageMemoryBarrier bFlowEig = barrier(flowEighth_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            vk_.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                   0, 0, nullptr, 0, nullptr, 1, &bFlowEig);

            // Stage 2b: Seeded local refinement at L2 (1/4 proc res)
            bindSetTo(descSetMotionQtr_, {quarterA_.view, quarterB_.view, flowEighth_.view}, {flowQuarter_.view}, {});
            MotionPush p2Qtr{procQuarterW_, procQuarterH_, std::clamp(config.pyramidRefineRadius, 1, 3), 2u, 1u,
                             eigUvSX, eigUvSY, eigUvMX, eigUvMY, 16.0f};
            dispatchStageWithSet(cmd, 2, descSetMotionQtr_, procQuarterW_, procQuarterH_, &p2Qtr, sizeof(p2Qtr));

            VkImageMemoryBarrier bFlowQtr = barrier(flowQuarter_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            vk_.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                   0, 0, nullptr, 0, nullptr, 1, &bFlowQtr);

            // Stage 2c: Seeded local refinement at L1 (1/2 proc res)
            bindSet(2, {halfA_.view, halfB_.view, flowQuarter_.view}, {flowRaw_.view}, {});
            MotionPush p2Half{procHalfW_, procHalfH_, std::clamp(config.pyramidRefineRadius, 1, 3), 2u, 1u,
                              qtrUvSX, qtrUvSY, qtrUvMX, qtrUvMY, 32.0f};
            dispatchStage(cmd, 2, procHalfW_, procHalfH_, &p2Half, sizeof(p2Half));
        } else {
            // Safe single-level exhaustive fallback (searchMode=0u, 81 candidates; 33-cand only if explicitly opted in).
            bindSet(2, {halfA_.view, halfB_.view, halfA_.view}, {flowRaw_.view}, {});
            MotionPush p2{procHalfW_, procHalfH_, std::clamp(config.motionSearchRadius, 0, 4),
                          config.useGuardedTwoStepFallback ? 1u : 0u, 0u,
                          0.0f, 0.0f, 0.0f, 0.0f, 8.0f};
            dispatchStage(cmd, 2, procHalfW_, procHalfH_, &p2, sizeof(p2));
        }

        VkImageMemoryBarrier bFlowRaw = barrier(flowRaw_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        vk_.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               0, 0, nullptr, 0, nullptr, 1, &bFlowRaw);

        // Stage 3: Motion refinement (bilateral smooth + QW-10 gradScale=2.0 + AUD-04 bidirectional Gauss-Newton)
        bindSet(3, {halfA_.view, halfB_.view, flowRaw_.view}, {flowRefined_.view}, {});
        struct {
            uint32_t w, h;
            float uvSX, uvSY, uvMX, uvMY;
            uint32_t refineBwd;
            float gradScale;
        } p3{
            procHalfW_, procHalfH_, flowUvSX, flowUvSY, flowUvMX, flowUvMY,
            config.refineBackwardFlow ? 1u : 0u, 2.0f
        };
        static_assert(sizeof(p3) == 32, "p3 must match qw_motion_refine.comp");
        dispatchStage(cmd, 3, procHalfW_, procHalfH_, &p3, sizeof(p3));

        VkImageMemoryBarrier bFlowRef = barrier(flowRefined_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        vk_.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               0, 0, nullptr, 0, nullptr, 1, &bFlowRef);

        // Stage 4: Occlusion & confidence
        bindSet(4, {featA_.view, featB_.view, flowRefined_.view}, {occConf_.view}, {});
        struct {
            uint32_t w, h;
            float featSX, featSY, featMX, featMY;
            float flowSX, flowSY, flowMX, flowMY;
        } p4{
            procWidth_, procHeight_,
            featUvSX, featUvSY, featUvMX, featUvMY,
            flowUvSX, flowUvSY, flowUvMX, flowUvMY
        };
        dispatchStage(cmd, 4, procWidth_, procHeight_, &p4, sizeof(p4));

        VkImageMemoryBarrier bOcc = barrier(occConf_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        VkImageMemoryBarrier bw[2] = {bOcc, {}};
        if (runCamWarp) bw[1] = barrier(flowWarped_, VK_IMAGE_LAYOUT_GENERAL);
        vk_.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               0, 0, nullptr, 0, nullptr, runCamWarp ? 2u : 1u, bw);

        if (ts) ts->mark(cmd, 0); // end of core motion + occlusion
        lastCameraWarpDispatched = runCamWarp;
        dispatchCameraWarpStages(cmd, runCamWarp, ts);

        cachedPairAId = idA;
        cachedPairBId = idB;
        pairPrepared = true;
        ++motionEstPasses;
        return true;
    }

    // Executes stages 8-9 for any arbitrary phase t in (0, 1), reusing GPU-resident
    // motion, occlusion, and CameraMotionBuffer SSBO from preparePair().
    bool synthesizePhase(VkCommandBuffer cmd, VkImageView viewA, VkImageView viewB,
                         VkImageView dstView, float phase, bool sceneCut = false) {
        if (!initialized_ || !pairPrepared || !(phase>0.f && phase<1.f)) return false;

        VkImageMemoryBarrier bSynth = barrier(synthImg_, VK_IMAGE_LAYOUT_GENERAL);
        vk_.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               0, 0, nullptr, 0, nullptr, 1, &bSynth);

        const float flowScaleX = float(width_) / float(std::max(1u, procHalfW_));
        const float flowScaleY = float(height_) / float(std::max(1u, procHalfH_));
        const float subUvSX = float(procHalfW_) / float(std::max(1u, halfW_));
        const float subUvSY = float(procHalfH_) / float(std::max(1u, halfH_));
        const float subUvMX = (float(procHalfW_) - 0.5f) / float(std::max(1u, halfW_));
        const float subUvMY = (float(procHalfH_) - 0.5f) / float(std::max(1u, halfH_));
        const float occUvSX = float(procWidth_) / float(std::max(1u, allocW_));
        const float occUvSY = float(procHeight_) / float(std::max(1u, allocH_));
        const float occUvMX = (float(procWidth_) - 0.5f) / float(std::max(1u, allocW_));
        const float occUvMY = (float(procHeight_) - 0.5f) / float(std::max(1u, allocH_));

        // Stage 8: Arbitrary-phase synthesis at FULL output resolution + anisotropic flow scaling
        bindSet(8, {viewA, viewB, lastCameraWarpDispatched ? flowWarped_.view : flowRefined_.view, occConf_.view}, {synthImg_.view}, {camMotionBuf_.buffer});
        struct {
            uint32_t w, h;
            float phase;
            uint32_t sceneCut;
            float flowScaleX, flowScaleY, maxCorr;
            float flowSX, flowSY, flowMX, flowMY;
            float occSX, occSY, occMX, occMY;
        } p8{
            width_, height_, std::clamp(phase, 0.01f, 0.99f), sceneCut ? 1u : 0u,
            flowScaleX, flowScaleY, config.cameraWarpMaxCorrectionPx,
            subUvSX, subUvSY, subUvMX, subUvMY,
            occUvSX, occUvSY, occUvMX, occUvMY
        };
        dispatchStage(cmd, 8, width_, height_, &p8, sizeof(p8));

        VkImageMemoryBarrier bSynthRead = barrier(synthImg_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        vk_.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               0, 0, nullptr, 0, nullptr, 1, &bSynthRead);

        // Stage 9: Anti-ghosting reconstruction into caller-owned dstView (already GENERAL)
        bindSet(9, {synthImg_.view, viewA, viewB, occConf_.view}, {dstView}, {});
        struct {
            uint32_t w, h;
            float phase, clampStrength;
            float occSX, occSY, occMX, occMY;
        } p9{
            width_, height_, p8.phase, config.antiGhostStrength,
            occUvSX, occUvSY, occUvMX, occUvMY
        };
        dispatchStage(cmd, 9, width_, height_, &p9, sizeof(p9));
        ++synthesisPasses;
        return true;
    }

    void invalidatePair() {
        cachedPairAId = cachedPairBId = 0;
        pairPrepared = false;
        cachedCamWarpZeroed_ = false;
    }

    void shutdown() {
        if (device_ != VK_NULL_HANDLE) {
            destroyImagesAndBuffers();
            for (unsigned s = 0; s < kStageCount; ++s) {
                if (pipelines_[s] && vk_.destroyPipeline) vk_.destroyPipeline(device_, pipelines_[s], nullptr);
                if (pipeLayouts_[s] && vk_.destroyPipelineLayout) vk_.destroyPipelineLayout(device_, pipeLayouts_[s], nullptr);
                if (setLayouts_[s] && vk_.destroyDescriptorSetLayout) vk_.destroyDescriptorSetLayout(device_, setLayouts_[s], nullptr);
                pipelines_[s] = VK_NULL_HANDLE;
                pipeLayouts_[s] = VK_NULL_HANDLE;
                setLayouts_[s] = VK_NULL_HANDLE;
                descSets_[s] = VK_NULL_HANDLE;
            }
            descSetPyramidB_ = VK_NULL_HANDLE;
            descSetPyramidQtrA_ = VK_NULL_HANDLE;
            descSetPyramidQtrB_ = VK_NULL_HANDLE;
            descSetPyramidEighthA_ = VK_NULL_HANDLE;
            descSetPyramidEighthB_ = VK_NULL_HANDLE;
            descSetMotionEighth_ = VK_NULL_HANDLE;
            descSetMotionQtr_ = VK_NULL_HANDLE;
            if (descPool_ && vk_.destroyDescriptorPool) vk_.destroyDescriptorPool(device_, descPool_, nullptr);
            if (sampler_ && vk_.destroySampler) vk_.destroySampler(device_, sampler_, nullptr);
            descPool_ = VK_NULL_HANDLE;
            sampler_ = VK_NULL_HANDLE;
            device_ = VK_NULL_HANDLE;
            phys_ = VK_NULL_HANDLE;
        }
        vk_ = {};
        initialized_ = false;
        pairPrepared = false;
        cachedPairAId = cachedPairBId = 0;
        width_ = height_ = allocW_ = allocH_ = halfW_ = halfH_ = quarterW_ = quarterH_ = eighthW_ = eighthH_ = 0;
        procWidth_ = procHeight_ = procHalfW_ = procHalfH_ = procQuarterW_ = procQuarterH_ = procEighthW_ = procEighthH_ = 0;
        allocatedTileCount_ = maxTileGroupsX_ = maxTileGroupsY_ = 0;
        requestedScale_ = budgetScale_ = procScale_ = actualScaleX_ = actualScaleY_ = 1.0f;
        cachedCamWarpZeroed_ = false;
        descCache_.clear();
    }

private:
    VkPhysicalDevice phys_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    Dispatch vk_{};
    bool initialized_ = false;
    uint32_t width_ = 0, height_ = 0, allocW_ = 0, allocH_ = 0, halfW_ = 0, halfH_ = 0;
    uint32_t quarterW_ = 0, quarterH_ = 0, eighthW_ = 0, eighthH_ = 0;
    uint32_t procWidth_ = 0, procHeight_ = 0, procHalfW_ = 0, procHalfH_ = 0;
    uint32_t procQuarterW_ = 0, procQuarterH_ = 0, procEighthW_ = 0, procEighthH_ = 0;
    float requestedScale_ = 1.0f;
    float budgetScale_ = 1.0f;
    float procScale_ = 1.0f;
    float actualScaleX_ = 1.0f;
    float actualScaleY_ = 1.0f;
    bool cachedCamWarpZeroed_ = false;
    uint32_t maxTileGroupsX_ = 0, maxTileGroupsY_ = 0, allocatedTileCount_ = 0;
    uint32_t tileGroupsX_ = 0, tileGroupsY_ = 0, tileCount_ = 0;

    void updateProcessingDims(float scale) {
        const auto plan = AdaptiveResolutionControl::computeProcessingPlan(
            width_, height_, scale, config.useFixedPixelBudget, config.motionPixelBudget);
        requestedScale_ = plan.requestedScale;
        budgetScale_ = plan.budgetScale;
        procScale_ = plan.effectiveScale;
        procWidth_ = std::min(plan.procW, allocW_ > 0u ? allocW_ : plan.procW);
        procHeight_ = std::min(plan.procH, allocH_ > 0u ? allocH_ : plan.procH);
        actualScaleX_ = width_ > 0u ? float(procWidth_) / float(width_) : 1.0f;
        actualScaleY_ = height_ > 0u ? float(procHeight_) / float(height_) : 1.0f;
        procHalfW_ = std::max(1u, procWidth_ / 2);
        procHalfH_ = std::max(1u, procHeight_ / 2);
        procQuarterW_ = std::max(1u, procHalfW_ / 2);
        procQuarterH_ = std::max(1u, procHalfH_ / 2);
        procEighthW_ = std::max(1u, procQuarterW_ / 2);
        procEighthH_ = std::max(1u, procQuarterH_ / 2);
        tileGroupsX_ = (procHalfW_ + 15) / 16;
        tileGroupsY_ = (procHalfH_ + 15) / 16;
        tileCount_ = std::max(1u, tileGroupsX_ * tileGroupsY_);
    }

    VkSampler sampler_ = VK_NULL_HANDLE;
    VkDescriptorPool descPool_ = VK_NULL_HANDLE;
    std::array<VkDescriptorSetLayout, kStageCount> setLayouts_{};
    std::array<VkPipelineLayout, kStageCount> pipeLayouts_{};
    std::array<VkPipeline, kStageCount> pipelines_{};
    std::array<VkDescriptorSet, kStageCount> descSets_{};
    VkDescriptorSet descSetPyramidB_ = VK_NULL_HANDLE;
    VkDescriptorSet descSetPyramidQtrA_ = VK_NULL_HANDLE;
    VkDescriptorSet descSetPyramidQtrB_ = VK_NULL_HANDLE;
    VkDescriptorSet descSetPyramidEighthA_ = VK_NULL_HANDLE;
    VkDescriptorSet descSetPyramidEighthB_ = VK_NULL_HANDLE;
    VkDescriptorSet descSetMotionEighth_ = VK_NULL_HANDLE;
    VkDescriptorSet descSetMotionQtr_ = VK_NULL_HANDLE;

    GpuImage featA_{}, featB_{}, halfA_{}, halfB_{};
    GpuImage quarterA_{}, quarterB_{}, eighthA_{}, eighthB_{};
    GpuImage flowEighth_{}, flowQuarter_{};
    GpuImage flowRaw_{}, flowRefined_{}, flowWarped_{}, occConf_{}, synthImg_{};
    GpuBuffer tileStatsBuf_{}, camMotionBuf_{};

    static std::vector<uint32_t> loadSpv(const std::filesystem::path& path) {
        std::ifstream f(path, std::ios::binary | std::ios::ate);
        if (!f) return {};
        const auto sz = f.tellg();
        if (sz <= 0 || (sz % 4) != 0) return {};
        std::vector<uint32_t> data(static_cast<size_t>(sz) / 4);
        f.seekg(0);
        if (!f.read(reinterpret_cast<char*>(data.data()), sz)) return {};
        return data;
    }

    uint32_t findDeviceMemory(uint32_t typeBits) const {
        VkPhysicalDeviceMemoryProperties mp{};
        vk_.getPhysicalDeviceMemoryProperties(phys_, &mp);
        for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
            if ((typeBits & (1u << i)) &&
                (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
                return i;
            }
        }
        return UINT32_MAX;
    }

    bool createImage(GpuImage& img, uint32_t w, uint32_t h, VkFormat fmt, VkImageUsageFlags usage) {
        VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ci.imageType = VK_IMAGE_TYPE_2D;
        ci.format = fmt;
        ci.extent = {w, h, 1};
        ci.mipLevels = 1;
        ci.arrayLayers = 1;
        ci.samples = VK_SAMPLE_COUNT_1_BIT;
        ci.tiling = VK_IMAGE_TILING_OPTIMAL;
        ci.usage = usage;
        if (vk_.createImage(device_, &ci, nullptr, &img.image) != VK_SUCCESS) return false;

        VkMemoryRequirements req{};
        vk_.getImageMemoryRequirements(device_, img.image, &req);
        const uint32_t memIdx = findDeviceMemory(req.memoryTypeBits);
        if (memIdx == UINT32_MAX) return false;

        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = memIdx;
        if (vk_.allocateMemory(device_, &mai, nullptr, &img.memory) != VK_SUCCESS) return false;
        if (vk_.bindImageMemory(device_, img.image, img.memory, 0) != VK_SUCCESS) return false;

        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = img.image;
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = fmt;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (vk_.createImageView(device_, &vi, nullptr, &img.view) != VK_SUCCESS) return false;

        img.width = w;
        img.height = h;
        img.format = fmt;
        img.layout = VK_IMAGE_LAYOUT_UNDEFINED;
        return true;
    }

    bool createBuffer(GpuBuffer& buf, VkDeviceSize size) {
        VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bci.size = size;
        bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vk_.createBuffer(device_, &bci, nullptr, &buf.buffer) != VK_SUCCESS) return false;

        VkMemoryRequirements req{};
        vk_.getBufferMemoryRequirements(device_, buf.buffer, &req);
        const uint32_t memIdx = findDeviceMemory(req.memoryTypeBits);
        if (memIdx == UINT32_MAX) return false;

        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = memIdx;
        if (vk_.allocateMemory(device_, &mai, nullptr, &buf.memory) != VK_SUCCESS) return false;
        if (vk_.bindBufferMemory(device_, buf.buffer, buf.memory, 0) != VK_SUCCESS) return false;
        buf.size = size;
        return true;
    }

    void destroyImage(GpuImage& img) {
        if (device_ == VK_NULL_HANDLE) return;
        if (img.view) vk_.destroyImageView(device_, img.view, nullptr);
        if (img.image) vk_.destroyImage(device_, img.image, nullptr);
        if (img.memory) vk_.freeMemory(device_, img.memory, nullptr);
        img = {};
    }

    void destroyBuffer(GpuBuffer& buf) {
        if (device_ == VK_NULL_HANDLE) return;
        if (buf.buffer) vk_.destroyBuffer(device_, buf.buffer, nullptr);
        if (buf.memory) vk_.freeMemory(device_, buf.memory, nullptr);
        buf = {};
    }

    void destroyImagesAndBuffers() {
        destroyImage(featA_);
        destroyImage(featB_);
        destroyImage(halfA_);
        destroyImage(halfB_);
        destroyImage(quarterA_);
        destroyImage(quarterB_);
        destroyImage(eighthA_);
        destroyImage(eighthB_);
        destroyImage(flowEighth_);
        destroyImage(flowQuarter_);
        destroyImage(flowRaw_);
        destroyImage(flowRefined_);
        destroyImage(flowWarped_);
        destroyImage(occConf_);
        destroyImage(synthImg_);
        destroyBuffer(tileStatsBuf_);
        destroyBuffer(camMotionBuf_);
    }

    static VkImageMemoryBarrier barrier(GpuImage& img, VkImageLayout newLayout) {
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.oldLayout = img.layout;
        b.newLayout = newLayout;
        b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = img.image;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        b.srcAccessMask = (img.layout == VK_IMAGE_LAYOUT_UNDEFINED) ? 0 : (VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT);
        b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        img.layout = newLayout;
        return b;
    }

    static VkBufferMemoryBarrier bufBarrier(VkBuffer buf,
                                              VkAccessFlags srcAccess = VK_ACCESS_SHADER_WRITE_BIT,
                                              VkAccessFlags dstAccess = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT) {
        VkBufferMemoryBarrier b{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        b.srcAccessMask = srcAccess;
        b.dstAccessMask = dstAccess;
        b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.buffer = buf;
        b.offset = 0;
        b.size = VK_WHOLE_SIZE;
        return b;
    }

    void dispatchCameraWarpStages(VkCommandBuffer cmd, bool runCamWarp, const QwTimestampHook* ts) {
        const float flowUvSX = float(procHalfW_) / float(std::max(1u, halfW_));
        const float flowUvSY = float(procHalfH_) / float(std::max(1u, halfH_));
        const float flowUvMX = (float(procHalfW_) - 0.5f) / float(std::max(1u, halfW_));
        const float flowUvMY = (float(procHalfH_) - 0.5f) / float(std::max(1u, halfH_));
        const float occUvSX = float(procWidth_) / float(std::max(1u, allocW_));
        const float occUvSY = float(procHeight_) / float(std::max(1u, allocH_));
        const float occUvMX = (float(procWidth_) - 0.5f) / float(std::max(1u, allocW_));
        const float occUvMY = (float(procHeight_) - 0.5f) / float(std::max(1u, allocH_));
        const float flowScaleX = float(width_) / float(std::max(1u, procHalfW_));
        const float flowScaleY = float(height_) / float(std::max(1u, procHalfH_));

        // AUD-05 / QW-03: run scene-cut luma reduction on every pair even when Camera Warp is OFF.
        // When runCamWarp == false, minPixConf = -1.0f skips flow/occ reads in qw_cam_reduce.comp
        // and enabled = 0.0f zeroes camMotion while still writing sceneInfo.xy in qw_cam_finalize.comp.
        {
            cachedCamWarpZeroed_ = !runCamWarp;
            bindSet(5, {flowRefined_.view, occConf_.view, halfA_.view, halfB_.view}, {}, {tileStatsBuf_.buffer});
            struct {
                uint32_t hw, hh, gx;
                float minPixConf;
                float flowSX, flowSY, flowMX, flowMY;
                float occSX, occSY, occMX, occMY;
                float flowScaleX, flowScaleY;
            } p5{procHalfW_, procHalfH_, tileGroupsX_, runCamWarp ? 0.60f : -1.0f,
                 flowUvSX, flowUvSY, flowUvMX, flowUvMY,
                 occUvSX, occUvSY, occUvMX, occUvMY,
                 flowScaleX, flowScaleY};
            dispatchStage(cmd, 5, procHalfW_, procHalfH_, &p5, sizeof(p5));

            VkBufferMemoryBarrier bb1 = bufBarrier(tileStatsBuf_.buffer, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
            vk_.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                   0, 0, nullptr, 1, &bb1, 0, nullptr);

            // AUD-10: synchronize prior compute reads/writes on camMotionBuf_ before stage 6 writes it.
            VkBufferMemoryBarrier bbPre6 = bufBarrier(camMotionBuf_.buffer,
                                                      VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                                                      VK_ACCESS_SHADER_WRITE_BIT);
            vk_.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                   0, 0, nullptr, 1, &bbPre6, 0, nullptr);

            // Stage 6: GPU 2-pass IRLS outlier-rejecting finalize + scene-cut detection -> camMotionBuf_
            bindSet(6, {}, {}, {tileStatsBuf_.buffer, camMotionBuf_.buffer});
            struct {
                uint32_t tileCount;
                float minConf, maxCorr, enabled;
                float sceneCutThreshold;
                float outlierThresh;
            } p6{tileCount_, config.cameraWarpMinConfidence, config.cameraWarpMaxCorrectionPx,
                 runCamWarp ? 1.0f : 0.0f, config.sceneCutThreshold, 2.5f};
            vk_.cmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelines_[6]);
            vk_.cmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeLayouts_[6], 0, 1, &descSets_[6], 0, nullptr);
            vk_.cmdPushConstants(cmd, pipeLayouts_[6], VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(p6), &p6);
            vk_.cmdDispatch(cmd, 1, 1, 1);

            VkBufferMemoryBarrier bb2 = bufBarrier(camMotionBuf_.buffer, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
            vk_.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                   0, 0, nullptr, 1, &bb2, 0, nullptr);
            if (runCamWarp) ++camReducePasses;
            else ++sceneCutReducePasses;
        }
        if (ts) ts->mark(cmd, 1); // end of camera reduction

        if (!runCamWarp) {
            if (ts) ts->mark(cmd, 2);
            return; // synthesis samples the already readable refined flow directly
        }
        // Stage 7: Camera Warp regularization
        bindSet(7, {flowRefined_.view, occConf_.view}, {flowWarped_.view}, {camMotionBuf_.buffer});
        struct {
            uint32_t w, h;
            float maxCorr, enabled;
            float flowSX, flowSY, flowMX, flowMY;
            float occSX, occSY, occMX, occMY;
            float flowScaleX, flowScaleY;
        } p7{
            procHalfW_, procHalfH_, config.cameraWarpMaxCorrectionPx, runCamWarp ? 1.0f : 0.0f,
            flowUvSX, flowUvSY, flowUvMX, flowUvMY,
            occUvSX, occUvSY, occUvMX, occUvMY,
            flowScaleX, flowScaleY
        };
        dispatchStage(cmd, 7, procHalfW_, procHalfH_, &p7, sizeof(p7));
        if (ts) ts->mark(cmd, 2); // end of camera warp

        VkImageMemoryBarrier bFinalFlow = barrier(flowWarped_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        vk_.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               0, 0, nullptr, 0, nullptr, 1, &bFinalFlow);
    }

    void bindSet(unsigned stage,
                 std::initializer_list<VkImageView> sampled,
                 std::initializer_list<VkImageView> storageImg,
                 std::initializer_list<VkBuffer> ssbos) {
        bindSetTo(descSets_[stage], sampled, storageImg, ssbos);
    }

    struct CachedDescBinding {
        VkDescriptorSet set = VK_NULL_HANDLE;
        uint8_t sc = 0, st = 0, ss = 0;
        std::array<VkImageView, 6> imgs{};
        std::array<VkBuffer, 6> bufs{};
    };
    std::vector<CachedDescBinding> descCache_{};

    void bindSetTo(VkDescriptorSet dstSet,
                   std::initializer_list<VkImageView> sampled,
                   std::initializer_list<VkImageView> storageImg,
                   std::initializer_list<VkBuffer> ssbos) {
        // Largest layout is synthesis (four sampled, one storage, one SSBO).
        constexpr size_t capacity = 6;
        if (sampled.size()+storageImg.size()+ssbos.size()>capacity)
            throw std::logic_error("QW descriptor capacity exceeded");
        CachedDescBinding key{};
        key.set = dstSet;
        key.sc = static_cast<uint8_t>(sampled.size());
        key.st = static_cast<uint8_t>(storageImg.size());
        key.ss = static_cast<uint8_t>(ssbos.size());
        size_t ki = 0;
        for (VkImageView v : sampled) key.imgs[ki++] = v;
        for (VkImageView v : storageImg) key.imgs[ki++] = v;
        size_t kb = 0;
        for (VkBuffer b : ssbos) key.bufs[kb++] = b;
        for (const auto& entry : descCache_) {
            if (entry.set == key.set) {
                if (entry.sc == key.sc && entry.st == key.st && entry.ss == key.ss &&
                    entry.imgs == key.imgs && entry.bufs == key.bufs) {
                    ++descriptorCacheHits;
                    return;
                }
                break;
            }
        }
        std::array<VkDescriptorImageInfo,capacity> imgInfos{};
        size_t imageIndex=0, bufferIndex=0;
        for (VkImageView v : sampled) {
            imgInfos[imageIndex++]={sampler_, v, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        }
        for (VkImageView v : storageImg) {
            imgInfos[imageIndex++]={VK_NULL_HANDLE, v, VK_IMAGE_LAYOUT_GENERAL};
        }
        std::array<VkDescriptorBufferInfo,capacity> bufInfos{};
        for (VkBuffer b : ssbos) {
            bufInfos[bufferIndex++]={b, 0, VK_WHOLE_SIZE};
        }

        const uint32_t sc = static_cast<uint32_t>(sampled.size());
        const uint32_t st = static_cast<uint32_t>(storageImg.size());
        const uint32_t total = sc + st + static_cast<uint32_t>(ssbos.size());
        std::array<VkWriteDescriptorSet,capacity> writes{};

        for (uint32_t i = 0; i < total; ++i) {
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = dstSet;
            writes[i].dstBinding = i;
            writes[i].descriptorCount = 1;
            if (i < sc) {
                writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                writes[i].pImageInfo = &imgInfos[i];
            } else if (i < sc + st) {
                writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
                writes[i].pImageInfo = &imgInfos[i];
            } else {
                writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                writes[i].pBufferInfo = &bufInfos[i - (sc + st)];
            }
        }
        vk_.updateDescriptorSets(device_, total, writes.data(), 0, nullptr);
        ++descriptorUpdateCount;
        bool replaced = false;
        for (auto& entry : descCache_) {
            if (entry.set == key.set) { entry = key; replaced = true; break; }
        }
        if (!replaced) descCache_.push_back(key);
    }

    void dispatchStage(VkCommandBuffer cmd, unsigned stage, uint32_t w, uint32_t h,
                       const void* pushData, uint32_t pushSize) {
        dispatchStageWithSet(cmd, stage, descSets_[stage], w, h, pushData, pushSize);
    }

    void dispatchStageWithSet(VkCommandBuffer cmd, unsigned stage, VkDescriptorSet set,
                              uint32_t w, uint32_t h, const void* pushData, uint32_t pushSize) {
        vk_.cmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelines_[stage]);
        vk_.cmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeLayouts_[stage], 0, 1, &set, 0, nullptr);
        if (pushData && pushSize > 0) {
            vk_.cmdPushConstants(cmd, pipeLayouts_[stage], VK_SHADER_STAGE_COMPUTE_BIT, 0, pushSize, pushData);
        }
        vk_.cmdDispatch(cmd, (w + 15) / 16, (h + 15) / 16, 1);
    }
};

} // namespace qw
