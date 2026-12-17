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

    ~QwVulkanEngine() { shutdown(); }

    bool isAvailable() const noexcept { return initialized_; }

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
            {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 40},
            {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 18},
            {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 8}
        }};
        VkDescriptorPoolCreateInfo dpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpci.maxSets = kStageCount + 4;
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

            VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, 32};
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

        VkDescriptorSetAllocateInfo dsaiB{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        dsaiB.descriptorPool = descPool_;
        dsaiB.descriptorSetCount = 1;
        dsaiB.pSetLayouts = &setLayouts_[1];
        if (vk_.allocateDescriptorSets(device_, &dsaiB, &descSetPyramidB_) != VK_SUCCESS) {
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
        halfW_ = std::max(1u, w / 2);
        halfH_ = std::max(1u, h / 2);
        tileGroupsX_ = (halfW_ + 15) / 16;
        tileGroupsY_ = (halfH_ + 15) / 16;
        tileCount_ = std::max(1u, tileGroupsX_ * tileGroupsY_);

        const VkImageUsageFlags rwUsage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        bool ok = createImage(featA_, width_, height_, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage) &&
                  createImage(featB_, width_, height_, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage) &&
                  createImage(halfA_, halfW_, halfH_, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage) &&
                  createImage(halfB_, halfW_, halfH_, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage) &&
                  createImage(flowRaw_, halfW_, halfH_, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage) &&
                  createImage(flowRefined_, halfW_, halfH_, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage) &&
                  createImage(flowWarped_, halfW_, halfH_, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage) &&
                  createImage(occConf_, width_, height_, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage) &&
                  createImage(synthImg_, width_, height_, VK_FORMAT_R8G8B8A8_UNORM, rwUsage) &&
                  createBuffer(tileStatsBuf_, VkDeviceSize(tileCount_) * 32) &&
                  createBuffer(camMotionBuf_, 64);
        if (!ok) {
            destroyImagesAndBuffers();
            return false;
        }
        cachedPairAId = cachedPairBId = 0;
        pairPrepared = false;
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

        std::array<VkImageMemoryBarrier, 7> initBarriers{};
        GpuImage* targets[7] = {&featA_, &featB_, &halfA_, &halfB_, &flowRaw_, &flowRefined_, &occConf_};
        for (size_t i = 0; i < 7; ++i) {
            initBarriers[i] = barrier(*targets[i], VK_IMAGE_LAYOUT_GENERAL);
        }
        vk_.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               0, 0, nullptr, 0, nullptr, 7, initBarriers.data());

        // Stage 0: Prepare
        bindSet(0, {viewA, viewB}, {featA_.view, featB_.view}, {});
        struct { uint32_t w, h; float hud, pad; } p0{width_, height_, config.hudDiffThreshold, 0.0f};
        dispatchStage(cmd, 0, width_, height_, &p0, sizeof(p0));

        VkImageMemoryBarrier bFeat[2] = {
            barrier(featA_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL),
            barrier(featB_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
        };
        vk_.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               0, 0, nullptr, 0, nullptr, 2, bFeat);

        // Stage 1: Pyramid downsample A & B using separate descriptor sets (no update hazard)
        struct { uint32_t w, h; } p1{halfW_, halfH_};
        bindSetTo(descSets_[1], {featA_.view}, {halfA_.view}, {});
        dispatchStageWithSet(cmd, 1, descSets_[1], halfW_, halfH_, &p1, sizeof(p1));
        bindSetTo(descSetPyramidB_, {featB_.view}, {halfB_.view}, {});
        dispatchStageWithSet(cmd, 1, descSetPyramidB_, halfW_, halfH_, &p1, sizeof(p1));

        VkImageMemoryBarrier bHalf[2] = {
            barrier(halfA_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL),
            barrier(halfB_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
        };
        vk_.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               0, 0, nullptr, 0, nullptr, 2, bHalf);

        // Stage 2: Bidirectional motion estimation
        bindSet(2, {halfA_.view, halfB_.view, halfA_.view}, {flowRaw_.view}, {});
        struct { uint32_t w, h; int32_t r; uint32_t hasCoarse; } p2{halfW_, halfH_, config.motionSearchRadius, 0u};
        dispatchStage(cmd, 2, halfW_, halfH_, &p2, sizeof(p2));

        VkImageMemoryBarrier bFlowRaw = barrier(flowRaw_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        vk_.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               0, 0, nullptr, 0, nullptr, 1, &bFlowRaw);

        // Stage 3: Motion refinement
        bindSet(3, {halfA_.view, halfB_.view, flowRaw_.view}, {flowRefined_.view}, {});
        dispatchStage(cmd, 3, halfW_, halfH_, &p1, sizeof(p1));

        VkImageMemoryBarrier bFlowRef = barrier(flowRefined_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        vk_.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               0, 0, nullptr, 0, nullptr, 1, &bFlowRef);

        // Stage 4: Occlusion & confidence
        bindSet(4, {featA_.view, featB_.view, flowRefined_.view}, {occConf_.view}, {});
        struct { uint32_t w, h; } p4{width_, height_};
        dispatchStage(cmd, 4, width_, height_, &p4, sizeof(p4));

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

        // Stage 8: Arbitrary-phase synthesis + phase-dependent bounded camera compensation
        bindSet(8, {viewA, viewB, lastCameraWarpDispatched ? flowWarped_.view : flowRefined_.view, occConf_.view}, {synthImg_.view}, {camMotionBuf_.buffer});
        struct { uint32_t w, h; float phase, flowScale; uint32_t sceneCut; float maxCorr; } p8{
            width_, height_, std::clamp(phase, 0.01f, 0.99f), 2.0f, sceneCut ? 1u : 0u, config.cameraWarpMaxCorrectionPx
        };
        dispatchStage(cmd, 8, width_, height_, &p8, sizeof(p8));

        VkImageMemoryBarrier bSynthRead = barrier(synthImg_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        vk_.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               0, 0, nullptr, 0, nullptr, 1, &bSynthRead);

        // Stage 9: Anti-ghosting reconstruction into caller-owned dstView (already GENERAL)
        bindSet(9, {synthImg_.view, viewA, viewB, occConf_.view}, {dstView}, {});
        struct { uint32_t w, h; float phase, clampStrength; } p9{
            width_, height_, p8.phase, config.antiGhostStrength
        };
        dispatchStage(cmd, 9, width_, height_, &p9, sizeof(p9));
        ++synthesisPasses;
        return true;
    }

    void invalidatePair() {
        cachedPairAId = cachedPairBId = 0;
        pairPrepared = false;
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
        width_ = height_ = 0;
    }

private:
    VkPhysicalDevice phys_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    Dispatch vk_{};
    bool initialized_ = false;
    uint32_t width_ = 0, height_ = 0, halfW_ = 0, halfH_ = 0;
    uint32_t tileGroupsX_ = 0, tileGroupsY_ = 0, tileCount_ = 0;

    VkSampler sampler_ = VK_NULL_HANDLE;
    VkDescriptorPool descPool_ = VK_NULL_HANDLE;
    std::array<VkDescriptorSetLayout, kStageCount> setLayouts_{};
    std::array<VkPipelineLayout, kStageCount> pipeLayouts_{};
    std::array<VkPipeline, kStageCount> pipelines_{};
    std::array<VkDescriptorSet, kStageCount> descSets_{};
    VkDescriptorSet descSetPyramidB_ = VK_NULL_HANDLE;

    GpuImage featA_{}, featB_{}, halfA_{}, halfB_{};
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

    static VkBufferMemoryBarrier bufBarrier(VkBuffer buf, VkAccessFlags srcAccess = VK_ACCESS_SHADER_WRITE_BIT) {
        VkBufferMemoryBarrier b{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        b.srcAccessMask = srcAccess;
        b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.buffer = buf;
        b.offset = 0;
        b.size = VK_WHOLE_SIZE;
        return b;
    }

    void dispatchCameraWarpStages(VkCommandBuffer cmd, bool runCamWarp, const QwTimestampHook* ts) {
        if (runCamWarp) {
            // Stage 5: GPU tile parallel reduction (half-res flow + occ + luma diff)
            bindSet(5, {flowRefined_.view, occConf_.view, halfA_.view, halfB_.view}, {}, {tileStatsBuf_.buffer});
            struct { uint32_t hw, hh, gx; float minPixConf; } p5{halfW_, halfH_, tileGroupsX_, 0.60f};
            dispatchStage(cmd, 5, halfW_, halfH_, &p5, sizeof(p5));

            VkBufferMemoryBarrier bb1 = bufBarrier(tileStatsBuf_.buffer);
            vk_.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                   0, 0, nullptr, 1, &bb1, 0, nullptr);

            // Stage 6: GPU 2-pass IRLS outlier-rejecting finalize + scene-cut detection -> camMotionBuf_
            bindSet(6, {}, {}, {tileStatsBuf_.buffer, camMotionBuf_.buffer});
            struct {
                uint32_t tileCount;
                float minConf, maxCorr, enabled;
                float sceneCutThreshold;
                float outlierThresh;
            } p6{tileCount_, config.cameraWarpMinConfidence, config.cameraWarpMaxCorrectionPx, 1.0f, config.sceneCutThreshold, 2.5f};
            vk_.cmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelines_[6]);
            vk_.cmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeLayouts_[6], 0, 1, &descSets_[6], 0, nullptr);
            vk_.cmdPushConstants(cmd, pipeLayouts_[6], VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(p6), &p6);
            vk_.cmdDispatch(cmd, 1, 1, 1);

            VkBufferMemoryBarrier bb2 = bufBarrier(camMotionBuf_.buffer);
            vk_.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                   0, 0, nullptr, 1, &bb2, 0, nullptr);
            ++camReducePasses;
        } else {
            // Clear camMotionBuf_ (camMotion + sceneInfo) so qw_camera_warp and qw_synthesize see activeFlag = 0.0
            vk_.cmdFillBuffer(cmd, camMotionBuf_.buffer, 0, 32, 0u);
            VkBufferMemoryBarrier bbZero = bufBarrier(camMotionBuf_.buffer, VK_ACCESS_TRANSFER_WRITE_BIT);
            vk_.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                   0, 0, nullptr, 1, &bbZero, 0, nullptr);
        }
        if (ts) ts->mark(cmd, 1); // end of camera reduction

        if (!runCamWarp) {
            if (ts) ts->mark(cmd, 2);
            return; // synthesis samples the already readable refined flow directly
        }
        // Stage 7: Camera Warp regularization
        bindSet(7, {flowRefined_.view, occConf_.view}, {flowWarped_.view}, {camMotionBuf_.buffer});
        struct { uint32_t w, h; float maxCorr, enabled; } p7{
            halfW_, halfH_, config.cameraWarpMaxCorrectionPx, runCamWarp ? 1.0f : 0.0f
        };
        dispatchStage(cmd, 7, halfW_, halfH_, &p7, sizeof(p7));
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

    void bindSetTo(VkDescriptorSet dstSet,
                   std::initializer_list<VkImageView> sampled,
                   std::initializer_list<VkImageView> storageImg,
                   std::initializer_list<VkBuffer> ssbos) {
        // Largest layout is synthesis (four sampled, one storage, one SSBO).
        constexpr size_t capacity = 6;
        if (sampled.size()+storageImg.size()+ssbos.size()>capacity)
            throw std::logic_error("QW descriptor capacity exceeded");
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
