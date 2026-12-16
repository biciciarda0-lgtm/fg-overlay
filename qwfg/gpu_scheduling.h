// SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <cstdint>
#include <utility>

namespace qw {

// Requested GPU thread priority mode (scoped to the DXGI device via
// IDXGIDevice::SetGPUThreadPriority, NOT process-wide GPU scheduling).
enum class GpuPriorityMode : uint8_t {
    normal = 0,
    adaptiveHigh = 1,
    high = 2
};

// Confirmed applied DXGI device GPU thread priority state.
enum class GpuPriorityState : uint8_t {
    normal = 0,
    elevated = 1,
    high = 2,
    unsupported = 3
};

inline const char* gpuPriorityStateName(GpuPriorityState s) {
    switch (s) {
        case GpuPriorityState::normal: return "dxgi_normal";
        case GpuPriorityState::elevated: return "dxgi_elevated";
        case GpuPriorityState::high: return "dxgi_high";
        case GpuPriorityState::unsupported: return "unsupported";
    }
    return "dxgi_normal";
}

// Optional, adaptive DXGI device GPU thread priority controller.
// - Safe default is normal priority (0).
// - Realtime priority is never supported or silently enabled.
// - Tracks requested, applied, and original priorities separately.
// - Applied state is updated ONLY after the Windows API reports success.
// - Failed elevation/demotion preserves the last confirmed applied state.
// - Bounded restoration retries with explicit failure tracking.
// - Anti-starvation cap prevents continuous elevation from starving the game.
struct GpuPriorityController {
    GpuPriorityMode requestedMode = GpuPriorityMode::normal;
    GpuPriorityState appliedState = GpuPriorityState::normal;

    int originalDxgiPriority = 0;
    int requestedDxgiPriority = 0;
    int appliedDxgiPriority = 0;

    bool originalCaptured = false;
    bool supported = true;
    bool restoreAttempted = false;
    bool restoreSucceeded = false;
    bool restoreFailed = false;

    uint64_t elevations = 0;
    uint64_t demotions = 0;
    uint64_t failures = 0;
    uint64_t restoreRetries = 0;
    uint64_t starvationDemotions = 0;

    unsigned pressureRun = 0;
    unsigned calmRun = 0;
    int64_t lastChangeUs = 0;
    int64_t elevatedSinceUs = 0;
    int64_t cooldownUntilUs = 0;

    static constexpr int kElevatedDxgiPriority = 2;
    static constexpr int kHighDxgiPriority = 4;
    static constexpr int64_t kHysteresisDwellUs = 500000;        // 500 ms
    static constexpr int64_t kMaxContinuousElevationUs = 2000000; // 2.0 s anti-starvation cap
    static constexpr int64_t kStarvationCooldownUs = 500000;    // 500 ms cooldown
    static constexpr unsigned kMaxRestoreRetries = 3;

    // Configure requested mode. Returns false if an unsupported mode (e.g.
    // realtime or out-of-range) was requested; falls back safely to normal.
    bool configure(GpuPriorityMode mode, bool realtimeRequested = false) {
        if (realtimeRequested || static_cast<uint8_t>(mode) > static_cast<uint8_t>(GpuPriorityMode::high)) {
            requestedMode = GpuPriorityMode::normal;
            requestedDxgiPriority = originalDxgiPriority;
            supported = false;
            return false;
        }
        requestedMode = mode;
        supported = true;
        pressureRun = 0;
        calmRun = 0;
        return true;
    }

    void recordOriginal(int origPriority) {
        if (!originalCaptured) {
            originalDxgiPriority = origPriority;
            appliedDxgiPriority = origPriority;
            requestedDxgiPriority = origPriority;
            appliedState = stateFromPriority(origPriority);
            originalCaptured = true;
        }
    }

    GpuPriorityState stateFromPriority(int prio) const {
        if (!supported) return GpuPriorityState::unsupported;
        if (prio <= originalDxgiPriority) return GpuPriorityState::normal;
        if (prio >= kHighDxgiPriority) return GpuPriorityState::high;
        return GpuPriorityState::elevated;
    }

    // Evaluates whether a priority change should be requested.
    // Never changes appliedState until onApplyResult(..., true, ...) is called.
    // Never elevates on invalid/unavailable GPU timing samples.
    std::pair<bool, int> evaluate(int64_t nowUs, bool timingValid,
                                  double gpuComputeMs, double fenceWaitMs,
                                  double queuePressure, bool queuePressureValid) {
        if (!originalCaptured || !supported) {
            return {false, appliedDxgiPriority};
        }

        if (requestedMode == GpuPriorityMode::normal) {
            if (appliedDxgiPriority != originalDxgiPriority) {
                requestedDxgiPriority = originalDxgiPriority;
                return {true, originalDxgiPriority};
            }
            return {false, appliedDxgiPriority};
        }

        if (requestedMode == GpuPriorityMode::high) {
            if (appliedDxgiPriority != kHighDxgiPriority) {
                requestedDxgiPriority = kHighDxgiPriority;
                return {true, kHighDxgiPriority};
            }
            return {false, appliedDxgiPriority};
        }

        // Anti-starvation: do not allow continuous adaptive elevation past
        // kMaxContinuousElevationUs; demote briefly so the game is never starved.
        if (appliedDxgiPriority > originalDxgiPriority && elevatedSinceUs > 0 &&
            nowUs - elevatedSinceUs >= kMaxContinuousElevationUs) {
            ++starvationDemotions;
            cooldownUntilUs = nowUs + kStarvationCooldownUs;
            requestedDxgiPriority = originalDxgiPriority;
            return {true, originalDxgiPriority};
        }

        if (nowUs < cooldownUntilUs) {
            return {false, appliedDxgiPriority};
        }

        // Do not trigger adaptive elevation on invalid/unavailable timing samples.
        if (!timingValid) {
            pressureRun = 0;
            return {false, appliedDxgiPriority};
        }

        const bool queueDominated =
            (fenceWaitMs > 1.5 && gpuComputeMs > 0.0 && fenceWaitMs > gpuComputeMs * 2.5) ||
            (queuePressureValid && queuePressure >= 0.55);
        const bool calm =
            (fenceWaitMs >= 0.0 && fenceWaitMs <= 1.0) &&
            (!queuePressureValid || queuePressure < 0.25);

        if (queueDominated) {
            ++pressureRun;
            calmRun = 0;
        } else if (calm) {
            ++calmRun;
            pressureRun = 0;
        } else {
            pressureRun = 0;
            calmRun = 0;
        }

        if (appliedDxgiPriority <= originalDxgiPriority && pressureRun >= 3 &&
            (!lastChangeUs || nowUs - lastChangeUs >= kHysteresisDwellUs)) {
            requestedDxgiPriority = kElevatedDxgiPriority;
            return {true, kElevatedDxgiPriority};
        }

        if (appliedDxgiPriority == kElevatedDxgiPriority && pressureRun >= 8 &&
            (!lastChangeUs || nowUs - lastChangeUs >= kHysteresisDwellUs)) {
            requestedDxgiPriority = kHighDxgiPriority;
            return {true, kHighDxgiPriority};
        }

        if (appliedDxgiPriority > originalDxgiPriority && calmRun >= 16 &&
            (!lastChangeUs || nowUs - lastChangeUs >= kHysteresisDwellUs)) {
            requestedDxgiPriority = originalDxgiPriority;
            return {true, originalDxgiPriority};
        }

        return {false, appliedDxgiPriority};
    }

    // Updates applied state ONLY when ok == true.
    // On failure (ok == false), preserves the last confirmed appliedDxgiPriority
    // and appliedState.
    void onApplyResult(int targetPriority, bool ok, int64_t nowUs) {
        requestedDxgiPriority = targetPriority;
        if (!ok) {
            ++failures;
            pressureRun = 0;
            calmRun = 0;
            lastChangeUs = nowUs;
            // Preserve last confirmed appliedDxgiPriority and appliedState.
            return;
        }

        if (targetPriority > appliedDxgiPriority) {
            ++elevations;
            if (appliedDxgiPriority <= originalDxgiPriority) {
                elevatedSinceUs = nowUs;
            }
        } else if (targetPriority < appliedDxgiPriority) {
            ++demotions;
            if (targetPriority <= originalDxgiPriority) {
                elevatedSinceUs = 0;
            }
        }

        appliedDxgiPriority = targetPriority;
        appliedState = stateFromPriority(targetPriority);
        lastChangeUs = nowUs;
        pressureRun = 0;
        calmRun = 0;
    }

    template <class ApplyFn>
    bool applyIfNeeded(int64_t nowUs, bool timingValid, double gpuComputeMs,
                       double fenceWaitMs, double queuePressure,
                       bool queuePressureValid, ApplyFn&& applyFn) {
        auto [changed, target] = evaluate(nowUs, timingValid, gpuComputeMs,
                                          fenceWaitMs, queuePressure, queuePressureValid);
        if (!changed) return true;
        const bool ok = applyFn(target);
        onApplyResult(target, ok, nowUs);
        return ok;
    }

    // Bounded restoration retries. Preserves appliedDxgiPriority if all retries fail.
    template <class ApplyFn>
    bool restore(ApplyFn&& applyFn) {
        if (!originalCaptured) return true;
        restoreAttempted = true;
        requestedDxgiPriority = originalDxgiPriority;
        if (appliedDxgiPriority == originalDxgiPriority) {
            restoreSucceeded = true;
            restoreFailed = false;
            appliedState = stateFromPriority(originalDxgiPriority);
            elevatedSinceUs = 0;
            return true;
        }

        for (unsigned attempt = 0; attempt < kMaxRestoreRetries; ++attempt) {
            if (attempt > 0) ++restoreRetries;
            if (applyFn(originalDxgiPriority)) {
                appliedDxgiPriority = originalDxgiPriority;
                appliedState = stateFromPriority(originalDxgiPriority);
                elevatedSinceUs = 0;
                restoreSucceeded = true;
                restoreFailed = false;
                return true;
            }
            ++failures;
        }

        // All retries failed: preserve last confirmed applied state and flag failure.
        restoreSucceeded = false;
        restoreFailed = true;
        return false;
    }
};

} // namespace qw
