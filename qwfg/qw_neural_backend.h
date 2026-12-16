// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
#include <memory>

namespace qw {

// Future QW Neural infrastructure interface.
// Designed for an independently trained interpolation model supporting:
// - Reusable motion features computed once per source frame pair
// - Arbitrary interpolation phases t in (0, 1)
// - GPU-resident input/output handles (zero host readback)
// No external AI models, weights, or inference runtimes are bundled here.

struct NeuralMotionFeatures {
    uint64_t frameAId = 0;
    uint64_t frameBId = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint64_t featureImageHandleA = 0;   // Opaque VkImage / GPU handle
    uint64_t featureImageHandleB = 0;
    uint64_t flowImageHandle = 0;       // Bidirectional flow (RG=fwd, BA=bwd)
    uint64_t occlusionImageHandle = 0;  // Confidence / occlusion / HUD mask
    bool valid = false;
};

struct NeuralSynthesisRequest {
    uint64_t cmdBufferHandle = 0;       // Opaque VkCommandBuffer handle
    uint64_t inputImageA = 0;           // GPU-resident source A
    uint64_t inputImageB = 0;           // GPU-resident source B
    uint64_t outputImage = 0;           // GPU-resident synthesized output
    const NeuralMotionFeatures* features = nullptr;
    float phase = 0.5f;                 // Arbitrary phase in (0, 1)
    bool sceneCut = false;
};

struct NeuralSynthesisResult {
    bool executed = false;
    bool supported = false;
    int64_t gpuCostUs = -1;
};

class INeuralInterpolatorBackend {
public:
    virtual ~INeuralInterpolatorBackend() = default;
    virtual const char* backendName() const noexcept = 0;
    virtual bool supported() const noexcept = 0;
    virtual bool initialize(uint32_t width, uint32_t height) = 0;
    virtual void shutdown() = 0;
    virtual bool extractPairFeatures(uint64_t cmdBufferHandle,
                                     uint64_t inputImageA,
                                     uint64_t inputImageB,
                                     uint64_t frameAId,
                                     uint64_t frameBId,
                                     NeuralMotionFeatures& outFeatures) = 0;
    virtual NeuralSynthesisResult synthesize(const NeuralSynthesisRequest& req) = 0;
};

class NullNeuralBackend final : public INeuralInterpolatorBackend {
public:
    const char* backendName() const noexcept override { return "null_neural_stub"; }
    bool supported() const noexcept override { return false; }
    bool initialize(uint32_t, uint32_t) override { return false; }
    void shutdown() override {}
    bool extractPairFeatures(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                             NeuralMotionFeatures& outFeatures) override {
        outFeatures = {};
        return false;
    }
    NeuralSynthesisResult synthesize(const NeuralSynthesisRequest&) override {
        return {false, false, -1};
    }
};

} // namespace qw
