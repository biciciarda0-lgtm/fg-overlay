// SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>

namespace qw {

// Updated only after retirement. A retry is applied at the next pair boundary.
// Alpha 5.2 adds evidence-based trip threshold, minimum QW dwell time, bounded
// exponential backoff on repeated failed probes, and switch reason diagnostics.
struct BackendRecovery {
    static constexpr int64_t kBaseCooldownUs = 5000000;   // 5 s base Compat dwell
    static constexpr int64_t kMaxCooldownUs = 20000000;   // 20 s bounded max Compat dwell
    static constexpr unsigned kHealthyForProbe = 30;
    static constexpr unsigned kHealthyToClearBackoff = 30;

    int64_t retryAt = 0;
    int64_t lastSwitchAtUs = 0;
    int64_t minQwDwellUs = 0;        // Configurable min QW dwell before non-fatal fallback
    unsigned missesToFallback = 2;   // Default 2 keeps legacy contract; Interop sets 3
    unsigned misses = 0;
    unsigned healthy = 0;
    unsigned backoffLevel = 0;       // 0->5s, 1->10s, 2->20s
    bool fallback = false;
    bool probeActive = false;

    const char* lastSwitchReason = "initial_qw";
    uint64_t switchToCompatCount = 0;
    uint64_t switchToQwCount = 0;
    uint64_t probeCount = 0;
    uint64_t failedProbeCount = 0;
    uint64_t blockedProbeCount = 0;
    // Alpha 5.3: remembered QW GPU compute cost to block blind probes that would thrash back to Compat.
    int64_t lastQwGpuUs = 0;
    int64_t lastQwQueueUs = 0;
    int64_t lastQwBudgetUs = 0;

    void recordQwCost(int64_t gpuUs, int64_t queueUs, int64_t budgetUs) {
        if (gpuUs > 0) lastQwGpuUs = lastQwGpuUs ? (lastQwGpuUs * 3 + gpuUs) / 4 : gpuUs;
        if (queueUs >= 0) lastQwQueueUs = lastQwQueueUs ? (lastQwQueueUs * 3 + queueUs) / 4 : queueUs;
        if (budgetUs > 0) lastQwBudgetUs = budgetUs;
    }

    bool probeCostFits(int64_t currentBudgetUs) const {
        if (lastQwGpuUs <= 0 || currentBudgetUs <= 0) return true;
        // Require QW's own measured GPU compute time (+15% safety) to fit within 70% of current budget.
        return (lastQwGpuUs * 115 / 100) <= (currentBudgetUs * 70 / 100);
    }

    void reset() {
        const auto dwell = minQwDwellUs;
        const auto thresh = missesToFallback;
        *this = {};
        minQwDwellUs = dwell;
        missesToFallback = thresh;
    }

    int64_t cooldownRemainingUs(int64_t now) const {
        if (!fallback || now >= retryAt) return 0;
        return retryAt - now;
    }

    bool retire(bool missed, int64_t now, bool fatal = false, const char* reason = nullptr) {
        if (fallback) {
            healthy = missed ? 0 : std::min(kHealthyForProbe, healthy + 1);
            return false;
        }
        if (missed) {
            ++misses;
            healthy = 0;
        } else {
            misses = 0;
            healthy = std::min(kHealthyToClearBackoff, healthy + 1);
            if (probeActive && healthy >= kHealthyToClearBackoff) {
                probeActive = false;
                backoffLevel = 0;
            }
            return false;
        }
        const bool inDwell = (!fatal && lastSwitchAtUs > 0 && now > lastSwitchAtUs &&
                              (now - lastSwitchAtUs) < minQwDwellUs);
        if (!fatal && (misses < std::max(1u, missesToFallback) || inDwell)) {
            return false;
        }
        if (probeActive) {
            ++failedProbeCount;
            backoffLevel = std::min(2u, backoffLevel + 1);
            probeActive = false;
        }
        const int64_t cooldown = std::min<int64_t>(kMaxCooldownUs, kBaseCooldownUs << backoffLevel);
        fallback = true;
        retryAt = now + cooldown;
        lastSwitchAtUs = now;
        healthy = 0;
        misses = 0;
        lastSwitchReason = reason ? reason : (fatal ? "fatal_gpu_error" : "consecutive_deadline_misses");
        ++switchToCompatCount;
        return true;
    }

    bool probe(unsigned slot, int64_t now, int64_t currentBudgetUs = 0) {
        if (!fallback || slot || healthy < kHealthyForProbe || now < retryAt) return false;
        if (currentBudgetUs > 0 && !probeCostFits(currentBudgetUs)) {
            // Defer probe cleanly instead of thrashing from Compat (~76% gen) back into overloaded QW (~47% gen).
            retryAt = now + kBaseCooldownUs;
            lastSwitchReason = "qw_probe_blocked_by_cost";
            ++blockedProbeCount;
            return false;
        }
        fallback = false;
        probeActive = true;
        retryAt = 0;
        lastSwitchAtUs = now;
        misses = 0;
        healthy = 0;
        lastSwitchReason = "healthy_compat_probe";
        ++probeCount;
        ++switchToQwCount;
        return true;
    }
};

enum class BudgetState : uint8_t {
    normal = 0,
    throttled = 1,
    overloadHold = 2,
    recovering = 3
};

inline const char* budgetStateName(BudgetState s) {
    switch (s) {
        case BudgetState::normal: return "normal";
        case BudgetState::throttled: return "throttled";
        case BudgetState::overloadHold: return "overload_hold";
        case BudgetState::recovering: return "recovering";
    }
    return "normal";
}

// Dynamic GPU budget for Alpha 5.0.
// - Separates measured GPU compute & queue delay from host request cost.
// - Treats unavailable GPU timestamps as unknown (-1), never as zero or queue delay.
// - Prevents invalid samples from contaminating rolling estimates.
// - Uses winsorized rolling cost estimates, queue pressure, deadline misses,
//   and hysteresis to recover gradually after overload.
struct DynamicGpuBudget {
    static constexpr unsigned kWindow = 8;
    static constexpr int64_t kStaleAgeUs = 1000000;      // 1 s
    static constexpr int64_t kMinSafetyMarginUs = 250;   // 0.25 ms
    static constexpr int64_t kBaseHoldUs = 45000;        // 45 ms initial hold
    static constexpr int64_t kMaxHoldUs = 250000;        // 250 ms max bounded hold

    struct RollingMetric {
        std::array<int64_t, kWindow> ring{};
        unsigned count = 0;
        unsigned cursor = 0;
        int64_t lastAtUs = 0;
        int64_t ewma = 0;

        void reset() { *this = {}; }

        void push(int64_t value, int64_t atUs) {
            if (value < 0 || atUs <= 0) return;
            if (!lastAtUs || atUs < lastAtUs || atUs - lastAtUs >= kStaleAgeUs) {
                count = cursor = 0;
                ewma = 0;
            }
            lastAtUs = atUs;
            const int64_t baseline = count > 0 ? median() : value;
            const int64_t capped = (count >= 3 && baseline > 0)
                ? std::min<int64_t>(value, std::max<int64_t>(baseline * 3, baseline + 2000))
                : value;
            ring[cursor] = capped;
            cursor = (cursor + 1) % kWindow;
            count = std::min(kWindow, count + 1);
            ewma = (ewma == 0) ? capped : (ewma * 3 + capped) / 4;
        }

        int64_t median() const {
            if (!count) return 0;
            std::array<int64_t, kWindow> tmp = ring;
            std::sort(tmp.begin(), tmp.begin() + count);
            return tmp[count / 2];
        }

        int64_t robustEstimate(int64_t nowUs) const {
            if (!count || nowUs < lastAtUs || nowUs - lastAtUs >= kStaleAgeUs) return 0;
            std::array<int64_t, kWindow> tmp = ring;
            std::sort(tmp.begin(), tmp.begin() + count);
            const unsigned idx = (count >= 4) ? (count * 3 / 4 - 1) : (count - 1);
            return std::max(tmp[idx], ewma);
        }
    };

    RollingMetric computeCost;      // Validated Vulkan GPU compute timestamps
    RollingMetric queueResidual;    // Validated submitToCompletion - gpuCompute
    RollingMetric totalRequestCost; // Validated host dispatch-to-completion cost
    RollingMetric presentBlockCost; // Present() + context wait

    BudgetState state = BudgetState::normal;
    int64_t holdUntilUs = 0;
    unsigned holdLevel = 0;
    unsigned consecutiveMisses = 0;
    unsigned consecutiveHealthy = 0;
    uint32_t missMask = 0;
    double queuePressure = -1.0;    // -1.0 = unknown; [0.0, 1.0] when valid
    bool queuePressureValid = false;
    double deadlineMissRate = 0.0;
    unsigned allowedMultiplier = 3; // 0..3 generated frames per interval

    uint64_t totalObserved = 0;
    uint64_t totalMisses = 0;
    uint64_t isolatedSpikesIgnored = 0;
    uint64_t invalidTimingSamples = 0;
    uint64_t invalidRequestSamples = 0;
    uint64_t overloadTransitions = 0;
    uint64_t recoveries = 0;

    void reset() { *this = {}; }

    void observePresent(int64_t presentUs, int64_t nowUs) {
        if (presentUs <= 0 || nowUs <= 0) return;
        presentBlockCost.push(presentUs, nowUs);
    }

    void observeJob(int64_t gpuComputeUs, int64_t queueDelayUs, int64_t totalCostUs,
                    int64_t budgetUs, int64_t endUs, bool delivered,
                    bool changedScale = false, bool gpuTimingValid = true) {
        if (changedScale) {
            computeCost.reset();
            queueResidual.reset();
            totalRequestCost.reset();
            consecutiveMisses = 0;
            consecutiveHealthy = 0;
            missMask = 0;
            holdUntilUs = 0;
            holdLevel = 0;
            state = BudgetState::normal;
            allowedMultiplier = 3;
            queuePressure = -1.0;
            queuePressureValid = false;
            return;
        }

        // Reject invalid host request or budget samples before touching rolling state.
        if (totalCostUs <= 0 || budgetUs <= 0 || endUs <= 0) {
            ++invalidRequestSamples;
            return;
        }

        ++totalObserved;

        const bool validGpuSample = gpuTimingValid && gpuComputeUs > 0 && queueDelayUs >= 0;
        if (validGpuSample) {
            computeCost.push(gpuComputeUs, endUs);
            queueResidual.push(queueDelayUs, endUs);
            const int64_t estQueue = queueResidual.robustEstimate(endUs);
            const int64_t estGpu = computeCost.robustEstimate(endUs);
            if (estGpu > 0) {
                queuePressure = std::clamp(static_cast<double>(estGpu + estQueue) / static_cast<double>(budgetUs), 0.0, 1.0);
                queuePressureValid = true;
            }
        } else {
            ++invalidTimingSamples;
            // Invalidate stale queuePressure if no recent valid GPU timing exists.
            if (computeCost.robustEstimate(endUs) <= 0) {
                queuePressure = -1.0;
                queuePressureValid = false;
            }
        }

        const int64_t prevMedian = totalRequestCost.median();
        const bool isIsolatedSpike = (totalRequestCost.count >= 4 && prevMedian > 0 &&
                                      totalCostUs > prevMedian * 3 + 2000 &&
                                      consecutiveMisses == 0);
        if (!isIsolatedSpike) {
            totalRequestCost.push(totalCostUs, endUs);
        }

        const bool missed = !delivered || (totalCostUs >= budgetUs);
        if (missed) ++totalMisses;

        missMask = ((missMask << 1) | static_cast<uint32_t>(missed ? 1u : 0u)) & 0xFFu;
        unsigned pop = 0;
        for (unsigned i = 0; i < 8; ++i) pop += (missMask >> i) & 1u;
        const unsigned denom = static_cast<unsigned>(std::min<uint64_t>(8, totalObserved));
        deadlineMissRate = denom > 0 ? static_cast<double>(pop) / static_cast<double>(denom) : 0.0;

        if (isIsolatedSpike && missed) {
            ++isolatedSpikesIgnored;
            ++consecutiveMisses;
            consecutiveHealthy = 0;
            return;
        }

        if (missed) {
            ++consecutiveMisses;
            consecutiveHealthy = 0;
            if (consecutiveMisses >= 3 || (pop >= 4 && queuePressureValid && queuePressure >= 0.85)) {
                if (state != BudgetState::overloadHold) ++overloadTransitions;
                state = BudgetState::overloadHold;
                const int64_t hold = std::min<int64_t>(kMaxHoldUs, kBaseHoldUs << std::min(holdLevel, 2u));
                holdUntilUs = endUs + hold;
                holdLevel = std::min(3u, holdLevel + 1);
                allowedMultiplier = 0;
            } else if (consecutiveMisses >= 2 || (queuePressureValid && queuePressure >= 0.70)) {
                state = BudgetState::throttled;
                allowedMultiplier = std::max(1u, allowedMultiplier > 1 ? allowedMultiplier - 1 : 1u);
            }
        } else {
            consecutiveMisses = 0;
            ++consecutiveHealthy;

            if (state == BudgetState::overloadHold && endUs >= holdUntilUs) {
                state = BudgetState::recovering;
                allowedMultiplier = 1;
                consecutiveHealthy = 1;
            } else if (state == BudgetState::recovering) {
                if (consecutiveHealthy >= 4) {
                    state = BudgetState::normal;
                    holdLevel = 0;
                    holdUntilUs = 0;
                    allowedMultiplier = 3;
                    ++recoveries;
                } else if (consecutiveHealthy >= 2) {
                    allowedMultiplier = std::min(3u, allowedMultiplier + 1);
                }
            } else if (state == BudgetState::throttled) {
                if (consecutiveHealthy >= 3 && (!queuePressureValid || queuePressure < 0.60)) {
                    state = BudgetState::normal;
                    holdLevel = 0;
                    allowedMultiplier = 3;
                    ++recoveries;
                }
            } else {
                if (consecutiveHealthy >= 4) holdLevel = 0;
                allowedMultiplier = 3;
            }
        }
    }

    int64_t estimateRequestCostUs(int64_t nowUs) const {
        if (state == BudgetState::overloadHold && nowUs < holdUntilUs) {
            return totalRequestCost.robustEstimate(nowUs);
        }
        const int64_t req = totalRequestCost.robustEstimate(nowUs);
        if (req <= 0) return 0;
        if (state == BudgetState::recovering) {
            return req + kMinSafetyMarginUs;
        }
        return req;
    }

    int64_t estimatePresentCostUs(int64_t nowUs) const {
        const int64_t p = presentBlockCost.robustEstimate(nowUs);
        return p > 0 ? p : 600;
    }

    bool allowsCameraWarp(int64_t nowUs, int64_t availableWindowUs) const {
        if (state != BudgetState::normal) return false;
        const int64_t req = estimateRequestCostUs(nowUs);
        if (availableWindowUs <= std::max<int64_t>(800, req + kMinSafetyMarginUs) + 200) {
            return false;
        }
        return true;
    }

    bool allowsGeneration(int64_t nowUs, int64_t availableWindowUs, unsigned& outMaxGen) {
        if (state == BudgetState::overloadHold) {
            if (nowUs < holdUntilUs) {
                outMaxGen = 0;
                return false;
            }
            state = BudgetState::recovering;
            allowedMultiplier = 1;
            consecutiveHealthy = 0;
        }

        const int64_t est = (state == BudgetState::recovering && consecutiveHealthy == 0)
            ? 0
            : estimateRequestCostUs(nowUs);
        const int64_t needed = std::max<int64_t>(800, est + kMinSafetyMarginUs);
        if (availableWindowUs <= needed) {
            outMaxGen = 0;
            return false;
        }

        outMaxGen = allowedMultiplier;
        return outMaxGen > 0;
    }
};

} // namespace qw
