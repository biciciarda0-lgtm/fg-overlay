// SPDX-License-Identifier: MIT
#include "diagnostics.h"
#include "dynamic_budget.h"
#include "gpu_sync.h"
#include "pacing.h"
#include "presentation_scheduler.h"
#include "qw_engine.h"
#include "sync_engine.h"
#include <cmath>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <vector>

using namespace qw;

static void check(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}

static std::vector<uint32_t> makePattern(uint32_t w, uint32_t h, int shiftX, int shiftY) {
    std::vector<uint32_t> img(size_t(w) * h, 0xFF202020u);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const int sx = int(x) - shiftX;
            const int sy = int(y) - shiftY;
            const bool checker = (((sx >> 3) + (sy >> 3)) & 1) != 0;
            const uint32_t v = checker ? 200u : 50u;
            img[size_t(y) * w + x] = 0xFF000000u | (v << 16) | (v << 8) | v;
        }
    }
    return img;
}

int main() {
    // 1. FrameIntervalStats P50 / P95 / P99 accuracy
    {
        FrameIntervalStats stats;
        check(stats.p50Ms() < 0.0 && stats.p95Ms() < 0.0 && stats.p99Ms() < 0.0, "empty percentiles");
        for (int i = 1; i <= 100; ++i) stats.addUs(i * 1000); // 1ms..100ms
        check(std::abs(stats.p50Ms() - 50.0) <= 1.0, "p50");
        check(std::abs(stats.p95Ms() - 95.0) <= 1.0, "p95");
        check(std::abs(stats.p99Ms() - 99.0) <= 1.0, "p99");
    }

    // 2. Refresh-aware slot alignment + delayed-start uniform spacing
    {
        IntervalSchedule sch;
        const int64_t display144 = period(144); // ~6944 us
        const int64_t base = 1000000;
        const int64_t span30 = period(30); // ~33333 us
        sch.build(1, 2, base + 100, base, base + span30, base + span30 + 8000,
                  2000, 300, 3, nullptr, display144);
        check(sch.count == 3, "30fps 4x builds 3 slots");
        for (unsigned i = 1; i < sch.count; ++i) {
            check(sch.slots[i].idealTimeUs > sch.slots[i - 1].idealTimeUs + 2000, "strict slot spacing");
            check(sch.slots[i].idealTimeUs < sch.slots[i].safeDeadlineUs, "ideal before deadline");
        }
        check(sch.refreshSnappedCount > 0, "refresh snapping engaged on 144Hz");

        // Delayed start should redistribute cleanly without crashing or inverting deadlines
        IntervalSchedule delayed;
        delayed.build(1, 2, base + 11000, base, base + span30, base + span30 + 8000,
                      2000, 300, 2, nullptr, display144);
        check(delayed.count == 2, "delayed start builds 2 slots");
        check(delayed.slots[1].idealTimeUs > delayed.slots[0].idealTimeUs + 2000, "delayed spacing");
    }

    // 3. Source FPS sweep: 30, 45, 60, 72, 90, 100, 120, 144 FPS across 2x, 3x, 4x @ 144 Hz
    std::cout << "=== Alpha 5.2 Sweep (144 Hz, 60 source frames) ===" << std::endl;
    for (unsigned fps : {30u, 45u, 60u, 72u, 90u, 100u, 120u, 144u}) {
        for (unsigned factor : {2u, 3u, 4u}) {
            Plan p(autoCap(144), 144, true, true, false, false, false, false, true, true, true, true);
            p.priority40 = p.stability41 = p.alpha50 = true;
            p.requestedMultiplier = MultiplierMode(factor - 2);
            p.maxGeneratedPerInterval = factor - 1;
            unsigned generated = 0, peak = 0;
            for (Id id = 1; id <= 60; ++id) {
                Us t = 1000000 + Us(id) * period(fps);
                Frame f{id, t, t + 100, true, {}, id};
                p.take(f, t + 100, true);
                unsigned count = 0;
                Us time = t + 100;
                while (p.mid) {
                    check(p.pairMatches(id - 1, id) && !p.pairMatches(id, id + 1), "stale pair guard");
                    check(++count < factor, "excess phases");
                    time = std::max(time + 650, p.midDue);
                    if (p.action(time, id) != Kind::mid) break;
                    p.result(Kind::mid, Draw::ok, time += 200);
                    ++generated;
                    peak = std::max(peak, count);
                }
                time = std::max(time, p.realDue);
                check(p.action(time, 0) == Kind::real, "real priority preserved");
                p.result(Kind::real, Draw::ok, time + 200);
                check(!p.pairMatches(id - 1, id), "retired pair rejected");
            }
            std::cout << fps << " x" << factor << " generated=" << generated << " peak=" << peak << std::endl;
            if (fps == 144) check(generated == 0, "144fps @ 144Hz must not over-generate");
            else check(generated > 0, "sub-refresh fps generates frames");
            if (fps == 30) check(peak == factor - 1, "30fps hits requested multiplier");
            check((60 + generated) * fps <= 144 * 60, "does not exceed 144Hz display budget");
            p.reset();
            check(!p.mid && !p.schedule50.hasActiveSlot(), "focus reset clears state");
        }
    }

    // 4. Irregular capture intervals (jitter + stall recovery)
    {
        Plan p(autoCap(144), 144, true, true, false, false, false, false, true, true, true, true);
        p.priority40 = p.stability41 = p.alpha50 = true;
        p.requestedMultiplier = MultiplierMode::dynamic3x;
        p.maxGeneratedPerInterval = 2;
        const int64_t dts[] = {16667, 33333, 12000, 80000 /*stall*/, 16667, 16667, 25000, 16667};
        Us t = 2000000;
        Id id = 0;
        for (int64_t dt : dts) {
            t += dt;
            ++id;
            Frame f{id, t, t + 150, true, {}, id};
            p.take(f, t + 150, true);
            if (p.mid) {
                Us cur = std::max(t + 800, p.midDue);
                if (p.action(cur, id) == Kind::mid) p.result(Kind::mid, Draw::ok, cur + 200);
            }
            check(p.action(std::max(t + 150, p.realDue), 0) == Kind::real, "irregular real priority");
            p.result(Kind::real, Draw::ok, std::max(t + 150, p.realDue) + 200);
        }
    }

    // 5. GPU overload and gradual recovery (DynamicGpuBudget)
    {
        DynamicGpuBudget b;
        int64_t t = 1000000;
        for (int i = 0; i < 3; ++i) {
            t += 20000;
            b.observeJob(4500, 2000, 8000, 6000, t, false, false, true);
        }
        check(b.state == BudgetState::overloadHold, "3 misses enter overloadHold");
        unsigned outMax = 99;
        check(!b.allowsGeneration(t + 1000, 5000, outMax) && outMax == 0, "blocked during hold");
        t = b.holdUntilUs + 1000;
        for (int i = 0; i < 5; ++i) {
            t += 16667;
            b.observeJob(800, 100, 1100, 6000, t, true, false, true);
        }
        check(b.state == BudgetState::normal && b.recoveries >= 1, "gradual recovery to normal");
    }

    // 6. BackendRecovery stability: evidence threshold, min QW dwell, exponential backoff
    {
        BackendRecovery r;
        r.missesToFallback = 3;
        r.minQwDwellUs = 2000000;
        check(!r.retire(true, 1000) && !r.retire(true, 2000), "two misses do not trip threshold=3");
        check(r.retire(true, 3000) && r.fallback, "third miss trips fallback");
        check(r.switchToCompatCount == 1, "compat switch count");
        check(r.cooldownRemainingUs(3000) == 5000000, "base 5s cooldown");
        for (unsigned i = 0; i < 30; ++i) r.retire(false, 4000 + i * 16000);
        check(!r.probe(1, 5004000), "pair lock blocks probe on slot != 0");
        check(!r.probe(0, 5002999), "cannot probe before cooldown");
        check(r.probe(0, 5003000) && !r.fallback && r.probeActive, "probe transitions to QW");
        // Within minQwDwellUs, non-fatal misses must NOT immediately bounce back
        check(!r.retire(true, 5100000) && !r.retire(true, 5200000) && !r.retire(true, 5300000),
              "min QW dwell prevents flapping");
        // After dwell expires, miss trips fallback with exponential backoff (10s)
        check(r.retire(true, 7100000) && r.fallback, "post-dwell miss trips fallback");
        check(r.backoffLevel == 1 && r.failedProbeCount == 1, "failed probe bumps backoff");
        check(r.cooldownRemainingUs(7100000) == 10000000, "10s exponential backoff");
    }

    // 7. AdaptiveResolutionControl hysteresis, alignment, and recovery
    {
        uint32_t pw = 0, ph = 0;
        AdaptiveResolutionControl::alignedDimensions(1920, 1080, 0.75f, pw, ph);
        check(pw == 1440 && ph == 810 && (pw % 2 == 0) && (ph % 2 == 0), "1080p 0.75x even aligned");
        AdaptiveResolutionControl::alignedDimensions(2560, 1440, 0.50f, pw, ph);
        check(pw == 1280 && ph == 720, "1440p 0.50x aligned");

        AdaptiveResolutionControl arc;
        int64_t t = 1000000;
        bool switched = false;
        for (int i = 0; i < 6; ++i) {
            t += 16667;
            if (arc.observe(4.0, 2.0, 6.5, 6.0, false, t)) switched = true;
        }
        check(switched && arc.tier == 1 && arc.currentScale() < 1.0f, "downshift under GPU pressure");
        // Dwell blocks immediate second switch
        check(!arc.observe(4.0, 2.0, 6.5, 6.0, false, t + 100000), "dwell blocks oscillation");
        // Sustained cool headroom after dwell restores full resolution
        t += AdaptiveResolutionControl::kMinDwellUs + 100000;
        bool recovered = false;
        for (int i = 0; i < 50; ++i) {
            t += 16667;
            if (arc.observe(0.6, 0.2, 1.0, 8.0, true, t)) recovered = true;
        }
        check(recovered && arc.tier == 0 && arc.currentScale() == 1.0f, "recovered to full resolution");
    }

    // 8. Motion cache reuse across multiple phases + resize invalidation
    {
        QwEngineCpuReference ref;
        ref.resize(64, 48);
        auto a = makePattern(64, 48, 0, 0);
        auto b = makePattern(64, 48, 4, 0);
        check(ref.preparePair(1, 2, a, b, false), "preparePair 1->2");
        check(ref.analysis.motionReuseCount == 0, "first prepare is fresh");
        std::vector<uint32_t> p25, p50, p75;
        check(ref.preparePair(1, 2, a, b, false), "reuse pair for phase 0.25");
        ref.synthesize(0.25f, p25);
        check(ref.preparePair(1, 2, a, b, false), "reuse pair for phase 0.50");
        ref.synthesize(0.50f, p50);
        check(ref.preparePair(1, 2, a, b, false), "reuse pair for phase 0.75");
        ref.synthesize(0.75f, p75);
        check(ref.analysis.motionReuseCount == 3, "motion reused across 3 phases");
        check(p25 != p50 && p50 != p75, "distinct phase outputs");
        // Resize invalidates cache safely
        ref.resize(48, 36);
        check(!ref.analysis.valid && ref.analysis.motionReuseCount == 0, "resize invalidates cache");
    }

    // 9. Stale results, wrong epoch, and fence timeout quarantine
    {
        BoundedFlightRing<3> ring;
        unsigned s0 = 0;
        check(ring.tryAcquire(10, 5, 1000, s0), "acquire slot");
        check(!ring.retire(s0, 10, 4, FenceRetirementState::waitedOk), "wrong epoch rejected");
        check(!ring.retire(s0, 99, 5, FenceRetirementState::waitedOk), "wrong frameId rejected");
        check(!ring.retire(s0, 10, 5, FenceRetirementState::timedOut), "timeout enters quarantine");
        check(ring.quarantined && !ring.canAcquire(), "quarantine blocks further launches");
    }

    // 10. Rev 2: refresh-grid snap anti-bunching guard (144 Hz / 30 FPS 4x)
    {
        IntervalSchedule sched;
        // 30 FPS = 33333 us span, 144 Hz = 6944 us period, 3 generated slots (4x)
        const int64_t t0 = 1000000;
        const int64_t span = 33333;
        const int64_t period = 6944;
        const int64_t minGap = 2500;
        sched.build(1, 2, t0, t0, t0 + span, t0 + span + 10000, minGap, 600, 3, nullptr, period);
        check(sched.count == 3, "rev2 4x schedule builds 3 slots");
        const int64_t minSpacing = std::max(minGap, ((span / 4) * 3) / 4);
        int64_t prev = t0;
        for (unsigned i = 0; i < sched.count; ++i) {
            check(sched.slots[i].idealTimeUs - prev >= minSpacing, "rev2 no bunching between slots");
            prev = sched.slots[i].idealTimeUs;
        }
        check((t0 + span) - prev >= minSpacing, "rev2 no bunching before real target");
    }

    // 11. Rev 2: adaptive resolution steps down BEFORE Compat fallback (unless fatal/timeout)
    {
        qw::AdaptiveResolutionControl ar;
        BackendRecovery rec;
        rec.missesToFallback = 3;
        rec.minQwDwellUs = 2000000;
        int64_t t = 5000000;
        check(ar.canStepDown(), "rev2 starts above min tier");
        bool fellBackBeforeMin = false;
        // Simulate sustained deadline misses at 60 FPS (budget 8.33ms, request 9.5ms, gpu 3.4ms)
        for (int i = 0; i < 80; ++i) {
            t += 200000; // 200ms spacing
            const size_t prevTier = ar.tier;
            bool steppedDown = false;
            if (ar.observe(3.4, 4.7, 9.5, 8.33, false, t)) {
                steppedDown = (ar.tier > prevTier);
                if (steppedDown) {
                    rec.misses = 0;
                    rec.lastSwitchAtUs = t;
                }
            }
            const bool defer = (steppedDown || ar.canStepDown());
            if (!defer && rec.retire(true, t, false, "qw_deadlines_exhausted_at_min_scale")) {
                check(!ar.canStepDown(), "rev2 fallback occurs only after reaching 0.50x");
                break;
            }
            if (defer && rec.fallback) fellBackBeforeMin = true;
        }
        check(!fellBackBeforeMin, "rev2 never falls back while adaptive tiers remain");
        check(!ar.canStepDown() && rec.fallback, "rev2 falls back once exhausted at 0.50x");

        // Fatal/timeout always bypasses adaptive deferral
        BackendRecovery recFatal;
        recFatal.minQwDwellUs = 2000000;
        check(recFatal.retire(true, 1000000, true, "qw_fence_timeout"), "rev2 fatal bypasses dwell");
    }

    // 12. Rev 3 (AUD-02): exact production floor(w/2), floor(h/2) alignment & UV ratio on BOTH axes
    {
        auto prodHalf = [](uint32_t v) -> uint32_t { return std::max(1u, v / 2u); };
        uint32_t pw = 0, ph = 0;
        qw::AdaptiveResolutionControl::alignedDimensions(1922, 1112, 0.75f, pw, ph);
        check(pw == 1442 && ph == 834, "rev3 1922x1112 * 0.75 == 1442x834");
        check((pw % 2u) == 0u && (ph % 2u) == 0u, "rev3 even aligned");
        const uint32_t halfW = prodHalf(1922u); // 961
        const uint32_t halfH = prodHalf(1112u); // 556
        const uint32_t procHalfW = prodHalf(pw); // 721
        const uint32_t procHalfH = prodHalf(ph); // 417
        check(std::fabs(double(procHalfW) / double(halfW) - double(pw) / double(1922u)) < 1e-6, "rev3 even X aligned");
        check(std::fabs(double(procHalfH) / double(halfH) - double(ph) / double(1112u)) < 1e-6, "rev3 even Y aligned");

        // Even dims at 0.50x: 1922x1112 -> 960x556
        qw::AdaptiveResolutionControl::alignedDimensions(1922, 1112, 0.50f, pw, ph);
        check(pw == 960 && ph == 556, "rev3 1922x1112 * 0.50 == 960x556");
        check(std::fabs(double(prodHalf(pw)) / double(halfW) - double(pw) / double(1922u)) < 1e-6, "rev3 0.50x X aligned");
        check(std::fabs(double(prodHalf(ph)) / double(halfH) - double(ph) / double(1112u)) < 1e-6, "rev3 0.50x Y aligned");

        // Odd outW & outH (1921x1111): production floor(w/2) makes flowUv != occUv on BOTH axes!
        const uint32_t oddOutW = 1921u, oddOutH = 1111u;
        qw::AdaptiveResolutionControl::alignedDimensions(oddOutW, oddOutH, 0.75f, pw, ph);
        const double flowUvOddX = double(prodHalf(pw)) / double(prodHalf(oddOutW));
        const double occUvOddX  = double(pw) / double(oddOutW);
        const double flowUvOddY = double(prodHalf(ph)) / double(prodHalf(oddOutH));
        const double occUvOddY  = double(ph) / double(oddOutH);
        check(std::fabs(flowUvOddX - occUvOddX) > 1e-5, "rev3 odd X needs separate flowUv and occUv");
        check(std::fabs(flowUvOddY - occUvOddY) > 1e-5, "rev3 odd Y needs separate flowUv and occUv");
    }

    std::cout << "alpha52_test: ALL regression suites passed" << std::endl;
    return 0;
}
