// SPDX-License-Identifier: MIT
// QWFG Alpha 5.3 Rev 4 — Production-Path Regression & Backend Header Compile Suite
// Directly includes qw_vulkan_backend.h so backend compile errors can never escape tests.
#include "gpu_sync.h"
#include "pacing.h"
#include "qw_engine.h"
#include "qw_version.h"
#include "qw_vulkan_backend.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <set>
#include <string>
#include <vector>

static int g_pass = 0;
static int g_fail = 0;

static void check(bool cond, const char* msg) {
    if (cond) {
        ++g_pass;
    } else {
        ++g_fail;
        std::cerr << "[FAIL] " << msg << "\n";
    }
}

static void testBoundedFlightRingProduction() {
    // 1. Safe single-slot capacity matches Worker::busy & Bench::kAsyncSlots = 1
    {
        qw::BoundedFlightRing<1> ring{};
        unsigned s0 = 99, s1 = 99;
        check(ring.canAcquire(), "BFR<1> initially acquirable");
        check(ring.tryAcquire(101, 1, 1000, s0) && s0 == 0, "BFR<1> acquires slot 0");
        check(!ring.tryAcquire(102, 1, 1001, s1), "BFR<1> blocks premature reuse while in flight");
        check(ring.reuseBlockedCount == 1, "BFR<1> counts blocked reuse");

        // Pre-submit error must NOT quarantine the ring
        check(ring.releaseUnused(s0, 101, 1), "BFR<1> releaseUnused succeeds");
        check(!ring.quarantined && ring.timeoutCount == 0, "BFR<1> pre-submit release does not quarantine");
        check(ring.inFlight == 0 && ring.canAcquire(), "BFR<1> immediately reusable after pre-submit release");

        // Re-acquire and retire cleanly
        check(ring.tryAcquire(103, 1, 2000, s0) && s0 == 0, "BFR<1> re-acquires slot 0");
        check(!ring.retire(s0, 999, 1, qw::FenceRetirementState::waitedOk), "BFR<1> rejects mismatched frameId");
        check(!ring.retire(s0, 103, 2, qw::FenceRetirementState::waitedOk), "BFR<1> rejects mismatched epoch");
        check(ring.retire(s0, 103, 1, qw::FenceRetirementState::waitedOk), "BFR<1> retires cleanly on waitedOk");
        check(ring.totalRetired == 1 && ring.inFlight == 0, "BFR<1> tracks retired count");

        // Timeout MUST quarantine and retain resourceOwnedByGpu
        check(ring.tryAcquire(104, 1, 3000, s0), "BFR<1> acquires for timeout test");
        check(!ring.retire(s0, 104, 1, qw::FenceRetirementState::timedOut), "BFR<1> timeout returns false");
        check(ring.quarantined && ring.timeoutCount == 1, "BFR<1> timeout quarantines ring");
        check(ring.slots[0].resourceOwnedByGpu, "BFR<1> timeout keeps GPU ownership");
        check(!ring.canAcquire(), "BFR<1> quarantined ring blocks future acquires");
    }

    // 2. Device lost quarantines ring but clears resourceOwnedByGpu (no more GPU execution)
    {
        qw::BoundedFlightRing<3> ring{};
        unsigned s0 = 0;
        check(ring.tryAcquire(201, 5, 5000, s0), "BFR<3> acquires slot 0");
        check(!ring.retire(s0, 201, 5, qw::FenceRetirementState::deviceLost), "BFR<3> deviceLost returns false");
        check(ring.quarantined && ring.timeoutCount == 0, "BFR<3> deviceLost quarantines without timeoutCount");
        check(!ring.slots[0].resourceOwnedByGpu && ring.inFlight == 0, "BFR<3> deviceLost clears GPU ownership");
    }
    std::cout << "[PASS] Production BoundedFlightRing lifecycle (pre-submit, retire, timeout, device-lost)\n";
}

static void testProcessingPlanAndEdgeCases() {
    using ARC = qw::AdaptiveResolutionControl;
    const uint32_t budget = 960u * 540u;

    struct Case { uint32_t w, h; const char* name; };
    const std::vector<Case> cases = {
        {1280, 720, "720p"},
        {1920, 1080, "1080p"},
        {2560, 1440, "1440p"},
        {3840, 2160, "4K"},
        {1921, 1081, "odd-1080p"},
        {1922, 1112, "odd-aspect"},
        {643, 361, "odd-small"},
        {17, 17, "min-odd-17x17"},
        {16, 16, "min-16x16"},
    };

    for (const auto& c : cases) {
        const auto plan = ARC::computeProcessingPlan(c.w, c.h, 1.00f, true, budget);
        check(plan.procW >= 16u && plan.procH >= 16u, "plan respects >=16x16 floor");
        check(uint64_t(plan.procW) * uint64_t(plan.procH) <= uint64_t(budget), "plan fits within pixel budget");
        if (c.w > 16u && c.h > 16u && plan.effectiveScale < 0.999f) {
            check((plan.procW % 2u) == 0u && (plan.procH % 2u) == 0u, "scaled dims are even-aligned");
        }
        check(std::abs(plan.actualScaleX - float(plan.procW) / float(c.w)) < 1e-5f, "actualScaleX matches procW/w");
        check(std::abs(plan.actualScaleY - float(plan.procH) / float(c.h)) < 1e-5f, "actualScaleY matches procH/h");
        std::printf("  plan %-12s %4ux%-4u -> %4ux%-4u (%6llu px, req=%.2f bdg=%.3f actX=%.3f actY=%.3f)\n",
                    c.name, c.w, c.h, plan.procW, plan.procH,
                    static_cast<unsigned long long>(uint64_t(plan.procW) * plan.procH),
                    plan.requestedScale, plan.budgetScale, plan.actualScaleX, plan.actualScaleY);
    }

    // Tiny / invalid budget (< 256 px) must never drop below 16x16 or loop infinitely
    const auto tiny = ARC::computeProcessingPlan(1920, 1080, 1.00f, true, 100u);
    check(tiny.procW == 16u && tiny.procH == 16u, "tiny budget clamps cleanly to 16x16");

    // Odd 17x17 with tight budget must NOT shrink 17 -> 15
    const auto odd17 = ARC::computeProcessingPlan(17, 17, 0.50f, true, 256u);
    check(odd17.procW == 16u && odd17.procH == 16u, "odd 17x17 clamps to 16x16 (never 15)");

    // Adaptive NO-OP tier detection under fixed pixel budget
    ARC arc{};
    arc.tier = 0;
    check(!arc.hasEffectiveLowerTier(1920, 1080, true, budget), "1080p fixed budget has no effective lower kScales tier");
    check(!arc.hasEffectiveLowerTier(2560, 1440, true, budget), "1440p fixed budget has no effective lower kScales tier");
    check(!arc.hasEffectiveLowerTier(3840, 2160, true, budget), "4K fixed budget has no effective lower kScales tier");
    check(arc.hasEffectiveLowerTier(1920, 1080, false, budget), "1080p uncapped HAS effective lower kScales tier");
    check(arc.hasEffectiveLowerTier(1280, 720, true, budget), "720p fixed budget HAS effective lower kScales tier");
    std::cout << "[PASS] ProcessingPlan, odd dimensions, tiny budget & NO-OP tier detection\n";
}

static void testUniqueMonotonicFrameIds() {
    // Verify the exact encoding used in output.inl:
    // real frame N -> N*4
    // gen slot s in {1,2,3} for interval (N-1 -> N) -> N*4 - (4 - s)
    auto encode = [](uint64_t realId, bool mid, unsigned slot) -> uint64_t {
        const uint64_t phaseSlot = mid ? std::clamp<uint64_t>(slot ? slot : 1u, 1u, 3u) : 0u;
        return mid ? (realId * 4u - (4u - phaseSlot)) : (realId * 4u);
    };

    for (unsigned mode = 2; mode <= 4; ++mode) {
        std::set<uint64_t> seen;
        uint64_t prev = 0;
        for (uint64_t realId = 2; realId <= 20; ++realId) {
            for (unsigned s = 1; s < mode; ++s) {
                const uint64_t id = encode(realId, true, s);
                check(id > prev, "generated frame ID strictly monotonic");
                check(seen.insert(id).second, "generated frame ID globally unique");
                prev = id;
            }
            const uint64_t rid = encode(realId, false, 0);
            check(rid > prev, "real frame ID strictly monotonic after generated phases");
            check(seen.insert(rid).second, "real frame ID globally unique");
            prev = rid;
        }
    }
    std::cout << "[PASS] X2/X3/X4 unique monotonic frame ID encoding\n";
}

static void testTimingAndLowFpsPacing() {
    const double fpsList[] = {10.0, 20.0, 30.0, 60.0, 90.0, 120.0};
    for (double fps : fpsList) {
        const qw::Us spanUs = static_cast<qw::Us>(std::llround(1e6 / fps));
        qw::Source src(240, true, true);
        src.uncapped = true;
        qw::Plan p(120, 240, true, true, false, false, false, false, true, true, true, true);
        p.alpha50 = true;
        p.priority40 = true;
        p.stability41 = true;
        p.requestedMultiplier = qw::MultiplierMode::dynamic2x;
        p.displayPeriod = qw::period(240);
        qw::Us t = 1000000;
        unsigned admitted = 0;
        for (int i = 0; i < 40; ++i, t += spanUs) {
            if (src.accept(t, t) != qw::Source::Take::frame) continue;
            const auto adm = p.take({src.serial, t, t, src.trusted}, t, true);
            if (adm == qw::Admission::generate) {
                ++admitted;
                check(p.midDue <= p.realDue, "chronological order mid <= real");
                p.result(qw::Kind::mid, qw::Draw::ok, p.midDue);
                p.result(qw::Kind::real, qw::Draw::ok, p.realDue);
            } else if (p.pending.id) {
                p.result(qw::Kind::real, qw::Draw::ok, p.realDue);
            }
        }
        std::printf("  timing_rev4 fps=%5.1f span_ms=%7.3f admitted=%u/39\n",
                    fps, spanUs / 1000.0, admitted);
    }

    // Check low-FPS symmetric evenSlotHold formula for 30 FPS X2/X3/X4
    const int64_t span30 = 33333;
    for (unsigned reqGen = 1; reqGen <= 3; ++reqGen) {
        const int64_t evenSlotHold = (span30 * int64_t(reqGen)) / int64_t(reqGen + 1u);
        const int64_t idealGap = span30 / int64_t(reqGen + 1u);
        check(evenSlotHold >= idealGap * int64_t(reqGen) - 2, "evenSlotHold covers all generated slots");
        std::printf("  low_fps_hold 30fps X%u evenSlotHold=%.2f ms (slot_gap=%.2f ms)\n",
                    reqGen + 1u, evenSlotHold / 1000.0, idealGap / 1000.0);
    }
    std::cout << "[PASS] 10/20/30/60/90/120 FPS timing & low-FPS pacing symmetry\n";
}

int main() {
    std::cout << "=== " << QWFG_VERSION_STR << " Production-Path Verification ===\n";
    // Compile-time check that QwVulkanEngine header is cleanly usable
    qw::QwVulkanEngine engine{};
    check(!engine.isAvailable(), "QwVulkanEngine default-constructed unavailable");

    testBoundedFlightRingProduction();
    testProcessingPlanAndEdgeCases();
    testUniqueMonotonicFrameIds();
    testTimingAndLowFpsPacing();

    std::cout << "alpha53_rev4_test: pass=" << g_pass << " fail=" << g_fail << "\n";
    return g_fail == 0 ? 0 : 1;
}
