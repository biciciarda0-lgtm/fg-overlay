// SPDX-License-Identifier: MIT
#include "adaptive_timing.h"
#include "capture29.h"
#include "dynamic_budget.h"
#include "gpu_scheduling.h"
#include "gpu_sync.h"
#include "pacing.h"
#include "presentation_scheduler.h"
#include "sync_engine.h"
#include <cassert>
#include <cmath>
#include <iostream>
#include <memory>
#include <vector>

using namespace qw;

namespace {

void check(bool cond, const char* msg) {
    if (!cond) {
        std::cerr << "FAIL: " << msg << "\n";
        std::exit(1);
    }
}

void testGpuSchedulingPriorityRev2() {
    GpuPriorityController ctrl;
    ctrl.recordOriginal(0);

    // Safe default is normal.
    auto [chg0, tgt0] = ctrl.evaluate(100000, true, 0.3, 10.0, 0.9, true);
    check(!chg0 && tgt0 == 0 && ctrl.appliedState == GpuPriorityState::normal &&
          ctrl.appliedDxgiPriority == 0,
          "Default normal mode must not change priority");

    // Unsupported Realtime request: must reject, report unsupported, and fall back to normal.
    const bool rtOk = ctrl.configure(GpuPriorityMode::adaptiveHigh, true);
    check(!rtOk && !ctrl.supported && ctrl.requestedMode == GpuPriorityMode::normal &&
          ctrl.stateFromPriority(0) == GpuPriorityState::unsupported,
          "Realtime request must be rejected as unsupported and fall back to normal");

    // Adaptive elevation under valid queue-dominated timing.
    check(ctrl.configure(GpuPriorityMode::adaptiveHigh, false), "Adaptive high configure");
    for (int i = 0; i < 3; ++i) {
        ctrl.applyIfNeeded(1000000 + i * 20000, true, 0.327, 5.642, 0.75, true,
                           [&](int) { return true; });
    }
    check(ctrl.appliedState == GpuPriorityState::elevated &&
          ctrl.appliedDxgiPriority == GpuPriorityController::kElevatedDxgiPriority &&
          ctrl.requestedDxgiPriority == GpuPriorityController::kElevatedDxgiPriority,
          "Adaptive priority should elevate under valid queue-dominated pressure");

    // Anti-starvation cap: continuous elevation past kMaxContinuousElevationUs forces demotion.
    const int64_t starvAt = ctrl.elevatedSinceUs + GpuPriorityController::kMaxContinuousElevationUs + 1000;
    ctrl.applyIfNeeded(starvAt, true, 0.327, 5.642, 0.85, true, [&](int) { return true; });
    check(ctrl.appliedState == GpuPriorityState::normal &&
          ctrl.appliedDxgiPriority == 0 && ctrl.starvationDemotions == 1,
          "Anti-starvation cap must demote continuous elevation");

    // Failed GPU priority elevation: requested != applied, applied stays normal.
    GpuPriorityController failElev;
    failElev.recordOriginal(0);
    failElev.configure(GpuPriorityMode::high, false);
    const bool elevOk = failElev.applyIfNeeded(100000, true, 0.3, 5.0, 0.8, true,
                                               [&](int) { return false; });
    check(!elevOk &&
          failElev.requestedDxgiPriority == GpuPriorityController::kHighDxgiPriority &&
          failElev.appliedDxgiPriority == 0 &&
          failElev.appliedState == GpuPriorityState::normal &&
          failElev.failures == 1,
          "Failed elevation must preserve last confirmed applied state and record mismatch");

    // Failed GPU priority demotion: elevate first, then fail demotion -> stays elevated.
    GpuPriorityController failDemote;
    failDemote.recordOriginal(0);
    failDemote.configure(GpuPriorityMode::adaptiveHigh, false);
    for (int i = 0; i < 3; ++i) {
        failDemote.applyIfNeeded(1000000 + i * 20000, true, 0.3, 5.0, 0.8, true,
                                 [&](int) { return true; });
    }
    check(failDemote.appliedState == GpuPriorityState::elevated, "Elevated before demotion test");
    int calls = 0;
    for (int i = 0; i < 16; ++i) {
        failDemote.applyIfNeeded(2000000 + i * 20000, true, 0.3, 0.4, 0.1, true,
                                 [&](int) { ++calls; return false; });
    }
    check(calls >= 1 &&
          failDemote.requestedDxgiPriority == 0 &&
          failDemote.appliedDxgiPriority == GpuPriorityController::kElevatedDxgiPriority &&
          failDemote.appliedState == GpuPriorityState::elevated &&
          failDemote.failures >= 1,
          "Failed demotion must preserve confirmed elevated state");

    // Failed restoration and bounded retry (max 3 attempts).
    int restoreCalls = 0;
    const bool rstFail = failDemote.restore([&](int) { ++restoreCalls; return false; });
    check(!rstFail && restoreCalls == GpuPriorityController::kMaxRestoreRetries &&
          failDemote.restoreRetries == GpuPriorityController::kMaxRestoreRetries - 1 &&
          failDemote.restoreFailed && !failDemote.restoreSucceeded &&
          failDemote.appliedDxgiPriority == GpuPriorityController::kElevatedDxgiPriority,
          "Failed restoration must perform bounded retries and preserve applied state");

    // Successful restoration on retry #2.
    GpuPriorityController retryOk;
    retryOk.recordOriginal(1);
    retryOk.configure(GpuPriorityMode::high, false);
    retryOk.applyIfNeeded(100000, true, 0.3, 5.0, 0.8, true, [&](int) { return true; });
    int attempt = 0;
    int restoredTo = -999;
    const bool rstOk = retryOk.restore([&](int orig) {
        ++attempt;
        if (attempt < 2) return false;
        restoredTo = orig;
        return true;
    });
    check(rstOk && attempt == 2 && restoredTo == 1 &&
          retryOk.appliedState == GpuPriorityState::normal &&
          retryOk.appliedDxgiPriority == 1 && !retryOk.restoreFailed,
          "Bounded retry should succeed when second attempt succeeds");

    // Invalid/unavailable GPU timing must NEVER trigger adaptive elevation.
    GpuPriorityController noTiming;
    noTiming.recordOriginal(0);
    noTiming.configure(GpuPriorityMode::adaptiveHigh, false);
    for (int i = 0; i < 10; ++i) {
        noTiming.applyIfNeeded(1000000 + i * 20000, false, -1.0, 12.0, -1.0, false,
                               [&](int) { return true; });
    }
    check(noTiming.appliedState == GpuPriorityState::normal && noTiming.elevations == 0,
          "Adaptive GPU priority must not elevate on invalid GPU timing");
}

void testInvalidGpuTimingAndBudgetContamination() {
    // 1. Missing GPU timestamps (gpuMs = 0 or -1) must NOT classify fence wait as queue delay.
    auto missingGpu = SubmissionTiming::fromMeasured(
        100, 0.05, 0.10, 5.642, 0.0, 120, false, FenceRetirementState::waitedOk);
    check(missingGpu.submitToCompletionValid &&
          !missingGpu.gpuComputeValid && !missingGpu.queueDelayValid &&
          missingGpu.gpuComputeUs == -1 && missingGpu.queueDelayUs == -1,
          "Missing GPU timestamps must leave gpuComputeUs and queueDelayUs as -1 (unknown)");

    // 2. Non-overlapping / out-of-bounds GPU timestamp (> submitToCompletionUs + 250 us) is invalid.
    auto skewedGpu = SubmissionTiming::fromMeasured(
        100, 0.05, 0.10, 1.0, 5.0, 120, false, FenceRetirementState::waitedOk);
    check(skewedGpu.submitToCompletionValid &&
          !skewedGpu.gpuComputeValid && !skewedGpu.queueDelayValid &&
          skewedGpu.gpuComputeUs == -1 && skewedGpu.queueDelayUs == -1,
          "GPU timestamp exceeding submit-to-completion interval must be marked invalid");

    // 3. Valid GPU timestamps compute separated compute and queue delay.
    auto validGpu = SubmissionTiming::fromMeasured(
        150, 0.05, 0.10, 5.642, 0.327, 120, false, FenceRetirementState::waitedOk);
    check(validGpu.submitToCompletionValid && validGpu.gpuComputeValid && validGpu.queueDelayValid &&
          validGpu.gpuComputeUs == 327 && validGpu.queueDelayUs > 5300,
          "Valid timestamps separate GPU compute from queue delay");

    // 4. Invalid samples entering DynamicGpuBudget must not contaminate rolling estimates.
    DynamicGpuBudget b;
    int64_t t = 1000000;
    for (int i = 0; i < 6; ++i) {
        t += 13500;
        b.observeJob(327, 800, 1500, 8000, t, true, false, true);
    }
    const int64_t baselineGpu = b.computeCost.robustEstimate(t);
    const int64_t baselineQueue = b.queueResidual.robustEstimate(t);
    check(baselineGpu == 327 && baselineQueue == 800 && b.queuePressureValid,
          "Valid baseline established");

    // Feed invalid GPU timing samples (gpuTimingValid = false) and invalid request samples.
    t += 13500;
    b.observeJob(99999, 99999, 1500, 8000, t, true, false, false);
    t += 13500;
    b.observeJob(-1, -1, -50, 8000, t, true, false, false);
    check(b.invalidTimingSamples == 1 && b.invalidRequestSamples == 1 &&
          b.computeCost.robustEstimate(t) == baselineGpu &&
          b.queueResidual.robustEstimate(t) == baselineQueue,
          "Invalid timing/request samples must not contaminate rolling GPU/queue estimates");

    // When no valid GPU timing has ever been seen, queuePressure stays unknown (-1.0)
    // while real-frame budget protection still operates via host request cost.
    DynamicGpuBudget noGpuB;
    int64_t t2 = 1000000;
    for (int i = 0; i < 4; ++i) {
        t2 += 13500;
        noGpuB.observeJob(-1, -1, 10000, 8000, t2, false, false, false);
    }
    check(!noGpuB.queuePressureValid && noGpuB.queuePressure < 0.0 &&
          noGpuB.state == BudgetState::overloadHold,
          "Dynamic budget must protect real frames via host cost even when GPU timestamps are unavailable");
}

void testBoundedGpuSyncAndQuarantine() {
    BoundedFlightRing<2> ring;
    unsigned s0 = 99, s1 = 99, s2 = 99;
    check(ring.tryAcquire(10, 1, 1000, s0) && s0 == 0, "Acquire slot 0");
    check(ring.tryAcquire(11, 1, 2000, s1) && s1 == 1, "Acquire slot 1");
    check(!ring.tryAcquire(12, 1, 3000, s2) && ring.reuseBlockedCount == 1,
          "Bounded ring must block premature reuse when full");

    // Wrong epoch or frameId must not retire.
    check(!ring.retire(s0, 10, 999, FenceRetirementState::waitedOk), "Epoch mismatch must not retire");
    check(ring.retire(s0, 10, 1, FenceRetirementState::waitedOk), "Valid retirement succeeds");
    check(ring.tryAcquire(12, 1, 4000, s2) && s2 == 0, "Retired slot can be reused");

    // Timeout quarantines without freeing resource ownership.
    check(!ring.retire(s1, 11, 1, FenceRetirementState::timedOut), "Timeout returns false");
    check(ring.quarantined && ring.slots[s1].resourceOwnedByGpu, "Timeout must quarantine resource");
    check(!ring.tryAcquire(13, 1, 5000, s0), "Quarantined ring must refuse new work");

    // Device lost releases GPU ownership of that slot cleanly.
    BoundedFlightRing<1> lostRing;
    unsigned ls = 99;
    check(lostRing.tryAcquire(20, 1, 1000, ls) && lostRing.slots[ls].resourceOwnedByGpu, "Acquire before device loss");
    check(!lostRing.retire(ls, 20, 1, FenceRetirementState::deviceLost), "Device lost returns false");
    check(!lostRing.slots[ls].resourceOwnedByGpu && lostRing.inFlight == 0,
          "Device lost guarantees no further GPU execution");
}

void testAdaptiveTimingRatesVariableAndStalls() {
    const unsigned rates[] = {30, 45, 60, 72, 85, 90, 120, 144};
    const int64_t display144 = period(144); // 6944 us

    for (unsigned fps : rates) {
        CadencePll pll;
        const int64_t dt = period(fps);
        int64_t t = 1000000;
        for (int i = 1; i <= 20; ++i) {
            pll.observe(t, static_cast<uint64_t>(i), true);
            t += dt;
        }
        check(pll.locked, "PLL should lock on steady cadence");
        check(std::abs(pll.periodUs - dt) <= 200, "PLL period accuracy");
        const unsigned targetGen = pll.targetGeneratedCount(display144, 3);
        if (fps >= 144) check(targetGen == 0, "144 FPS @ 144 Hz targets 0 generated");
        else if (fps == 30) check(targetGen >= 3, "30 FPS @ 144 Hz has capacity for 3 generated");
        else if (fps == 45) check(targetGen >= 2, "45 FPS @ 144 Hz has capacity for >=2 generated");
        else if (fps <= 72) check(targetGen >= 1, "<=72 FPS @ 144 Hz has capacity for >=1 generated");
    }

    // Variable source cadence between 60 and 100 FPS.
    CadencePll varPll;
    int64_t vt = 1000000;
    uint64_t vid = 1;
    const unsigned varRates[] = {60, 75, 90, 100, 80, 65};
    for (unsigned fps : varRates) {
        const int64_t dt = period(fps);
        for (int k = 0; k < 12; ++k) {
            varPll.observe(vt, vid++, true);
            vt += dt;
        }
        check(varPll.locked && std::abs(varPll.periodUs - dt) <= 1200,
              "PLL must track variable source cadence between 60 and 100 FPS");
    }

    // GPU/source stalls of 5, 20, 60, and 100 ms.
    const int64_t stallDurationsUs[] = {5000, 20000, 60000, 100000};
    for (int64_t stallUs : stallDurationsUs) {
        DynamicGpuBudget b;
        int64_t t = 1000000;
        for (int i = 0; i < 6; ++i) {
            t += 13500;
            b.observeJob(350, 700, 1400, 8000, t, true, false, true);
        }
        t += stallUs + 1000;
        b.observeJob(350, stallUs, stallUs + 400, 8000, t, stallUs < 8000, false, true);
        unsigned maxGen = 0;
        if (stallUs >= 8000) {
            check(b.isolatedSpikesIgnored == 1 && b.state != BudgetState::overloadHold,
                  "Isolated 20/60/100 ms stall must not permanently suppress generation");
        }
        check(b.allowsGeneration(t + 13500, 6000, maxGen) && maxGen >= 1,
              "Generation remains available after isolated stall");

        if (stallUs >= 50000) {
            CadencePll sp;
            int64_t st = 1000000;
            for (int i = 1; i <= 8; ++i) { sp.observe(st, static_cast<uint64_t>(i), true); st += period(60); }
            st += stallUs;
            check(!sp.observe(st, 9, true) && !sp.locked && sp.stallCount >= 1,
                  "Stall >= 50 ms must drop PLL lock");
            for (int i = 10; i <= 14; ++i) { st += period(60); sp.observe(st, static_cast<uint64_t>(i), true); }
            check(sp.locked, "PLL must recover lock after 60/100 ms stall");
        }
    }
}

void testSustainedCaptureOverloadAndBoundedBacklog() {
    // Verify CaptureBuffer stays strictly bounded and coalesces stale frames under overload.
    struct Dummy { int id; };
    CaptureBuffer<Dummy> buf(true);
    for (int i = 1; i <= 20; ++i) {
        buf.push(std::make_shared<Dummy>(Dummy{i}), 1000000 + i * 1000);
    }
    check(buf.count <= buf.capacity, "CaptureBuffer must remain bounded");
    const int64_t lateNow = 1050000;
    check(buf.behind(lateNow, period(72)), "Stale queued capture detected for coalescing");
}

void testPresentationSchedulerAndDeadlineProtection() {
    IntervalSchedule sched;
    const int64_t now = 1000000;
    const int64_t lastReal = 990000;
    const int64_t realTarget = 1023333; // ~30 FPS interval (33.3 ms)
    const int64_t realExpiry = 1050000;
    const int64_t minGap = 3472;        // 144 Hz half period
    const int64_t drawCost = 500;

    // 4x scheduling foundation: 3 generated frames (phases 0.25, 0.5, 0.75).
    sched.build(1, 2, now, lastReal, realTarget, realExpiry, minGap, drawCost, 3);
    check(sched.count == 3, "4x schedule builds 3 generated slots");
    check(std::abs(sched.slots[0].phase - 0.25f) < 0.01f &&
          std::abs(sched.slots[1].phase - 0.50f) < 0.01f &&
          std::abs(sched.slots[2].phase - 0.75f) < 0.01f,
          "Uniform 4x phases are 0.25, 0.5, 0.75");
    check(sched.slots[0].safeDeadlineUs > sched.slots[0].idealTimeUs,
          "Ideal time separated from safe deadline");

    // Arbitrary phases (e.g. 2 slots at 0.20, 0.65).
    const float custom[2] = {0.20f, 0.65f};
    sched.build(1, 2, now, lastReal, realTarget, realExpiry, minGap, drawCost, 2, custom);
    check(sched.count == 2 && std::abs(sched.slots[0].phase - 0.20f) < 0.01f &&
          std::abs(sched.slots[1].phase - 0.65f) < 0.01f,
          "Arbitrary interpolation phases supported");

    // Late generated frame allowed ONLY when no real is waiting and before safeDeadlineUs.
    const int64_t lateTime = sched.slots[0].idealTimeUs + 1200;
    check(lateTime < sched.slots[0].safeDeadlineUs, "Late time within safe deadline");
    check(!sched.canPresentCurrent(lateTime, true, true, drawCost, minGap),
          "Must NOT present late generated frame when real capture is waiting");
    check(sched.canPresentCurrent(lateTime, true, false, drawCost, minGap) &&
          sched.slots[0].lateAllowed && sched.lateAllowedPresentCount == 1,
          "Late generated frame allowed when safe and no real waiting");

    // Past safeDeadlineUs must be blocked even if no real is waiting.
    check(!sched.canPresentCurrent(sched.slots[0].safeDeadlineUs + 1, true, false, drawCost, minGap),
          "Generated frame past safeDeadlineUs must be blocked to protect next real frame");

    // Real frame preemption always wins.
    check(sched.preemptForReal() && !sched.hasActiveSlot(), "Real priority preempts generated slots");
}

void testAlpha50EndToEndUncapped74Fps() {
    Plan p(72, 144, true, true, false, false, false, false, false, false, true, true);
    p.priority40 = true;
    p.stability41 = true;
    p.alpha50 = true;
    p.maxGeneratedPerInterval = 1;
    SyncEngine sync;

    int64_t t = 1000000;
    const int64_t span = 13495; // ~74.1 FPS
    uint64_t id = 1;
    Id epoch = 1;

    for (int i = 0; i < 120; ++i) {
        const bool isSpike = (i == 40);
        const int64_t fenceUs = isSpike ? 60489 : 5642;
        const int64_t gpuUs = 327;
        const int64_t reqUs = fenceUs + 400;

        Frame f{id++, t, t + 200, true, {}, id};
        auto admit = sync.admit(p, f, t + 200, epoch, true, false, true, 0, 0);
        if (admit.decision == Admission::generate) {
            const int64_t finishAt = t + 200 + reqUs;
            const int64_t budgetUs = p.cutoff - (t + 200);
            const bool timely = finishAt < p.cutoff;
            if (timely) {
                p.sample(reqUs, finishAt, budgetUs, true, finishAt, false,
                         RequestCost::split(reqUs, 100, fenceUs, gpuUs));
                auto ev = sync.evaluate(p, finishAt, epoch, false, f.id, 0, epoch, false, 0, 0);
                if (ev.action == Kind::mid) {
                    sync.recordDraw(p, Kind::mid, Draw::ok, finishAt, finishAt + 400);
                }
            } else {
                sync.evaluate(p, p.cutoff, epoch, false, 0, 0, epoch, true, f.id, epoch);
                p.sample(reqUs, finishAt, budgetUs, false, finishAt, false,
                         RequestCost::split(reqUs, 100, fenceUs, gpuUs));
            }
        }
        const int64_t realAt = std::max(t + 200, p.realDue);
        auto evReal = sync.evaluate(p, realAt, epoch, false, 0, 0, epoch, false, 0, 0);
        check(evReal.action == Kind::real, "Real frame must present without expiring");
        sync.recordDraw(p, Kind::real, Draw::ok, realAt, realAt + 400);
        t += span;
    }

    check(sync.counters.presentReal == 120, "All 120 real frames presented");
    check(sync.counters.expiredReal == 0, "Zero expired real frames");
    check(sync.counters.presentMid >= 80, "Healthy generated presentation after isolated spike");
    check(sync.counters.repeatedFrames == 0, "Repeated frames not counted as generated");
}

void testFocusChangeAndShutdownDuringActiveGpuRequest() {
    Plan p(72, 144, true, true, false, false, false, false, false, false, true, true);
    p.priority40 = true;
    p.stability41 = true;
    p.alpha50 = true;
    SyncEngine sync;
    BoundedFlightRing<1> ring;
    GpuPriorityController prio;
    prio.recordOriginal(0);
    prio.configure(GpuPriorityMode::high, false);
    prio.applyIfNeeded(1000000, true, 0.3, 5.0, 0.8, true, [&](int) { return true; });
    check(prio.appliedState == GpuPriorityState::high, "Elevated before shutdown/focus test");

    Id epoch = 1;
    int64_t t = 1000000;
    Frame f1{1, t, t + 100, true, {}, 1};
    sync.admit(p, f1, t + 100, epoch, true, false, true, 0, 0);
    sync.recordDraw(p, Kind::real, Draw::ok, t + 100, t + 500);

    t += period(60);
    Frame f2{2, t, t + 100, true, {}, 2};
    auto ad = sync.admit(p, f2, t + 100, epoch, true, false, true, 0, 0);
    check(ad.decision == Admission::generate && p.mid && p.schedule50.hasActiveSlot(),
          "Active mid before focus change");

    // Focus change: epoch increments, SyncEngine::onFocusReset, Plan::reset, priority restored.
    sync.onFocusReset();
    ++epoch;
    p.reset();
    int restored = -999;
    check(prio.restore([&](int orig) { restored = orig; return true; }) && restored == 0 &&
          prio.appliedState == GpuPriorityState::normal,
          "Focus loss must restore GPU priority");
    check(sync.counters.dropFocus == 1 && !p.mid && !p.schedule50.hasActiveSlot(),
          "Focus reset clears active mid and increments dropFocus");

    // Stale completion from old epoch (epoch - 1) must be rejected.
    auto evStale = sync.evaluate(p, t + 2000, epoch, false, f2.id, 0, epoch - 1, false, 0, 0);
    check(evStale.cancelWorker && sync.counters.dropLateGpu >= 1,
          "Cross-epoch GPU result must be rejected");

    // Re-seed after focus reset, then admit an active GPU interpolation request.
    Frame f3{3, t + period(60), t + period(60) + 100, true, {}, 3};
    auto ad3 = sync.admit(p, f3, f3.source + 100, epoch, true, false, true, 0, 0);
    check(ad3.decision == Admission::seed, "Re-seed frame 3 after focus reset");
    sync.recordDraw(p, Kind::real, Draw::ok, f3.source + 100, f3.source + 500);

    Frame f4{4, t + 2 * period(60), t + 2 * period(60) + 100, true, {}, 4};
    auto ad4 = sync.admit(p, f4, f4.source + 100, epoch, true, false, true, 0, 0);
    check(ad4.decision == Admission::generate, "Admit frame 4 for interpolation");
    unsigned slot = 99;
    check(ring.tryAcquire(f4.id, epoch, f4.source + 150, slot) && ring.inFlight == 1,
          "GPU request in flight");

    // Elevate again and trigger shutdown while GPU request is still in flight.
    prio.applyIfNeeded(f4.source + 200, true, 0.3, 5.0, 0.8, true, [&](int) { return true; });
    p.stop();
    sync.onStop(true);
    check(p.stopped && p.acceptsCapture() && sync.counters.dropStop == 1,
          "Shutdown stops plan cleanly during active GPU request");
    check(!ring.canAcquire(), "In-flight GPU slot cannot be reused before fence retirement");
    check(ring.retire(slot, f4.id, epoch, FenceRetirementState::waitedOk) && ring.inFlight == 0,
          "Active GPU request drains and retires cleanly on shutdown");
    check(prio.restore([&](int orig) { restored = orig; return true; }) && restored == 0 &&
          prio.appliedState == GpuPriorityState::normal,
          "Shutdown restores GPU priority cleanly");
}

} // namespace

int main() {
    testGpuSchedulingPriorityRev2();
    testInvalidGpuTimingAndBudgetContamination();
    testBoundedGpuSyncAndQuarantine();
    testAdaptiveTimingRatesVariableAndStalls();
    testSustainedCaptureOverloadAndBoundedBacklog();
    testPresentationSchedulerAndDeadlineProtection();
    testAlpha50EndToEndUncapped74Fps();
    testFocusChangeAndShutdownDuringActiveGpuRequest();
    std::cout << "alpha50_package_a_test: Rev 2 all 8 deterministic test suites passed\n";
    return 0;
}
