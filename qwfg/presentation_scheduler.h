// SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>

namespace qw {

static constexpr unsigned kMaxGeneratedPerInterval = 3;

struct GeneratedSlot {
    unsigned index = 0;          // 0..2
    float phase = 0.5f;          // interpolation phase alpha in (0, 1)
    int64_t idealTimeUs = 0;     // target presentation time
    int64_t safeDeadlineUs = 0;  // latest safe delivery deadline before next real
    bool active = false;
    bool completed = false;
    bool presented = false;
    bool lateAllowed = false;
};

struct IntervalSchedule {
    uint64_t prevFrameId = 0;
    uint64_t currFrameId = 0;
    int64_t realIdealUs = 0;
    int64_t realDeadlineUs = 0;

    unsigned count = 0;          // 0..3 generated frames scheduled in this interval
    unsigned cursor = 0;         // next generated slot index to present
    std::array<GeneratedSlot, kMaxGeneratedPerInterval> slots{};

    uint64_t lateAllowedPresentCount = 0;
    uint64_t preemptedCount = 0;

    void clear() {
        prevFrameId = currFrameId = 0;
        realIdealUs = realDeadlineUs = 0;
        count = cursor = 0;
        for (auto& s : slots) s = {};
    }

    // Build a bounded schedule for N in [0, 3] generated frames between lastRealPresentUs
    // and realTargetUs, with arbitrary phases (or uniform 1/(N+1), 2/(N+1), ... if phases==nullptr).
    // Separates each slot's idealTimeUs from its safeDeadlineUs.
    void build(uint64_t prevId, uint64_t currId, int64_t nowUs,
               int64_t lastRealPresentUs, int64_t realTargetUs, int64_t realExpiryUs,
               int64_t minGapUs, int64_t drawCostUs, unsigned requestedCount,
               const float* customPhases = nullptr) {
        clear();
        prevFrameId = prevId;
        currFrameId = currId;
        realIdealUs = realTargetUs;
        realDeadlineUs = realExpiryUs;

        const unsigned n = std::min(kMaxGeneratedPerInterval, requestedCount);
        if (n == 0) return;

        const int64_t anchorStart = std::max(nowUs, lastRealPresentUs > 0 ? lastRealPresentUs + minGapUs : nowUs);
        const int64_t latestSafeEnd = realTargetUs - minGapUs - std::max<int64_t>(250, drawCostUs);
        if (latestSafeEnd <= anchorStart) return;

        const int64_t span = std::max<int64_t>(1, realTargetUs - (lastRealPresentUs > 0 ? lastRealPresentUs : nowUs));
        unsigned built = 0;
        for (unsigned i = 0; i < n; ++i) {
            const float alpha = customPhases
                ? std::clamp(customPhases[i], 0.05f, 0.95f)
                : static_cast<float>(i + 1) / static_cast<float>(n + 1);

            const int64_t ideal = (lastRealPresentUs > 0 ? lastRealPresentUs : nowUs) +
                                  static_cast<int64_t>(static_cast<double>(span) * static_cast<double>(alpha));
            // Reserve time for any remaining generated slots plus the next real frame.
            const int64_t remainingAfter = static_cast<int64_t>(n - 1 - i) * (minGapUs + std::max<int64_t>(250, drawCostUs));
            const int64_t safeDeadline = latestSafeEnd - remainingAfter;
            const int64_t slotEarliest = (built > 0)
                ? (slots[built - 1].idealTimeUs + minGapUs)
                : anchorStart;

            if (safeDeadline <= slotEarliest) break;

            GeneratedSlot& s = slots[built];
            s.index = built;
            s.phase = alpha;
            s.idealTimeUs = std::clamp(ideal, slotEarliest, safeDeadline - 1);
            s.safeDeadlineUs = safeDeadline;
            s.active = true;
            s.completed = false;
            s.presented = false;
            s.lateAllowed = false;
            ++built;
        }
        count = built;
    }

    bool hasActiveSlot() const {
        return cursor < count && slots[cursor].active && !slots[cursor].presented;
    }

    const GeneratedSlot* currentSlot() const {
        return hasActiveSlot() ? &slots[cursor] : nullptr;
    }

    // Allows a late generated frame (now > idealTimeUs) ONLY when:
    // 1. No real frame is waiting in capture (!captureWaiting)
    // 2. Current time is still strictly before safeDeadlineUs
    // 3. Presenting now + drawCostUs + minGapUs cannot interfere with realIdealUs
    bool canPresentCurrent(int64_t nowUs, bool isCompleted, bool captureWaiting,
                           int64_t drawCostUs, int64_t minGapUs) {
        if (!hasActiveSlot() || !isCompleted || captureWaiting) return false;
        GeneratedSlot& s = slots[cursor];
        if (nowUs >= s.safeDeadlineUs) return false;
        if (nowUs + std::max<int64_t>(250, drawCostUs) + minGapUs > realIdealUs) return false;
        if (nowUs < s.idealTimeUs) return false;
        if (nowUs > s.idealTimeUs) {
            s.lateAllowed = true;
            ++lateAllowedPresentCount;
        }
        return true;
    }

    void markPresented() {
        if (!hasActiveSlot()) return;
        slots[cursor].presented = true;
        slots[cursor].active = false;
        ++cursor;
    }

    // Real frames always have priority: withdraw all remaining generated slots.
    bool preemptForReal() {
        if (!hasActiveSlot()) return false;
        for (unsigned i = cursor; i < count; ++i) {
            slots[i].active = false;
        }
        cursor = count;
        ++preemptedCount;
        return true;
    }
};

} // namespace qw
