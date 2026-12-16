// SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace qw {

// Independent PLL-inspired source cadence estimator.
// Operates strictly on source timestamps (WGC SystemRelativeTime) and never
// mixes them with presentation timestamps. Provides robust outlier/jitter
// rejection, stall recovery, step-change re-lock, and refresh-rate awareness.
struct CadencePll {
    static constexpr int64_t kMinPeriodUs = 2000;      // 500 FPS upper bound
    static constexpr int64_t kMaxPeriodUs = 50000;     // 20 FPS / stall boundary
    static constexpr int64_t kMinJitterFloorUs = 400;  // 0.4 ms floor for outlier band
    static constexpr unsigned kLockThreshold = 3;      // consecutive in-band intervals to lock
    static constexpr unsigned kShiftThreshold = 3;     // consecutive shifted intervals to re-lock

    int64_t lastSourceUs = 0;
    uint64_t lastFrameId = 0;

    int64_t periodUs = 0;          // estimated source frame interval (1/FPS)
    int64_t jitterUs = 0;          // robust EWMA of |dt - periodUs|
    int64_t phaseErrorUs = 0;      // signed dt - periodUs on last accepted update
    int64_t predictedNextUs = 0;   // predicted next source timestamp

    unsigned lockRun = 0;
    unsigned shiftRun = 0;
    int shiftDir = 0;              // -1 faster, +1 slower
    int64_t shiftAccumUs = 0;

    bool locked = false;
    uint64_t sampleCount = 0;
    uint64_t outlierCount = 0;
    uint64_t stallCount = 0;
    uint64_t stepChanges = 0;

    void reset() {
        *this = {};
    }

    void onStall(int64_t sourceUs, uint64_t frameId) {
        // Stall recovery: preserve periodUs as a prior if already known,
        // but drop phase lock so we do not extrapolate across a gap.
        ++stallCount;
        locked = false;
        lockRun = 0;
        shiftRun = 0;
        shiftDir = 0;
        shiftAccumUs = 0;
        phaseErrorUs = 0;
        lastSourceUs = sourceUs;
        lastFrameId = frameId;
        predictedNextUs = (periodUs > 0 && sourceUs > 0) ? sourceUs + periodUs : 0;
    }

    // Observe a source frame timestamp and frame ID.
    // Returns true if the interval was continuous and accepted into cadence tracking.
    bool observe(int64_t sourceUs, uint64_t frameId, bool trusted = true) {
        if (sourceUs <= 0 || !trusted) {
            onStall(sourceUs > 0 ? sourceUs : lastSourceUs, frameId);
            return false;
        }
        if (lastSourceUs <= 0 || lastFrameId == 0) {
            lastSourceUs = sourceUs;
            lastFrameId = frameId;
            return false;
        }

        const int64_t dt = sourceUs - lastSourceUs;
        const bool idContiguous = (frameId == lastFrameId + 1);

        if (dt < kMinPeriodUs || dt >= kMaxPeriodUs || !idContiguous) {
            onStall(sourceUs, frameId);
            return false;
        }

        lastSourceUs = sourceUs;
        lastFrameId = frameId;
        ++sampleCount;

        if (periodUs <= 0) {
            periodUs = dt;
            jitterUs = kMinJitterFloorUs;
            phaseErrorUs = 0;
            lockRun = 1;
            predictedNextUs = sourceUs + periodUs;
            return true;
        }

        const int64_t err = dt - periodUs;
        const int64_t absErr = err >= 0 ? err : -err;
        const int64_t band = std::max<int64_t>(periodUs / 6, std::max<int64_t>(jitterUs * 3, kMinJitterFloorUs * 3));

        if (absErr <= band) {
            // In-band sample: standard damped PLL proportional-integral update.
            // Alpha = 1/4 when acquiring, 1/8 when locked.
            const int64_t gainDiv = locked ? 8 : 4;
            periodUs = std::clamp<int64_t>(periodUs + err / gainDiv, kMinPeriodUs, kMaxPeriodUs);
            jitterUs = (jitterUs * 7 + std::max<int64_t>(absErr, kMinJitterFloorUs)) / 8;
            phaseErrorUs = err;
            shiftRun = 0;
            shiftDir = 0;
            shiftAccumUs = 0;
            if (lockRun < kLockThreshold) ++lockRun;
            if (lockRun >= kLockThreshold) locked = true;
        } else {
            // Outlier or genuine cadence step change.
            ++outlierCount;
            const int dir = err > 0 ? 1 : -1;
            if (dir == shiftDir) {
                ++shiftRun;
                shiftAccumUs += dt;
            } else {
                shiftDir = dir;
                shiftRun = 1;
                shiftAccumUs = dt;
            }

            if (shiftRun >= kShiftThreshold) {
                // Confirmed step change (e.g. 60 -> 90 or 120 -> 72 FPS): re-lock cleanly.
                periodUs = std::clamp<int64_t>(shiftAccumUs / static_cast<int64_t>(shiftRun), kMinPeriodUs, kMaxPeriodUs);
                jitterUs = std::max<int64_t>(kMinJitterFloorUs, periodUs / 16);
                phaseErrorUs = 0;
                lockRun = kLockThreshold;
                locked = true;
                shiftRun = 0;
                shiftDir = 0;
                shiftAccumUs = 0;
                ++stepChanges;
            } else {
                // Single or brief outlier: clamp innovation so one spike cannot detune the PLL.
                const int64_t clampedErr = std::clamp<int64_t>(err, -periodUs / 16, periodUs / 16);
                periodUs = std::clamp<int64_t>(periodUs + clampedErr / 4, kMinPeriodUs, kMaxPeriodUs);
                phaseErrorUs = err;
            }
        }

        predictedNextUs = sourceUs + periodUs;
        return true;
    }

    double estimatedSourceFps() const {
        return periodUs > 0 ? 1000000.0 / static_cast<double>(periodUs) : 0.0;
    }

    // Refresh-rate aware: conservative lower-bound interval for scheduling safety.
    int64_t safeIntervalUs() const {
        if (periodUs <= 0) return 0;
        const int64_t margin = std::min<int64_t>(periodUs / 4, jitterUs);
        return std::max<int64_t>(kMinPeriodUs, periodUs - margin);
    }

    // How many generated frames (0..maxGen, max 3) fit cleanly inside one source
    // interval on a display with displayPeriodUs.
    unsigned targetGeneratedCount(int64_t displayPeriodUs, unsigned maxGen = 3) const {
        if (displayPeriodUs <= 0 || periodUs <= 0) return 0;
        const unsigned cap = std::min(3u, maxGen);
        // Require source interval to exceed displayPeriodUs by at least 1/16th
        // so >= display-rate sources (e.g. 144 FPS @ 144 Hz) target 0 generated frames.
        if (periodUs <= displayPeriodUs + displayPeriodUs / 16) return 0;
        // Number of total frames per source interval = floor(periodUs / displayPeriodUs).
        // Generated frames = total - 1, clamped to [0, cap].
        const unsigned totalSlots = static_cast<unsigned>(periodUs / displayPeriodUs);
        if (totalSlots <= 1) return 0;
        return std::min(cap, totalSlots - 1);
    }

    // Fractional spare ratio in [0.0, 3.0] for fractional scheduling (e.g. 90 FPS @ 144 Hz).
    double spareDisplaySlots(int64_t displayPeriodUs) const {
        if (displayPeriodUs <= 0 || periodUs <= displayPeriodUs + displayPeriodUs / 16) return 0.0;
        return std::clamp(static_cast<double>(periodUs - displayPeriodUs) / static_cast<double>(displayPeriodUs),
                          0.0, 3.0);
    }
};

} // namespace qw
