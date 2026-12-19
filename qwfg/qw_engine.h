// SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace qw {

enum class MultiplierMode : uint8_t {
    dynamic2x = 0, // Default: up to 1 generated frame per interval
    dynamic3x = 1, // Experimental: up to 2 generated frames per interval
    dynamic4x = 2  // Experimental: up to 3 generated frames per interval
};

inline unsigned maxGeneratedForMode(MultiplierMode m) {
    switch (m) {
        case MultiplierMode::dynamic2x: return 1;
        case MultiplierMode::dynamic3x: return 2;
        case MultiplierMode::dynamic4x: return 3;
    }
    return 1;
}

inline unsigned multiplierFactor(MultiplierMode m) {
    return maxGeneratedForMode(m) + 1;
}

inline const char* multiplierModeName(MultiplierMode m) {
    switch (m) {
        case MultiplierMode::dynamic2x: return "dynamic_2x";
        case MultiplierMode::dynamic3x: return "dynamic_3x_exp";
        case MultiplierMode::dynamic4x: return "dynamic_4x_exp";
    }
    return "dynamic_2x";
}

enum class GenRejectReason : uint8_t {
    none = 0,
    budgetHold = 1,
    deadlineTooTight = 2,
    realWaiting = 3,
    lateGpu = 4,
    staleEpoch = 5,
    noCredit = 6,
    sceneCut = 7,
    refreshLimited = 8,
    flightRingFull = 9
};

inline const char* genRejectReasonName(GenRejectReason r) {
    switch (r) {
        case GenRejectReason::none: return "none";
        case GenRejectReason::budgetHold: return "budget_hold";
        case GenRejectReason::deadlineTooTight: return "deadline_tight";
        case GenRejectReason::realWaiting: return "real_waiting";
        case GenRejectReason::lateGpu: return "late_gpu";
        case GenRejectReason::staleEpoch: return "stale_epoch";
        case GenRejectReason::noCredit: return "no_credit";
        case GenRejectReason::sceneCut: return "scene_cut";
        case GenRejectReason::refreshLimited: return "refresh_limited";
        case GenRejectReason::flightRingFull: return "flight_ring_full";
    }
    return "none";
}

enum class CameraWarpState : uint8_t {
    off = 0,
    requested = 1,
    dispatched = 2,
    confirmedActive = 3,
    fallback = 4,
    unknown = 5
};

inline const char* cameraWarpStateName(CameraWarpState s) {
    switch (s) {
        case CameraWarpState::off: return "off";
        case CameraWarpState::requested: return "requested";
        case CameraWarpState::dispatched: return "dispatched";
        case CameraWarpState::confirmedActive: return "confirmed_active";
        case CameraWarpState::fallback: return "fallback";
        case CameraWarpState::unknown: return "unknown";
    }
    return "unknown";
}

enum class CameraWarpFallbackReason : uint8_t {
    none = 0,
    disabled = 1,
    sceneCut = 2,
    lowConfidence = 3,
    staticScene = 4,
    gpuOverload = 5,
    noMotion = 6,
    unavailable = 7
};

inline const char* cameraWarpFallbackName(CameraWarpFallbackReason r) {
    switch (r) {
        case CameraWarpFallbackReason::none: return "none";
        case CameraWarpFallbackReason::disabled: return "disabled";
        case CameraWarpFallbackReason::sceneCut: return "scene_cut";
        case CameraWarpFallbackReason::lowConfidence: return "low_confidence";
        case CameraWarpFallbackReason::staticScene: return "static_scene";
        case CameraWarpFallbackReason::gpuOverload: return "gpu_overload";
        case CameraWarpFallbackReason::noMotion: return "no_motion";
        case CameraWarpFallbackReason::unavailable: return "unavailable";
    }
    return "disabled";
}

struct QwEngineConfig {
    MultiplierMode multiplier = MultiplierMode::dynamic2x;
    bool experimentalCameraWarp = false; // Disabled by default
    float cameraWarpMaxCorrectionPx = 24.0f;
    float cameraWarpMinConfidence = 0.65f;
    float sceneCutThreshold = 0.40f; // Proven baseline; tune only with real gameplay luma logs (QW-R4)
    float hudDiffThreshold = 0.04f;
    float antiGhostStrength = 0.65f;
    int motionSearchRadius = 4;      // Exhaustive radius at coarsest level (or single-level fallback)
    int pyramidRefineRadius = 2;     // Local refinement radius at seeded L2/L1 pyramid levels (r=1 when confident)
    bool usePyramidMotion = true;    // Alpha 5.3: 3-level pyramid (L3 -> L2 -> L1) with static early-out & adaptive refine
    bool useFixedPixelBudget = true; // Alpha 5.3: cap internal motion-est pixel count instead of pure percentage scaling
    uint32_t motionPixelBudget = 960u * 540u; // ~518,400 px budget for predictable 1080p/1440p/4K cost
    bool refineBackwardFlow = true;  // AUD-04: symmetric Gauss-Newton sub-pixel refinement on backward flow
    bool useGuardedTwoStepFallback = false; // Keep defective 33-candidate mode strictly opt-in off by default
};

struct QwPairAnalysis {
    uint64_t frameAId = 0;
    uint64_t frameBId = 0;
    bool valid = false;
    bool sceneCut = false;
    bool staticScene = false;
    float globalMotionX = 0.0f;
    float globalMotionY = 0.0f;
    float cameraConfidence = 0.0f;
    bool cameraWarpActive = false;
    CameraWarpFallbackReason cameraWarpFallback = CameraWarpFallbackReason::disabled;
    float meanConfidence = 0.0f;
    float occlusionRatio = 0.0f;
    float hudProtectionRatio = 0.0f;
    uint64_t motionReuseCount = 0;
};

// Alpha 5.2: Real QW Engine adaptive processing resolution controller.
// Scales only internal feature/pyramid/motion/occlusion passes while keeping
// output synthesis at full display resolution. Reuses pre-allocated full-res
// GPU textures via sub-rectangle push constants (zero reallocation on switch).
struct AdaptiveResolutionControl {
    static constexpr float kMinScale = 0.25f; // Alpha 5.3 Rev 3: allows 4K -> 960x540 (518,400 px) exact budget
    static constexpr size_t kTierCount = 5;
    static constexpr std::array<float, kTierCount> kScales = {1.00f, 0.85f, 0.75f, 0.67f, 0.50f};
    static constexpr int64_t kMinDwellUs = 2000000;      // 2 s min dwell between switches
    static constexpr unsigned kCoolToStepUp = 45;        // sustained healthy jobs before step up

    size_t tier = 0; // 0 = 1.00x (full), 4 = 0.50x (half)
    unsigned hot = 0;
    unsigned cool = 0;
    uint32_t missMask = 0;
    uint32_t tightMask = 0;
    int64_t lastSwitchAtUs = 0;
    int64_t lastCompletionUs = 0;
    uint64_t switchCount = 0;
    const char* lastReason = "initial_full";

    void reset() { *this = {}; }

    float currentScale() const { return kScales[std::min(tier, kTierCount - 1)]; }
    bool canStepDown() const { return tier + 1 < kTierCount; }

    static constexpr uint32_t kMinDim = 16u;
    static constexpr uint32_t kMinPixelBudget = kMinDim * kMinDim; // 256 px absolute minimum

    struct ProcessingPlan {
        float requestedScale = 1.0f;
        float budgetScale = 1.0f;
        float effectiveScale = 1.0f;
        float actualScaleX = 1.0f;
        float actualScaleY = 1.0f;
        uint32_t procW = 16u;
        uint32_t procH = 16u;
    };

    static uint32_t alignEvenDim(uint32_t v, uint32_t maxV) {
        const uint32_t cap = std::max<uint32_t>(kMinDim, maxV);
        const uint32_t clamped = std::max<uint32_t>(kMinDim, std::min(cap, v));
        const uint32_t even = clamped & ~1u;
        return std::max<uint32_t>(kMinDim, even);
    }

    static void alignedDimensions(uint32_t outW, uint32_t outH, float scale,
                                  uint32_t& procW, uint32_t& procH) {
        const float clamped = std::clamp(scale, kMinScale, 1.00f);
        if (outW <= kMinDim || outH <= kMinDim) {
            procW = std::max<uint32_t>(1u, outW);
            procH = std::max<uint32_t>(1u, outH);
            return;
        }
        if (clamped >= 0.999f) {
            procW = outW;
            procH = outH;
            return;
        }
        procW = alignEvenDim(static_cast<uint32_t>(std::lround(static_cast<double>(outW) * clamped)), outW);
        procH = alignEvenDim(static_cast<uint32_t>(std::lround(static_cast<double>(outH) * clamped)), outH);
    }

    // Alpha 5.3: Fixed pixel-budget scale & dimensions for predictable motion-est cost
    // across 1080p, 1440p, and 4K displays without collapsing output synthesis resolution.
    static float fixedBudgetScale(uint32_t outW, uint32_t outH, uint32_t pixelBudget) {
        const double total = double(outW) * double(outH);
        if (total <= 0.0 || pixelBudget == 0u || total <= double(pixelBudget)) return 1.00f;
        const uint32_t safeBudget = std::max<uint32_t>(kMinPixelBudget, pixelBudget);
        return std::clamp(static_cast<float>(std::sqrt(double(safeBudget) / total)), kMinScale, 1.00f);
    }

    // Alpha 5.3 Rev 4 (M-02): Guarantee even alignment >= 16x16 and procW * procH <= max(256, pixelBudget),
    // safely handling odd dimensions (e.g., 17 -> 16 instead of 15) and tiny/invalid budgets.
    static void clampDimsToPixelBudget(uint32_t outW, uint32_t outH, uint32_t pixelBudget,
                                       uint32_t& procW, uint32_t& procH) {
        if (pixelBudget == 0u) return;
        const uint32_t safeBudget = std::max<uint32_t>(kMinPixelBudget, pixelBudget);
        if (outW >= kMinDim && outH >= kMinDim) {
            procW = alignEvenDim(procW, outW);
            procH = alignEvenDim(procH, outH);
        }
        if (uint64_t(procW) * uint64_t(procH) <= uint64_t(safeBudget)) return;
        const double aspect = (outH > 0u) ? (double(outW) / double(outH)) : 16.0 / 9.0;
        while (uint64_t(procW) * uint64_t(procH) > uint64_t(safeBudget) &&
               (procW > kMinDim || procH > kMinDim)) {
            const double curAspect = (procH > 0u) ? (double(procW) / double(procH)) : aspect;
            if (procW > kMinDim && (procH <= kMinDim || curAspect >= aspect)) {
                procW = std::max<uint32_t>(kMinDim, (procW - 2u) & ~1u);
            } else if (procH > kMinDim) {
                procH = std::max<uint32_t>(kMinDim, (procH - 2u) & ~1u);
            }
        }
    }

    static ProcessingPlan computeProcessingPlan(uint32_t outW, uint32_t outH, float requestedScale,
                                                bool useFixedPixelBudget, uint32_t pixelBudget) {
        ProcessingPlan plan{};
        plan.requestedScale = std::clamp(requestedScale, kMinScale, 1.00f);
        plan.budgetScale = (useFixedPixelBudget && pixelBudget > 0u)
            ? fixedBudgetScale(outW, outH, pixelBudget)
            : 1.00f;
        plan.effectiveScale = std::min(plan.requestedScale, plan.budgetScale);
        alignedDimensions(outW, outH, plan.effectiveScale, plan.procW, plan.procH);
        if (useFixedPixelBudget && pixelBudget > 0u) {
            clampDimsToPixelBudget(outW, outH, pixelBudget, plan.procW, plan.procH);
        }
        plan.actualScaleX = outW > 0u ? static_cast<float>(plan.procW) / static_cast<float>(outW) : 1.0f;
        plan.actualScaleY = outH > 0u ? static_cast<float>(plan.procH) / static_cast<float>(outH) : 1.0f;
        return plan;
    }

    static void fixedBudgetDimensions(uint32_t outW, uint32_t outH, uint32_t pixelBudget,
                                      uint32_t& procW, uint32_t& procH) {
        const auto plan = computeProcessingPlan(outW, outH, 1.00f, true, pixelBudget);
        procW = plan.procW;
        procH = plan.procH;
    }

    // Rev 4: True only if stepping down from current tier actually reduces processing dimensions
    // under the active fixed pixel budget (prevents NO-OP tiers from deferring Compat fallback).
    bool hasEffectiveLowerTier(uint32_t outW, uint32_t outH, bool useFixedPixelBudget, uint32_t pixelBudget) const {
        if (tier + 1 >= kTierCount) return false;
        const auto cur = computeProcessingPlan(outW, outH, currentScale(), useFixedPixelBudget, pixelBudget);
        for (size_t t = tier + 1; t < kTierCount; ++t) {
            const auto nxt = computeProcessingPlan(outW, outH, kScales[t], useFixedPixelBudget, pixelBudget);
            if (nxt.procW < cur.procW || nxt.procH < cur.procH) return true;
        }
        return false;
    }

    static size_t tierForScale(float scale) {
        size_t best = 0;
        for (size_t i = 0; i < kTierCount; ++i) {
            if (kScales[i] <= scale + 0.01f) { best = i; break; }
            best = i;
        }
        return best;
    }

    static unsigned popcount16(uint32_t m) {
        unsigned c = 0;
        for (unsigned i = 0; i < 16; ++i) c += (m >> i) & 1u;
        return c;
    }

    uint64_t prepObservations = 0;
    uint64_t reusedObservations = 0;
    double lastGpuMs = 0.0;
    double lastCompletionResidualMs = 0.0; // fenceMs - gpuMs; includes scheduling/CPU/driver/contention (not pure GPU queue wait)

    // Observe a completed QW Engine job. Returns true if processing tier changed.
    // QW-R5: motionReused=true marks inexpensive synthesis-only phases so they never
    // inflate recovery headroom (cool counter) ahead of expensive motion prep passes.
    bool observe(double gpuMs, double fenceMs, double requestMs, double budgetMs,
                 bool delivered, int64_t endUs, bool motionReused = false) {
        if (endUs <= 0) return false;
        if (!lastCompletionUs || endUs <= lastCompletionUs || endUs - lastCompletionUs > 1500000) {
            missMask = tightMask = 0;
            hot = cool = 0;
        }
        lastCompletionUs = endUs;

        const bool valid = std::isfinite(gpuMs) && gpuMs > 0.0 &&
                           std::isfinite(fenceMs) && fenceMs >= 0.0 &&
                           std::isfinite(requestMs) && requestMs > 0.0 &&
                           std::isfinite(budgetMs) && budgetMs > 0.0;
        if (!valid) return false;
        if (motionReused) ++reusedObservations;
        else ++prepObservations;

        // Alpha 5.3 Rev 2: Separate GPU timestamp compute cost from submission-completion residual (fenceMs - gpuMs).
        // The residual may include driver scheduling, CPU preemption, contention, or timestamp overhead;
        // do not treat it as definitive pure GPU queue wait.
        const double completionResidualMs = std::max(0.0, fenceMs - gpuMs);
        lastGpuMs = gpuMs;
        lastCompletionResidualMs = completionResidualMs;
        const bool late = requestMs >= budgetMs;
        const bool gpuHeavy = (gpuMs >= budgetMs * 0.42);
        const bool gpuMissPressure = (late && gpuMs >= budgetMs * 0.28);
        const bool pressure = gpuHeavy || gpuMissPressure;
        const bool tight = delivered && gpuHeavy && requestMs >= budgetMs * 0.78;
        missMask = ((missMask << 1) | static_cast<uint32_t>(gpuMissPressure ? 1u : 0u)) & 0xFFFFu;
        tightMask = ((tightMask << 1) | static_cast<uint32_t>(tight ? 1u : 0u)) & 0xFFFFu;
        hot = popcount16(tightMask);

        const bool inDwell = (lastSwitchAtUs > 0 && endUs > lastSwitchAtUs &&
                              (endUs - lastSwitchAtUs) < kMinDwellUs);

        if (tier + 1 < kTierCount) {
            const bool needDown = (popcount16(missMask) >= 3 || hot >= 8);
            if (needDown && !inDwell) {
                ++tier;
                missMask = tightMask = 0;
                hot = cool = 0;
                lastSwitchAtUs = endUs;
                ++switchCount;
                lastReason = gpuMissPressure ? "qw_gpu_deadlines" : "qw_gpu_compute_pressure";
                return true;
            }
        }

        if (tier > 0) {
            const float nextScale = kScales[tier - 1];
            const float curScale = kScales[tier];
            const double extraRatio = std::max(0.0, (double(nextScale) * nextScale) / (double(curScale) * curScale) - 1.0);
            // Project compute cost separately from queue wait so step-up is realistic and reversible.
            const double projectedGpu = gpuMs * (1.0 + extraRatio);
            const double projectedTotal = requestMs + gpuMs * extraRatio;
            if (late || gpuHeavy || projectedGpu >= budgetMs * 0.42 || projectedTotal >= budgetMs * 0.80) {
                cool = 0;
            } else if (delivered && !motionReused && projectedGpu < budgetMs * 0.34 && projectedTotal < budgetMs * 0.68) {
                // Only expensive motion-prep jobs earn recovery credit toward a higher scale.
                ++cool;
            } else if (!motionReused && cool > 0) {
                cool -= std::min(1u, cool);
            }
            if (cool >= kCoolToStepUp && !inDwell) {
                --tier;
                missMask = tightMask = 0;
                hot = cool = 0;
                lastSwitchAtUs = endUs;
                ++switchCount;
                lastReason = "qw_recovered_headroom";
                return true;
            }
        }
        return false;
    }
};

struct QwPhaseSynthesisStats {
    float phase = 0.5f;
    bool usedCameraWarp = false;
    bool sceneCutFallback = false;
    bool staticReuse = false;
    float meanConfidence = 0.0f;
};

// Deterministic C++20 CPU reference implementation of the 8-stage QW Engine
// pipeline. Matches the shader stages for offline quality, motion reuse,
// scene-cut, HUD protection, camera-warp, and multi-phase regression tests.
struct QwEngineCpuReference {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t halfW = 0;
    uint32_t halfH = 0;
    uint32_t quarterW = 0;
    uint32_t quarterH = 0;
    uint32_t eighthW = 0;
    uint32_t eighthH = 0;
    QwEngineConfig cfg{};

    struct FeaturePixel {
        float y = 0.0f;
        float gx = 0.0f;
        float gy = 0.0f;
        float hud = 0.0f;
    };
    struct FlowPixel {
        float fx = 0.0f;
        float fy = 0.0f;
        float bx = 0.0f;
        float by = 0.0f;
    };
    struct OccPixel {
        float conf = 1.0f;
        float occA = 0.0f;
        float occB = 0.0f;
        float hud = 0.0f;
    };

    std::vector<uint32_t> imgA;
    std::vector<uint32_t> imgB;
    std::vector<FeaturePixel> featA;
    std::vector<FeaturePixel> featB;
    std::vector<FeaturePixel> halfA;
    std::vector<FeaturePixel> halfB;
    std::vector<FeaturePixel> quarterA;
    std::vector<FeaturePixel> quarterB;
    std::vector<FeaturePixel> eighthA;
    std::vector<FeaturePixel> eighthB;
    std::vector<FlowPixel> flowEighth;
    std::vector<FlowPixel> flowQuarter;
    std::vector<FlowPixel> flowHalf;
    std::vector<OccPixel> occFull;
    QwPairAnalysis analysis{};

    static float luma(uint32_t bgra) {
        const float b = static_cast<float>(bgra & 0xFFu) / 255.0f;
        const float g = static_cast<float>((bgra >> 8) & 0xFFu) / 255.0f;
        const float r = static_cast<float>((bgra >> 16) & 0xFFu) / 255.0f;
        return 0.299f * r + 0.587f * g + 0.114f * b;
    }

    static uint32_t sampleBilinear(const std::vector<uint32_t>& img, uint32_t w, uint32_t h, float x, float y) {
        x = std::clamp(x, 0.0f, static_cast<float>(w - 1));
        y = std::clamp(y, 0.0f, static_cast<float>(h - 1));
        const uint32_t x0 = static_cast<uint32_t>(x);
        const uint32_t y0 = static_cast<uint32_t>(y);
        const uint32_t x1 = std::min(w - 1, x0 + 1);
        const uint32_t y1 = std::min(h - 1, y0 + 1);
        const float fx = x - static_cast<float>(x0);
        const float fy = y - static_cast<float>(y0);

        auto ch = [&](unsigned shift) -> uint32_t {
            auto get = [&](uint32_t px, uint32_t py) {
                return static_cast<float>((img[size_t(py) * w + px] >> shift) & 0xFFu);
            };
            const float top = get(x0, y0) * (1.0f - fx) + get(x1, y0) * fx;
            const float bot = get(x0, y1) * (1.0f - fx) + get(x1, y1) * fx;
            const float v = std::clamp(top * (1.0f - fy) + bot * fy, 0.0f, 255.0f);
            return static_cast<uint32_t>(std::lround(v));
        };
        return (0xFFu << 24) | (ch(16) << 16) | (ch(8) << 8) | ch(0);
    }

    void resize(uint32_t w, uint32_t h) {
        width = w;
        height = h;
        halfW = std::max(1u, w / 2);
        halfH = std::max(1u, h / 2);
        quarterW = std::max(1u, halfW / 2);
        quarterH = std::max(1u, halfH / 2);
        eighthW = std::max(1u, quarterW / 2);
        eighthH = std::max(1u, quarterH / 2);
        const size_t n = size_t(w) * h;
        const size_t nh = size_t(halfW) * halfH;
        const size_t nq = size_t(quarterW) * quarterH;
        const size_t ne = size_t(eighthW) * eighthH;
        featA.assign(n, {});
        featB.assign(n, {});
        halfA.assign(nh, {});
        halfB.assign(nh, {});
        quarterA.assign(nq, {});
        quarterB.assign(nq, {});
        eighthA.assign(ne, {});
        eighthB.assign(ne, {});
        flowEighth.assign(ne, {});
        flowQuarter.assign(nq, {});
        flowHalf.assign(nh, {});
        occFull.assign(n, {});
        analysis = {};
    }

    // Runs stages 1-6 ONCE per source pair (A, B). Subsequent synthesize() calls
    // for arbitrary phases reuse the computed motion, occlusion, and camera-warp state.
    bool preparePair(uint64_t frameAId, uint64_t frameBId,
                     const std::vector<uint32_t>& a,
                     const std::vector<uint32_t>& b,
                     bool allowCameraWarp = true) {
        if (width < 4 || height < 4 || a.size() != size_t(width) * height || b.size() != size_t(width) * height) {
            return false;
        }
        if (analysis.valid && analysis.frameAId == frameAId && analysis.frameBId == frameBId) {
            ++analysis.motionReuseCount;
            const float camMag = std::hypot(analysis.globalMotionX, analysis.globalMotionY);
            if (!cfg.experimentalCameraWarp) {
                analysis.cameraWarpActive = false;
                analysis.cameraWarpFallback = CameraWarpFallbackReason::disabled;
            } else if (!allowCameraWarp) {
                analysis.cameraWarpActive = false;
                analysis.cameraWarpFallback = CameraWarpFallbackReason::gpuOverload;
            } else if (analysis.sceneCut) {
                analysis.cameraWarpActive = false;
                analysis.cameraWarpFallback = CameraWarpFallbackReason::sceneCut;
            } else if (analysis.staticScene) {
                analysis.cameraWarpActive = false;
                analysis.cameraWarpFallback = CameraWarpFallbackReason::staticScene;
            } else if (camMag < 0.25f) {
                analysis.cameraWarpActive = false;
                analysis.cameraWarpFallback = CameraWarpFallbackReason::noMotion;
            } else if (analysis.cameraConfidence < cfg.cameraWarpMinConfidence) {
                analysis.cameraWarpActive = false;
                analysis.cameraWarpFallback = CameraWarpFallbackReason::lowConfidence;
            } else {
                analysis.cameraWarpActive = true;
                analysis.cameraWarpFallback = CameraWarpFallbackReason::none;
            }
            return true;
        }

        imgA = a;
        imgB = b;

        // Stage 1: Source frame preparation + HUD/static mask + temporal diff.
        double sumDiff = 0.0;
        uint64_t hudCount = 0;
        for (uint32_t y = 0; y < height; ++y) {
            for (uint32_t x = 0; x < width; ++x) {
                const size_t idx = size_t(y) * width + x;
                const float yA = luma(imgA[idx]);
                const float yB = luma(imgB[idx]);
                const uint32_t xm = x > 0 ? x - 1 : 0;
                const uint32_t xp = std::min(width - 1, x + 1);
                const uint32_t ym = y > 0 ? y - 1 : 0;
                const uint32_t yp = std::min(height - 1, y + 1);

                const float gxA = 0.5f * (luma(imgA[size_t(y) * width + xp]) - luma(imgA[size_t(y) * width + xm]));
                const float gyA = 0.5f * (luma(imgA[size_t(yp) * width + x]) - luma(imgA[size_t(ym) * width + x]));
                const float gxB = 0.5f * (luma(imgB[size_t(y) * width + xp]) - luma(imgB[size_t(y) * width + xm]));
                const float gyB = 0.5f * (luma(imgB[size_t(yp) * width + x]) - luma(imgB[size_t(ym) * width + x]));

                const float diff = std::abs(yA - yB);
                sumDiff += diff;
                const float gradA = std::abs(gxA) + std::abs(gyA);
                const float gradB = std::abs(gxB) + std::abs(gyB);
                const float hud = (diff < cfg.hudDiffThreshold && std::min(gradA, gradB) > 0.05f) ? 1.0f : 0.0f;
                if (hud > 0.5f) ++hudCount;

                featA[idx] = {yA, gxA, gyA, hud};
                featB[idx] = {yB, gxB, gyB, 0.0f};
            }
        }

        const double meanDiff = sumDiff / static_cast<double>(size_t(width) * height);
        analysis = {};
        analysis.frameAId = frameAId;
        analysis.frameBId = frameBId;
        analysis.valid = true;
        analysis.staticScene = (meanDiff < 0.0025);
        analysis.sceneCut = (meanDiff > cfg.sceneCutThreshold);
        analysis.hudProtectionRatio = static_cast<float>(hudCount) / static_cast<float>(size_t(width) * height);

        if (analysis.sceneCut || analysis.staticScene) {
            analysis.cameraWarpFallback = !cfg.experimentalCameraWarp ? CameraWarpFallbackReason::disabled : (analysis.sceneCut ? CameraWarpFallbackReason::sceneCut : CameraWarpFallbackReason::staticScene);
            std::fill(flowHalf.begin(), flowHalf.end(), FlowPixel{});
            for (size_t i = 0; i < occFull.size(); ++i) {
                occFull[i] = {analysis.staticScene ? 1.0f : 0.0f, 0.0f, 0.0f, featA[i].hud};
            }
            analysis.meanConfidence = analysis.staticScene ? 1.0f : 0.0f;
            return true;
        }

        // Stage 2: Multi-scale feature downsample (L1 half resolution).
        for (uint32_t y = 0; y < halfH; ++y) {
            for (uint32_t x = 0; x < halfW; ++x) {
                const uint32_t sx = std::min(width - 1, x * 2);
                const uint32_t sy = std::min(height - 1, y * 2);
                const uint32_t sx1 = std::min(width - 1, sx + 1);
                const uint32_t sy1 = std::min(height - 1, sy + 1);
                auto avg4 = [&](const std::vector<FeaturePixel>& src) -> FeaturePixel {
                    const auto& p0 = src[size_t(sy) * width + sx];
                    const auto& p1 = src[size_t(sy) * width + sx1];
                    const auto& p2 = src[size_t(sy1) * width + sx];
                    const auto& p3 = src[size_t(sy1) * width + sx1];
                    return {0.25f * (p0.y + p1.y + p2.y + p3.y),
                            0.25f * (p0.gx + p1.gx + p2.gx + p3.gx),
                            0.25f * (p0.gy + p1.gy + p2.gy + p3.gy),
                            std::max({p0.hud, p1.hud, p2.hud, p3.hud})};
                };
                halfA[size_t(y) * halfW + x] = avg4(featA);
                halfB[size_t(y) * halfW + x] = avg4(featB);
            }
        }

        // Stage 2b: Build quarter (L2) and eighth (L3) feature pyramid levels.
        auto downsample2x = [](const std::vector<FeaturePixel>& srcFeat, uint32_t sw, uint32_t sh,
                               std::vector<FeaturePixel>& dstFeat, uint32_t dw, uint32_t dh) {
            for (uint32_t y = 0; y < dh; ++y) {
                for (uint32_t x = 0; x < dw; ++x) {
                    const uint32_t sx = std::min(sw - 1, x * 2);
                    const uint32_t sy = std::min(sh - 1, y * 2);
                    const uint32_t sx1 = std::min(sw - 1, sx + 1);
                    const uint32_t sy1 = std::min(sh - 1, sy + 1);
                    const auto& p0 = srcFeat[size_t(sy) * sw + sx];
                    const auto& p1 = srcFeat[size_t(sy) * sw + sx1];
                    const auto& p2 = srcFeat[size_t(sy1) * sw + sx];
                    const auto& p3 = srcFeat[size_t(sy1) * sw + sx1];
                    dstFeat[size_t(y) * dw + x] = {
                        0.25f * (p0.y + p1.y + p2.y + p3.y),
                        0.25f * (p0.gx + p1.gx + p2.gx + p3.gx),
                        0.25f * (p0.gy + p1.gy + p2.gy + p3.gy),
                        std::max({p0.hud, p1.hud, p2.hud, p3.hud})
                    };
                }
            }
        };
        downsample2x(halfA, halfW, halfH, quarterA, quarterW, quarterH);
        downsample2x(halfB, halfW, halfH, quarterB, quarterW, quarterH);
        downsample2x(quarterA, quarterW, quarterH, eighthA, eighthW, eighthH);
        downsample2x(quarterB, quarterW, quarterH, eighthB, eighthW, eighthH);

        // Stage 3: Bidirectional motion estimation (3-level pyramid or single-level exhaustive fallback).
        auto blockSadLevel = [](const std::vector<FeaturePixel>& f1, const std::vector<FeaturePixel>& f2,
                                uint32_t lw, uint32_t lh, int x1, int y1, int x2, int y2) -> float {
            float err = 0.0f;
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dx = -1; dx <= 1; ++dx) {
                    const int ax = std::clamp(x1 + dx, 0, static_cast<int>(lw) - 1);
                    const int ay = std::clamp(y1 + dy, 0, static_cast<int>(lh) - 1);
                    const int bx = std::clamp(x2 + dx, 0, static_cast<int>(lw) - 1);
                    const int by = std::clamp(y2 + dy, 0, static_cast<int>(lh) - 1);
                    const auto& pa = f1[size_t(ay) * lw + ax];
                    const auto& pb = f2[size_t(by) * lw + bx];
                    err += std::abs(pa.y - pb.y) + 0.35f * (std::abs(pa.gx - pb.gx) + std::abs(pa.gy - pb.gy));
                }
            }
            return err;
        };

        auto searchExhaustive = [&](const std::vector<FeaturePixel>& fA, const std::vector<FeaturePixel>& fB,
                                    uint32_t lw, uint32_t lh, int r, std::vector<FlowPixel>& outFlow,
                                    bool twoStepOptIn) {
            outFlow.assign(size_t(lw) * lh, {});
            for (uint32_t y = 0; y < lh; ++y) {
                for (uint32_t x = 0; x < lw; ++x) {
                    float bestFErr = 1e9f, bestBErr = 1e9f;
                    int bfx = 0, bfy = 0, bbx = 0, bby = 0;
                    if (twoStepOptIn && r >= 2) {
                        for (int dy = -r; dy <= r; dy += 2) {
                            for (int dx = -r; dx <= r; dx += 2) {
                                const float reg = 0.0008f * static_cast<float>(dx * dx + dy * dy);
                                const float ef = blockSadLevel(fA, fB, lw, lh, int(x), int(y), int(x) + dx, int(y) + dy) + reg;
                                if (ef < bestFErr) { bestFErr = ef; bfx = dx; bfy = dy; }
                                const float eb = blockSadLevel(fB, fA, lw, lh, int(x), int(y), int(x) + dx, int(y) + dy) + reg;
                                if (eb < bestBErr) { bestBErr = eb; bbx = dx; bby = dy; }
                            }
                        }
                        const int cfx = bfx, cfy = bfy, cbx = bbx, cby = bby;
                        for (int j = -1; j <= 1; ++j) {
                            for (int i = -1; i <= 1; ++i) {
                                if (i == 0 && j == 0) continue;
                                const int dfx = std::clamp(cfx + i, -r, r);
                                const int dfy = std::clamp(cfy + j, -r, r);
                                if (dfx != cfx || dfy != cfy) {
                                    const float ef = blockSadLevel(fA, fB, lw, lh, int(x), int(y), int(x) + dfx, int(y) + dfy) + 0.0008f * float(dfx * dfx + dfy * dfy);
                                    if (ef < bestFErr) { bestFErr = ef; bfx = dfx; bfy = dfy; }
                                }
                                const int dbx = std::clamp(cbx + i, -r, r);
                                const int dby = std::clamp(cby + j, -r, r);
                                if (dbx != cbx || dby != cby) {
                                    const float eb = blockSadLevel(fB, fA, lw, lh, int(x), int(y), int(x) + dbx, int(y) + dby) + 0.0008f * float(dbx * dbx + dby * dby);
                                    if (eb < bestBErr) { bestBErr = eb; bbx = dbx; bby = dby; }
                                }
                            }
                        }
                    } else {
                        for (int dy = -r; dy <= r; ++dy) {
                            for (int dx = -r; dx <= r; ++dx) {
                                const float reg = 0.0008f * static_cast<float>(dx * dx + dy * dy);
                                const float ef = blockSadLevel(fA, fB, lw, lh, int(x), int(y), int(x) + dx, int(y) + dy) + reg;
                                if (ef < bestFErr) { bestFErr = ef; bfx = dx; bfy = dy; }
                                const float eb = blockSadLevel(fB, fA, lw, lh, int(x), int(y), int(x) + dx, int(y) + dy) + reg;
                                if (eb < bestBErr) { bestBErr = eb; bbx = dx; bby = dy; }
                            }
                        }
                    }
                    outFlow[size_t(y) * lw + x] = {float(bfx), float(bfy), float(bbx), float(bby)};
                }
            }
        };

        auto searchSeeded = [&](const std::vector<FeaturePixel>& fA, const std::vector<FeaturePixel>& fB,
                                uint32_t lw, uint32_t lh,
                                const std::vector<FlowPixel>& coarse, uint32_t cw, uint32_t ch,
                                int r, int maxS, std::vector<FlowPixel>& outFlow) {
            outFlow.assign(size_t(lw) * lh, {});
            for (uint32_t y = 0; y < lh; ++y) {
                const uint32_t cy = std::min(ch - 1, y / 2);
                for (uint32_t x = 0; x < lw; ++x) {
                    const uint32_t cx = std::min(cw - 1, x / 2);
                    const auto& cf = coarse[size_t(cy) * cw + cx];
                    const int sfx = std::clamp(int(std::lround(cf.fx * 2.0f)), -maxS, maxS);
                    const int sfy = std::clamp(int(std::lround(cf.fy * 2.0f)), -maxS, maxS);
                    const int sbx = std::clamp(int(std::lround(cf.bx * 2.0f)), -maxS, maxS);
                    const int sby = std::clamp(int(std::lround(cf.by * 2.0f)), -maxS, maxS);

                    int bfx = 0, bfy = 0, bbx = 0, bby = 0;
                    float bestFErr = blockSadLevel(fA, fB, lw, lh, int(x), int(y), int(x), int(y));
                    float bestBErr = blockSadLevel(fB, fA, lw, lh, int(x), int(y), int(x), int(y));

                    auto testF = [&](int dfx, int dfy) {
                        dfx = std::clamp(dfx, -maxS, maxS);
                        dfy = std::clamp(dfy, -maxS, maxS);
                        if (dfx == 0 && dfy == 0) return;
                        const float ef = blockSadLevel(fA, fB, lw, lh, int(x), int(y), int(x) + dfx, int(y) + dfy)
                                         + 0.0006f * float(dfx * dfx + dfy * dfy);
                        if (ef < bestFErr) { bestFErr = ef; bfx = dfx; bfy = dfy; }
                    };
                    auto testB = [&](int dbx, int dby) {
                        dbx = std::clamp(dbx, -maxS, maxS);
                        dby = std::clamp(dby, -maxS, maxS);
                        if (dbx == 0 && dby == 0) return;
                        const float eb = blockSadLevel(fB, fA, lw, lh, int(x), int(y), int(x) + dbx, int(y) + dby)
                                         + 0.0006f * float(dbx * dbx + dby * dby);
                        if (eb < bestBErr) { bestBErr = eb; bbx = dbx; bby = dby; }
                    };

                    // 1. Refine around upsampled coarse seed (tracks large displacements cleanly).
                    for (int dy = -r; dy <= r; ++dy) {
                        for (int dx = -r; dx <= r; ++dx) {
                            testF(sfx + dx, sfy + dy);
                            testB(sbx + dx, sby + dy);
                        }
                    }
                    // 2. Compete against a local neighborhood around (0,0) so fine/4px textures
                    //    that aliased at coarser levels never get trapped by a bad coarse seed.
                    const int rLocal = 3;
                    for (int dy = -rLocal; dy <= rLocal; ++dy) {
                        for (int dx = -rLocal; dx <= rLocal; ++dx) {
                            if (dx == 0 && dy == 0) continue;
                            if (std::abs(dx - sfx) > r || std::abs(dy - sfy) > r) testF(dx, dy);
                            if (std::abs(dx - sbx) > r || std::abs(dy - sby) > r) testB(dx, dy);
                        }
                    }
                    outFlow[size_t(y) * lw + x] = {float(bfx), float(bfy), float(bbx), float(bby)};
                }
            }
        };

        const int rCoarse = std::clamp(cfg.motionSearchRadius, 0, 4);
        const int rRefine = std::clamp(cfg.pyramidRefineRadius, 1, 3);
        if (cfg.usePyramidMotion && eighthW >= 2 && eighthH >= 2) {
            searchExhaustive(eighthA, eighthB, eighthW, eighthH, rCoarse, flowEighth, false);
            searchSeeded(quarterA, quarterB, quarterW, quarterH, flowEighth, eighthW, eighthH, rRefine, 16, flowQuarter);
            searchSeeded(halfA, halfB, halfW, halfH, flowQuarter, quarterW, quarterH, rRefine, 32, flowHalf);
        } else {
            searchExhaustive(halfA, halfB, halfW, halfH, rCoarse, flowHalf, cfg.useGuardedTwoStepFallback);
        }

        // Stage 4: Motion refinement (3x3 luma-bilateral smooth).
        std::vector<FlowPixel> smoothed(flowHalf.size());
        for (uint32_t y = 0; y < halfH; ++y) {
            for (uint32_t x = 0; x < halfW; ++x) {
                const float cy = halfA[size_t(y) * halfW + x].y;
                float sfx = 0, sfy = 0, sbx = 0, sby = 0, wsum = 0;
                for (int dy = -1; dy <= 1; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int nx = std::clamp(int(x) + dx, 0, static_cast<int>(halfW) - 1);
                        const int ny = std::clamp(int(y) + dy, 0, static_cast<int>(halfH) - 1);
                        const float nyVal = halfA[size_t(ny) * halfW + nx].y;
                        const float w = std::exp(-std::abs(nyVal - cy) * 18.0f) * (dx == 0 && dy == 0 ? 1.5f : 1.0f);
                        const auto& fl = flowHalf[size_t(ny) * halfW + nx];
                        sfx += w * fl.fx; sfy += w * fl.fy;
                        sbx += w * fl.bx; sby += w * fl.by;
                        wsum += w;
                    }
                }
                smoothed[size_t(y) * halfW + x] = {sfx / wsum, sfy / wsum, sbx / wsum, sby / wsum};
            }
        }
        flowHalf.swap(smoothed);

        // Stage 5: Occlusion & confidence estimation + global camera motion stats.
        double confSum = 0.0;
        uint64_t occCount = 0;
        std::vector<float> camDxSamples, camDySamples;
        camDxSamples.reserve(halfW * halfH / 4);
        camDySamples.reserve(halfW * halfH / 4);

        for (uint32_t y = 0; y < height; ++y) {
            const uint32_t hy = std::min(halfH - 1, y / 2);
            for (uint32_t x = 0; x < width; ++x) {
                const uint32_t hx = std::min(halfW - 1, x / 2);
                const auto& fl = flowHalf[size_t(hy) * halfW + hx];
                const int hxB = std::clamp(static_cast<int>(hx + std::lround(fl.fx)), 0, static_cast<int>(halfW) - 1);
                const int hyB = std::clamp(static_cast<int>(hy + std::lround(fl.fy)), 0, static_cast<int>(halfH) - 1);
                const auto& flB = flowHalf[size_t(hyB) * halfW + hxB];
                const float fbErr = std::hypot(fl.fx + flB.bx, fl.fy + flB.by);

                const int hxA = std::clamp(static_cast<int>(hx + std::lround(fl.bx)), 0, static_cast<int>(halfW) - 1);
                const int hyA = std::clamp(static_cast<int>(hy + std::lround(fl.by)), 0, static_cast<int>(halfH) - 1);
                const auto& flA = flowHalf[size_t(hyA) * halfW + hxA];
                const float bfErr = std::hypot(fl.bx + flA.fx, fl.by + flA.fy);

                const uint32_t tx = static_cast<uint32_t>(std::clamp(static_cast<int>(x + std::lround(fl.fx * 2.0f)), 0, static_cast<int>(width) - 1));
                const uint32_t ty = static_cast<uint32_t>(std::clamp(static_cast<int>(y + std::lround(fl.fy * 2.0f)), 0, static_cast<int>(height) - 1));
                const float photoErr = std::abs(featA[size_t(y) * width + x].y - featB[size_t(ty) * width + tx].y);

                const float occA = std::clamp((fbErr - 1.25f) / 3.0f, 0.0f, 1.0f);
                const float occB = std::clamp((bfErr - 1.25f) / 3.0f, 0.0f, 1.0f);
                const float conf = std::clamp(1.0f - 0.5f * (occA + occB) - 1.5f * photoErr, 0.0f, 1.0f);
                const float hud = featA[size_t(y) * width + x].hud;

                occFull[size_t(y) * width + x] = {conf, occA, occB, hud};
                confSum += conf;
                if (occA > 0.5f || occB > 0.5f) ++occCount;

                if (hud < 0.5f && occA <= 0.35f && occB <= 0.35f && conf >= 0.60f && fbErr <= 1.5f) {
                    camDxSamples.push_back(fl.fx * 2.0f);
                    camDySamples.push_back(fl.fy * 2.0f);
                }
            }
        }

        analysis.meanConfidence = static_cast<float>(confSum / static_cast<double>(occFull.size()));
        analysis.occlusionRatio = static_cast<float>(occCount) / static_cast<float>(occFull.size());

        // Stage 6: 2-pass IRLS outlier-rejecting background Camera Warp estimation.
        if (camDxSamples.size() >= 16) {
            std::vector<float> sx = camDxSamples, sy = camDySamples;
            std::sort(sx.begin(), sx.end());
            std::sort(sy.begin(), sy.end());
            const float initX = sx[sx.size() / 2];
            const float initY = sy[sy.size() / 2];

            double sumX = 0.0, sumY = 0.0;
            size_t inliers = 0;
            for (size_t i = 0; i < camDxSamples.size(); ++i) {
                const float dist = std::hypot(camDxSamples[i] - initX, camDySamples[i] - initY);
                if (dist <= 2.5f) {
                    sumX += camDxSamples[i];
                    sumY += camDySamples[i];
                    ++inliers;
                }
            }
            if (inliers >= 16) {
                analysis.globalMotionX = static_cast<float>(sumX / static_cast<double>(inliers));
                analysis.globalMotionY = static_cast<float>(sumY / static_cast<double>(inliers));
                const float inlierRatio = static_cast<float>(inliers) / static_cast<float>(camDxSamples.size());
                const float coverage = std::clamp(static_cast<float>(inliers) / static_cast<float>(occFull.size() / 2), 0.0f, 1.0f);
                analysis.cameraConfidence = std::clamp(inlierRatio * (0.4f + 0.6f * coverage) * analysis.meanConfidence, 0.0f, 1.0f);
            }
        }

        const float camMag = std::hypot(analysis.globalMotionX, analysis.globalMotionY);
        if (!cfg.experimentalCameraWarp) {
            analysis.cameraWarpActive = false;
            analysis.cameraWarpFallback = CameraWarpFallbackReason::disabled;
        } else if (!allowCameraWarp) {
            analysis.cameraWarpActive = false;
            analysis.cameraWarpFallback = CameraWarpFallbackReason::gpuOverload;
        } else if (analysis.sceneCut) {
            analysis.cameraWarpActive = false;
            analysis.cameraWarpFallback = CameraWarpFallbackReason::sceneCut;
        } else if (analysis.staticScene) {
            analysis.cameraWarpActive = false;
            analysis.cameraWarpFallback = CameraWarpFallbackReason::staticScene;
        } else if (camMag < 0.25f) {
            analysis.cameraWarpActive = false;
            analysis.cameraWarpFallback = CameraWarpFallbackReason::noMotion;
        } else if (analysis.cameraConfidence < cfg.cameraWarpMinConfidence) {
            analysis.cameraWarpActive = false;
            analysis.cameraWarpFallback = CameraWarpFallbackReason::lowConfidence;
        } else {
            analysis.cameraWarpActive = true;
            analysis.cameraWarpFallback = CameraWarpFallbackReason::none;
        }

        if (analysis.cameraWarpActive) {
            float camX = analysis.globalMotionX;
            float camY = analysis.globalMotionY;
            if (camMag > cfg.cameraWarpMaxCorrectionPx && camMag > 1e-4f) {
                const float scale = cfg.cameraWarpMaxCorrectionPx / camMag;
                camX *= scale;
                camY *= scale;
            }
            const float camHalfX = camX * 0.5f;
            const float camHalfY = camY * 0.5f;
            for (uint32_t y = 0; y < halfH; ++y) {
                const float vNorm = (static_cast<float>(y) + 0.5f) / static_cast<float>(halfH);
                for (uint32_t x = 0; x < halfW; ++x) {
                    const float uNorm = (static_cast<float>(x) + 0.5f) / static_cast<float>(halfW);
                    auto& fl = flowHalf[size_t(y) * halfW + x];
                    const auto& oc = occFull[size_t(std::min(height - 1, y * 2)) * width + std::min(width - 1, x * 2)];
                    if (oc.hud > 0.5f) continue;
                    const float borderDist = std::min({uNorm, 1.0f - uNorm, vNorm, 1.0f - vNorm});
                    const float edgeFade = std::clamp(borderDist / 0.03f, 0.0f, 1.0f);
                    const float distFromCam = std::hypot(fl.fx - camHalfX, fl.fy - camHalfY);
                    const float bgAgree = 1.0f - std::clamp((distFromCam - 1.5f) / 4.0f, 0.0f, 1.0f);
                    const float blend = analysis.cameraConfidence * (1.0f - oc.conf * 0.85f) * bgAgree * edgeFade * 0.45f;
                    fl.fx = fl.fx * (1.0f - blend) + camHalfX * blend;
                    fl.fy = fl.fy * (1.0f - blend) + camHalfY * blend;
                    fl.bx = fl.bx * (1.0f - blend) - camHalfX * blend;
                    fl.by = fl.by * (1.0f - blend) - camHalfY * blend;
                }
            }
        }
        return true;
    }

    // Stages 7-8: Arbitrary-phase synthesis + final anti-ghosting reconstruction.
    // Reuses prepared motion/occlusion state across multiple phases for the same pair.
    QwPhaseSynthesisStats synthesize(float phase, std::vector<uint32_t>& outPixels) const {
        QwPhaseSynthesisStats stats{};
        stats.phase = std::clamp(phase, 0.01f, 0.99f);
        stats.usedCameraWarp = analysis.cameraWarpActive;
        stats.sceneCutFallback = analysis.sceneCut;
        stats.staticReuse = analysis.staticScene;
        stats.meanConfidence = analysis.meanConfidence;

        outPixels.resize(size_t(width) * height);
        if (!analysis.valid) return stats;

        if (analysis.staticScene) {
            outPixels = imgA;
            return stats;
        }
        if (analysis.sceneCut) {
            outPixels = (stats.phase < 0.5f) ? imgA : imgB;
            return stats;
        }

        for (uint32_t y = 0; y < height; ++y) {
            const uint32_t hy = std::min(halfH - 1, y / 2);
            for (uint32_t x = 0; x < width; ++x) {
                const size_t idx = size_t(y) * width + x;
                const auto& oc = occFull[idx];
                const uint32_t origA = imgA[idx];
                const uint32_t origB = imgB[idx];

                auto lerpPixel = [](uint32_t p0, uint32_t p1, float t) -> uint32_t {
                    uint32_t out = 0xFF000000u;
                    for (unsigned shift : {0u, 8u, 16u}) {
                        const float c0 = static_cast<float>((p0 >> shift) & 0xFFu);
                        const float c1 = static_cast<float>((p1 >> shift) & 0xFFu);
                        const uint32_t v = static_cast<uint32_t>(std::lround(std::clamp(c0 * (1.0f - t) + c1 * t, 0.0f, 255.0f)));
                        out |= (v << shift);
                    }
                    return out;
                };

                if (oc.hud > 0.5f) {
                    outPixels[idx] = lerpPixel(origA, origB, stats.phase);
                    continue;
                }

                const uint32_t hx = std::min(halfW - 1, x / 2);
                const auto& fl = flowHalf[size_t(hy) * halfW + hx];
                const float fx = fl.fx * 2.0f;
                const float fy = fl.fy * 2.0f;
                const float bx = fl.bx * 2.0f;
                const float by = fl.by * 2.0f;

                const uint32_t colA = sampleBilinear(imgA, width, height, float(x) - fx * stats.phase, float(y) - fy * stats.phase);
                const uint32_t colB = sampleBilinear(imgB, width, height, float(x) - bx * (1.0f - stats.phase), float(y) - by * (1.0f - stats.phase));

                const float wA = (1.0f - stats.phase) * (1.0f - 0.85f * oc.occA);
                const float wB = stats.phase * (1.0f - 0.85f * oc.occB);
                const float wSum = wA + wB;
                const float tEff = (wSum > 1e-4f) ? (wB / wSum) : stats.phase;

                const uint32_t warped = lerpPixel(colA, colB, tEff);
                const uint32_t endpoint = lerpPixel(origA, origB, stats.phase);
                const uint32_t synth = lerpPixel(endpoint, warped, std::clamp(oc.conf + 0.25f, 0.0f, 1.0f));

                // Stage 8: Anti-ghosting neighborhood clamp scaled by confidence.
                uint32_t reconstructed = 0xFF000000u;
                const float clampAmt = cfg.antiGhostStrength * (1.0f - oc.conf);
                const int margin = static_cast<int>(std::lround(15.0f * (1.0f - 0.5f * oc.conf)));
                for (unsigned shift : {0u, 8u, 16u}) {
                    const int s = static_cast<int>((synth >> shift) & 0xFFu);
                    const int aCh = static_cast<int>((origA >> shift) & 0xFFu);
                    const int bCh = static_cast<int>((origB >> shift) & 0xFFu);
                    const int lo = std::max(0, std::min(aCh, bCh) - margin);
                    const int hi = std::min(255, std::max(aCh, bCh) + margin);
                    const int clamped = std::clamp(s, lo, hi);
                    const int v = static_cast<int>(std::lround(s * (1.0f - clampAmt) + clamped * clampAmt));
                    reconstructed |= (static_cast<uint32_t>(std::clamp(v, 0, 255)) << shift);
                }
                outPixels[idx] = reconstructed;
            }
        }
        return stats;
    }
};

} // namespace qw
