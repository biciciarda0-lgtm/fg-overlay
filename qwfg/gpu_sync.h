// SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace qw {

enum class FenceRetirementState : uint8_t {
    idle = 0,
    submitted = 1,
    polledReady = 2,
    waitedOk = 3,
    timedOut = 4,
    deviceLost = 5
};

struct SubmissionTiming {
    int64_t enqueueToSubmitUs = -1;
    int64_t queueSubmitCpuUs = -1;
    int64_t overlapUs = -1;
    int64_t fenceWaitUs = -1;
    int64_t submitToCompletionUs = -1;
    int64_t gpuComputeUs = -1;   // -1 = unknown/unavailable
    int64_t queueDelayUs = -1;   // -1 = unknown/unavailable
    int64_t hostOutputUs = -1;

    bool submitToCompletionValid = false;
    bool gpuComputeValid = false;
    bool queueDelayValid = false;

    FenceRetirementState retirement = FenceRetirementState::idle;

    static SubmissionTiming fromMeasured(int64_t enqueueToSubmit,
                                         double queueMs, double overlapMs,
                                         double fenceMs, double gpuMs,
                                         int64_t hostOutUs, bool fenceAlreadyReady,
                                         FenceRetirementState ret) {
        SubmissionTiming t{};
        t.enqueueToSubmitUs = enqueueToSubmit >= 0 ? enqueueToSubmit : -1;
        t.hostOutputUs = hostOutUs >= 0 ? hostOutUs : -1;
        t.retirement = fenceAlreadyReady ? FenceRetirementState::polledReady : ret;

        const bool hostTimesValid =
            (ret == FenceRetirementState::waitedOk || ret == FenceRetirementState::polledReady) &&
            std::isfinite(queueMs) && queueMs >= 0.0 &&
            std::isfinite(overlapMs) && overlapMs >= 0.0 &&
            std::isfinite(fenceMs) && fenceMs >= 0.0;

        if (hostTimesValid) {
            t.queueSubmitCpuUs = static_cast<int64_t>(queueMs * 1000.0);
            t.overlapUs = static_cast<int64_t>(overlapMs * 1000.0);
            t.fenceWaitUs = static_cast<int64_t>(fenceMs * 1000.0);
            t.submitToCompletionUs = t.queueSubmitCpuUs + t.overlapUs + t.fenceWaitUs;
            t.submitToCompletionValid = true;
        }

        // Only treat GPU timestamps as valid when strictly positive, finite, and
        // bounded within the overlapping submit-to-completion interval (+250 us clock skew tolerance).
        if (t.submitToCompletionValid && std::isfinite(gpuMs) && gpuMs > 0.0) {
            const int64_t gpuUs = static_cast<int64_t>(gpuMs * 1000.0);
            if (gpuUs > 0 && gpuUs <= t.submitToCompletionUs + 250) {
                t.gpuComputeUs = gpuUs;
                t.gpuComputeValid = true;
                t.queueDelayUs = std::max<int64_t>(0, t.submitToCompletionUs - gpuUs);
                t.queueDelayValid = true;
            }
        }
        // When gpuComputeValid is false, gpuComputeUs and queueDelayUs remain -1 (unknown).
        return t;
    }
};

// Bounded flight slot tracker to prevent unbounded queues and premature resource reuse.
// No resource slot may be reused until its fence has retired cleanly.
template <unsigned Capacity = 2>
struct BoundedFlightRing {
    static_assert(Capacity >= 1 && Capacity <= 4, "Flight ring must stay strictly bounded (1..4)");

    struct Slot {
        uint64_t frameId = 0;
        uint64_t epoch = 0;
        int64_t submittedAtUs = 0;
        FenceRetirementState state = FenceRetirementState::idle;
        bool resourceOwnedByGpu = false;
    };

    std::array<Slot, Capacity> slots{};
    unsigned head = 0;
    unsigned inFlight = 0;
    uint64_t totalSubmitted = 0;
    uint64_t totalRetired = 0;
    uint64_t reuseBlockedCount = 0;
    uint64_t timeoutCount = 0;
    bool quarantined = false;

    bool canAcquire() const {
        if (quarantined || inFlight >= Capacity) return false;
        return !slots[head].resourceOwnedByGpu && slots[head].state == FenceRetirementState::idle;
    }

    bool tryAcquire(uint64_t frameId, uint64_t epoch, int64_t nowUs, unsigned& outSlot) {
        if (!canAcquire()) {
            ++reuseBlockedCount;
            return false;
        }
        outSlot = head;
        slots[head] = {frameId, epoch, nowUs, FenceRetirementState::submitted, true};
        head = (head + 1) % Capacity;
        ++inFlight;
        ++totalSubmitted;
        return true;
    }

    bool retire(unsigned slotIdx, uint64_t frameId, uint64_t epoch, FenceRetirementState outcome) {
        if (slotIdx >= Capacity) return false;
        auto& s = slots[slotIdx];
        if (!s.resourceOwnedByGpu || s.frameId != frameId || s.epoch != epoch) return false;
        if (s.state != FenceRetirementState::submitted) return false;
        if (outcome == FenceRetirementState::timedOut || outcome == FenceRetirementState::deviceLost) {
            s.state = outcome;
            // Do NOT clear resourceOwnedByGpu on timeout: GPU may still touch it.
            if (outcome == FenceRetirementState::timedOut) {
                ++timeoutCount;
                quarantined = true;
            } else {
                quarantined = true;
                // Device lost guarantees no further GPU execution.
                s.resourceOwnedByGpu = false;
                if (inFlight > 0) --inFlight;
            }
            return false;
        }
        if (outcome != FenceRetirementState::polledReady && outcome != FenceRetirementState::waitedOk)
            return false;
        s.state = FenceRetirementState::idle;
        s.resourceOwnedByGpu = false;
        s.frameId = 0;
        s.epoch = 0;
        if (inFlight > 0) --inFlight;
        ++totalRetired;
        return true;
    }

    // Release a slot acquired before vkQueueSubmit when a pre-submit error prevents
    // GPU submission. Never quarantines the ring since the GPU never owned the work.
    bool releaseUnused(unsigned slotIdx, uint64_t frameId, uint64_t epoch) {
        if (slotIdx >= Capacity) return false;
        auto& s = slots[slotIdx];
        if (!s.resourceOwnedByGpu || s.frameId != frameId || s.epoch != epoch) return false;
        if (s.state != FenceRetirementState::submitted) return false;
        s = {};
        if (inFlight > 0) --inFlight;
        if (head == (slotIdx + 1) % Capacity && inFlight == 0) head = slotIdx;
        return true;
    }

    void resetIfIdle() {
        if (inFlight == 0 && !quarantined) {
            for (auto& s : slots) s = {};
            head = 0;
        }
    }
};

} // namespace qw
