#include "stable_profile.h"
// SPDX-License-Identifier: MIT
// Deterministic production-code tests for QW Sync Engine (Alpha 4.0 Package C).
#include "sync_engine.h"
#include "capture29.h"
#include "completion_slot.h"
#include "real_audit.h"
#include <iostream>
#include <latch>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace qw;
#define CHECK(x) do{if(!(x))throw std::runtime_error(std::to_string(__LINE__)+" " #x);}while(0)

namespace {
constexpr Us t0 = 1000000;
constexpr unsigned displayHz = 144;

Plan make40Plan(bool x2 = true, unsigned cap = 0) {
    const unsigned effectiveCap = cap ? cap : autoCap(displayHz);
    Plan p(effectiveCap, displayHz, x2, true, false, false, false, false, true, true, true, true);
    p.paced31 = true;
    p.priority40 = true;
    return p;
}

void runRateScenario(unsigned fps, bool variable68to90, bool uncappedDiag, unsigned explicitCap = 0) {
    const unsigned effectiveCap = explicitCap ? explicitCap : autoCap(displayHz);
    Source src(effectiveCap, true, true);
    src.paced31 = true;
    src.uncapped = uncappedDiag;
    if (!uncappedDiag && !explicitCap) {
        src.capInterval = period(displayHz);
    }
    Plan plan = make40Plan(!uncappedDiag, explicitCap);
    SyncEngine sync;
    RealAudit audit(true);

    Us now = t0;
    Us stamp = t0;
    Us workerEnd = 0;
    Us workerCost = 0;
    Us workerBudget = 0;
    Id workerId = 0;
    Id workerEpoch = 1;
    Id readyId = 0;
    Id resultEpoch = 0;
    Publication pub;
    constexpr Id epoch = 1;

    unsigned accepted = 0;
    for (unsigned i = 0; i < 240; ++i) {
        const unsigned curFps = variable68to90 ? (68 + (i * 7) % 23) : fps;
        if (i > 0) stamp += period(curFps);

        const Us arrival = stamp;
        const Id rawId = audit.begin(stamp, arrival);
        auto take = src.accept(stamp, arrival);
        if (take != Source::Take::frame) {
            audit.finish(rawId, take == Source::Take::limited ? Outcome::limited : Outcome::invalid, arrival);
            continue;
        }
        ++accepted;
        now = std::max(now, arrival);

        if (workerEnd && workerEnd <= now) {
            const bool timely = workerEnd < plan.cutoff;
            const bool pubOk = pub.finish(workerId, timely);
            if (pubOk && timely) { readyId = workerId; resultEpoch = workerEpoch; }
            plan.sample(workerCost, now, workerBudget, pubOk && timely, workerEnd, false,
                        RequestCost::split(workerCost, 100, workerCost - 200, 400));
            workerEnd = 0;
            workerId = 0;
        }

        const bool workerFree = (workerEnd == 0);
        auto ad = sync.admit(plan, {src.serial, stamp, arrival, src.trusted}, now, epoch,
                             workerFree, false, true, workerId, workerEpoch);
        CHECK(ad.decision != Admission::stale);
        CHECK(ad.snapshot.realDue == plan.realDue);
        CHECK(ad.snapshot.cutoff == plan.cutoff);

        if (ad.decision == Admission::generate) {
            workerId = plan.pending.id;
            workerEpoch = epoch;
            workerCost = 2100 + (i % 5) * 150;
            workerBudget = plan.cutoff - now;
            workerEnd = now + workerCost;
            pub.arm(workerId);
            readyId = 0;
            resultEpoch = 0;
        }

        // Advance to mid if scheduled and ready before cutoff
        if (plan.mid) {
            if (workerEnd && workerEnd < plan.cutoff) {
                const Us checkAt = std::max({now, workerEnd, plan.midDue});
                if (checkAt < plan.cutoff) {
                    now = checkAt;
                    if (workerEnd <= now) {
                        CHECK(pub.finish(workerId, true));
                        readyId = workerId;
                        resultEpoch = workerEpoch;
                        plan.sample(workerCost, now, workerBudget, true, workerEnd, false,
                                    RequestCost::split(workerCost, 100, workerCost - 200, 400));
                        workerEnd = 0;
                        workerId = 0;
                    }
                    auto evMid = sync.evaluate(plan, now, epoch, false, readyId, 0, resultEpoch,
                                               workerEnd != 0, workerId, workerEpoch);
                    if (evMid.action == Kind::mid) {
                        CHECK(now < plan.cutoff && now < plan.realDue);
                        sync.recordDraw(plan, Kind::mid, Draw::ok, now, now + 300);
                        now += 300;
                        readyId = 0;
                        resultEpoch = 0;
                    }
                }
            }
        }

        now = std::max(now, plan.realDue);
        auto evReal = sync.evaluate(plan, now, epoch, false, readyId, 0, resultEpoch,
                                    workerEnd != 0, workerId, workerEpoch);
        if (evReal.cancelWorker) {
            pub.cancel();
            readyId = 0;
            resultEpoch = 0;
        }
        CHECK(evReal.action == Kind::real);
        sync.recordDraw(plan, Kind::real, Draw::ok, now, now + 300);
        now += 300;
        audit.finish(rawId, Outcome::shown, now, src.serial);
    }

    CHECK(sync.counters.presentReal == accepted);
    CHECK(sync.counters.expiredReal == 0);
    if (uncappedDiag) {
        CHECK(sync.counters.presentMid == 0 && sync.counters.admitGenerate == 0);
        if (variable68to90) CHECK(accepted == 240);
    } else if (!variable68to90 && !explicitCap && fps >= displayHz) {
        if (fps == displayHz) {
            CHECK(accepted == 240);
            CHECK(sync.counters.presentMid == 0);
        } else {
            CHECK(accepted <= 150);
            CHECK(sync.counters.presentMid <= 25);
        }
    } else if (!variable68to90 && !explicitCap && fps > autoCap(displayHz)) {
        CHECK(accepted == 240);
        if (fps == 80) CHECK(sync.counters.presentMid >= 180 && sync.counters.presentMid <= 195);
        else if (fps == 90) CHECK(sync.counters.presentMid >= 135 && sync.counters.presentMid <= 148);
        else if (fps == 120) CHECK(sync.counters.presentMid >= 40 && sync.counters.presentMid <= 52);
        else CHECK(sync.counters.presentMid > 0);
    } else {
        if (variable68to90) {
            CHECK(accepted == 240);
            CHECK(sync.counters.presentMid >= 100);
        }
        if (explicitCap && fps > explicitCap) CHECK(accepted <= 125);
        CHECK(sync.counters.presentMid > 0);
    }

    std::ostringstream oss;
    audit.write(oss, t0);
    CHECK(oss.str().find("reconciled=1") != std::string::npos);
}

void testEarlyAndLateGpuResults() {
    Plan plan = make40Plan();
    SyncEngine sync;
    Publication pub;
    constexpr Id epoch = 1;

    CHECK(sync.admit(plan, {1, t0, t0}, t0, epoch, true, false).decision == Admission::seed);
    CHECK(sync.evaluate(plan, t0, epoch, false, 0, 0, 0, false, 0, 0).action == Kind::real);
    const Us t2 = t0 + period(72);
    // Slightly late previous real pushes midDue after t2 + minMidGap - 1000
    sync.recordDraw(plan, Kind::real, Draw::ok, t2 - 1300, t2 - 1000);

    // 1. Early GPU result: ready before midDue -> waits until midDue, then presents mid before cutoff.
    auto ad2 = sync.admit(plan, {2, t2, t2}, t2, epoch, true, false);
    CHECK(ad2.decision == Admission::generate);
    pub.arm(2);
    const Us earlyReady = t2 + 800;
    CHECK(earlyReady < plan.midDue);
    CHECK(pub.finish(2, true));

    auto evWait = sync.evaluate(plan, earlyReady, epoch, false, pub.ready, pub.rejected, epoch, false, 0, 0);
    CHECK(evWait.snapshot.slot == SlotState::ready);
    CHECK(evWait.action == Kind::wait);

    auto evMid = sync.evaluate(plan, plan.midDue, epoch, false, pub.ready, pub.rejected, epoch, false, 0, 0);
    CHECK(evMid.action == Kind::mid);
    sync.recordDraw(plan, Kind::mid, Draw::ok, plan.midDue, plan.midDue + 300);

    auto evReal2 = sync.evaluate(plan, plan.realDue, epoch, false, 0, 0, 0, false, 0, 0);
    CHECK(evReal2.action == Kind::real);
    sync.recordDraw(plan, Kind::real, Draw::ok, plan.realDue, plan.realDue + 300);

    // 2. Late GPU result arriving at/after cutoff: must be dropped, must NOT carry over to next frame.
    const Us t3 = t2 + period(72);
    auto ad3 = sync.admit(plan, {3, t3, t3}, t3, epoch, true, false);
    CHECK(ad3.decision == Admission::generate);
    pub.arm(3);
    CHECK(pub.finish(3, true));
    auto evLateCutoff = sync.evaluate(plan, plan.cutoff, epoch, false, pub.ready, 0, epoch, false, 0, 0);
    CHECK(evLateCutoff.action == Kind::real || evLateCutoff.action == Kind::wait);
    CHECK(evLateCutoff.cancelWorker);
    CHECK(!plan.mid);
    CHECK(sync.counters.dropLateGpu == 1);
    pub.cancel();

    const Us real3At = std::max(plan.cutoff, plan.realDue);
    auto evReal3 = sync.evaluate(plan, real3At, epoch, false, 0, 0, 0, false, 0, 0);
    CHECK(evReal3.action == Kind::real);
    sync.recordDraw(plan, Kind::real, Draw::ok, real3At, real3At + 300);

    // 3. Stale GPU result from frame 3 carried into frame 4: rejected by SyncEngine!
    const Us t4 = t3 + period(72);
    auto ad4 = sync.admit(plan, {4, t4, t4}, t4, epoch, true, false);
    CHECK(ad4.decision == Admission::generate);
    auto evStaleCarry = sync.evaluate(plan, plan.midDue, epoch, false, /*readyId=*/3, 0, epoch, false, 0, 0);
    CHECK(evStaleCarry.cancelWorker);
    CHECK(evStaleCarry.action == Kind::wait);
    CHECK(sync.counters.dropLateGpu == 2);

    // Also verify wrong epoch is rejected
    auto evWrongEpoch = sync.evaluate(plan, plan.midDue, epoch, false, /*readyId=*/4, 0, epoch + 1, false, 0, 0);
    CHECK(evWrongEpoch.cancelWorker);
    CHECK(evWrongEpoch.action == Kind::wait);
    CHECK(sync.counters.dropLateGpu == 3);
}

void testBusySlotAndGpuLatencies(Us gpuLatencyUs) {
    Plan plan = make40Plan();
    SyncEngine sync;
    Publication pub;
    constexpr Id epoch = 1;
    const Us step = period(72);

    CHECK(sync.admit(plan, {1, t0, t0}, t0, epoch, true, false).decision == Admission::seed);
    CHECK(sync.evaluate(plan, t0, epoch, false, 0, 0, 0, false, 0, 0).action == Kind::real);
    sync.recordDraw(plan, Kind::real, Draw::ok, t0, t0 + 300);

    // Frame 2 starts a slow GPU job (18 ms or 35 ms)
    const Us t2 = t0 + step;
    auto ad2 = sync.admit(plan, {2, t2, t2}, t2, epoch, true, false);
    CHECK(ad2.decision == Admission::generate);
    pub.arm(2);
    const Us jobDone = t2 + gpuLatencyUs;

    // At cutoff, job is still running -> cancel publication, present real 2 on time!
    auto evCut = sync.evaluate(plan, plan.cutoff, epoch, false, 0, 0, 0, true, 2, epoch);
    CHECK(evCut.cancelWorker);
    CHECK(sync.counters.dropCutoff >= 1);
    pub.cancel();
    const Us real2At = std::max(plan.cutoff, plan.realDue);
    CHECK(real2At < t2 + 10000);
    CHECK(sync.evaluate(plan, real2At, epoch, false, 0, 0, 0, true, 2, epoch).action == Kind::real);
    sync.recordDraw(plan, Kind::real, Draw::ok, real2At, real2At + 300);

    // Subsequent frames while GPU job is still draining: slot is full (workerFree=false)
    Id nextId = 3;
    Us cur = t2 + step;
    unsigned busyFrames = 0;
    while (cur < jobDone) {
        auto adN = sync.admit(plan, {nextId, cur, cur}, cur, epoch, false, false, true, 2, epoch);
        CHECK(adN.decision == Admission::pressure);
        CHECK(plan.skip == Skip::worker);
        CHECK(adN.snapshot.slot == SlotState::draining);
        CHECK(sync.evaluate(plan, cur, epoch, false, 0, 0, 0, true, 2, epoch).action == Kind::real);
        sync.recordDraw(plan, Kind::real, Draw::ok, cur, cur + 300);
        ++busyFrames;
        ++nextId;
        cur += step;
    }
    CHECK(busyFrames >= 1);
    if (gpuLatencyUs == 35000) CHECK(busyFrames >= 2);

    // Now the slow GPU job finishes draining: publication was canceled so it cannot publish!
    CHECK(!pub.finish(2, true));
    CHECK(pub.ready == 0);
    plan.sample(gpuLatencyUs, jobDone, 5000, false, jobDone, false,
                RequestCost::split(gpuLatencyUs, 200, gpuLatencyUs - 400, gpuLatencyUs - 1000));

    // Next frame sees free slot, Budget29 holds/skips FG, real frame still presents cleanly
    auto adAfter = sync.admit(plan, {nextId, cur, cur}, cur, epoch, true, false, true, 0, 0);
    CHECK(adAfter.decision == Admission::budget || adAfter.decision == Admission::generate);
    CHECK(sync.evaluate(plan, cur, epoch, false, 0, 0, 0, false, 0, 0).action == Kind::real);
    sync.recordDraw(plan, Kind::real, Draw::ok, cur, cur + 300);
}

void testStallRecovery(Us stallUs) {
    Plan plan = make40Plan();
    SyncEngine sync;
    constexpr Id epoch = 1;
    const Us step = period(60);

    CHECK(sync.admit(plan, {1, t0, t0}, t0, epoch, true, false).decision == Admission::seed);
    CHECK(sync.evaluate(plan, t0, epoch, false, 0, 0, 0, false, 0, 0).action == Kind::real);
    sync.recordDraw(plan, Kind::real, Draw::ok, t0, t0 + 300);

    const Us t2 = t0 + step;
    CHECK(sync.admit(plan, {2, t2, t2}, t2, epoch, true, false).decision == Admission::generate);
    CHECK(sync.evaluate(plan, plan.midDue, epoch, false, 2, 0, epoch, false, 0, 0).action == Kind::mid);
    sync.recordDraw(plan, Kind::mid, Draw::ok, plan.midDue, plan.midDue + 300);
    CHECK(sync.evaluate(plan, plan.realDue, epoch, false, 0, 0, 0, false, 0, 0).action == Kind::real);
    sync.recordDraw(plan, Kind::real, Draw::ok, plan.realDue, plan.realDue + 300);

    // Inject stall (50 ms, 120 ms, or 200 ms)
    const Us tStall = t2 + stallUs;
    Frame stalled{3, tStall, tStall, true};
    stalled.capture.interrupted = true;
    auto adStall = sync.admit(plan, stalled, tStall, epoch, true, false);
    CHECK(adStall.decision == Admission::cadence);
    CHECK(sync.counters.stallRecoveries == 1);
    CHECK(!plan.mid && plan.realDue == tStall);
    CHECK(sync.evaluate(plan, tStall, epoch, false, 0, 0, 0, false, 0, 0).action == Kind::real);
    sync.recordDraw(plan, Kind::real, Draw::ok, tStall, tStall + 300);

    // Next healthy frame resumes FG cleanly
    const Us tNext = tStall + step;
    auto adResume = sync.admit(plan, {4, tNext, tNext}, tNext, epoch, true, false);
    CHECK(adResume.decision == Admission::generate);
    CHECK(sync.evaluate(plan, plan.midDue, epoch, false, 4, 0, epoch, false, 0, 0).action == Kind::mid);
    sync.recordDraw(plan, Kind::mid, Draw::ok, plan.midDue, plan.midDue + 300);
    CHECK(sync.evaluate(plan, plan.realDue, epoch, false, 0, 0, 0, false, 0, 0).action == Kind::real);
    sync.recordDraw(plan, Kind::real, Draw::ok, plan.realDue, plan.realDue + 300);
}

void testPreemptionFocusAndShutdown() {
    Plan plan = make40Plan();
    SyncEngine sync;
    Publication pub;
    CompletionSlot<Id> slot;
    Id epoch = 1;

    CHECK(sync.admit(plan, {1, t0, t0}, t0, epoch, true, false).decision == Admission::seed);
    CHECK(sync.evaluate(plan, t0, epoch, false, 0, 0, 0, false, 0, 0).action == Kind::real);
    sync.recordDraw(plan, Kind::real, Draw::ok, t0, t0 + 300);

    // 1. Preemption when newer capture is waiting
    const Us t2 = t0 + period(72);
    CHECK(sync.admit(plan, {2, t2, t2}, t2, epoch, true, false).decision == Admission::generate);
    pub.arm(2);
    CHECK(slot.post(Id{2}));
    auto evPreempt = sync.evaluate(plan, t2 + 1000, epoch, /*captureWaiting=*/true, 0, 0, 0, true, 2, epoch);
    CHECK(evPreempt.preempted && evPreempt.cancelWorker);
    CHECK(sync.counters.preemptCaptureWaiting == 1);
    pub.cancel();
    auto drained = slot.wait();
    CHECK(drained == 2);
    CHECK(!pub.finish(2, true));
    slot.retired();

    const Us real2At = std::max(t2 + 1000, plan.realDue);
    CHECK(sync.evaluate(plan, real2At, epoch, false, 0, 0, 0, false, 0, 0).action == Kind::real);
    sync.recordDraw(plan, Kind::real, Draw::ok, real2At, real2At + 300);

    // 2. Focus reset while mid is active
    const Us t3 = t2 + period(72);
    CHECK(sync.admit(plan, {3, t3, t3}, t3, epoch, true, false).decision == Admission::generate);
    pub.arm(3);
    sync.onFocusReset();
    pub.cancel();
    plan.reset();
    ++epoch;
    CHECK(sync.counters.dropFocus == 1);
    CHECK(sync.evaluate(plan, t3 + 5000, epoch, false, 0, 0, 0, false, 0, 0).action == Kind::wait);

    // 3. Shutdown while mid is active & GPU job is in CompletionSlot
    CHECK(sync.admit(plan, {4, t3 + 20000, t3 + 20000}, t3 + 20000, epoch, true, false).decision == Admission::seed);
    CHECK(sync.evaluate(plan, t3 + 20000, epoch, false, 0, 0, 0, false, 0, 0).action == Kind::real);
    sync.recordDraw(plan, Kind::real, Draw::ok, t3 + 20000, t3 + 20300);
    const Us t5 = t3 + 20000 + period(72);
    CHECK(sync.admit(plan, {5, t5, t5}, t5, epoch, true, false).decision == Admission::generate);
    pub.arm(5);
    CHECK(slot.post(Id{5}));
    std::latch picked(1), fence(1);
    std::thread drainer([&] {
        auto item = slot.wait();
        picked.count_down();
        fence.wait();
        CHECK(item == 5);
        CHECK(!pub.finish(5, true));
        slot.retired();
        CHECK(!slot.wait());
    });
    picked.wait();
    sync.onStop(plan.mid);
    pub.cancel();
    plan.stop();
    slot.close();
    fence.count_down();
    drainer.join();
    CHECK(sync.counters.dropStop == 1);
    CHECK(sync.evaluate(plan, t5 + 5000, epoch, false, 0, 0, 0, false, 0, 0).action == Kind::wait);
}

void testCompletedResultIdentityAndEpochGuard() {
    Plan plan = make40Plan();
    SyncEngine sync;
    constexpr Id epoch = 2;

    CHECK(sync.admit(plan, {1, t0, t0}, t0, epoch, true, false).decision == Admission::seed);
    CHECK(sync.evaluate(plan, t0, epoch, false, 0, 0, 0, false, 0, 0).action == Kind::real);
    sync.recordDraw(plan, Kind::real, Draw::ok, t0, t0 + 300);

    // Idle presenter receiving a leftover readyId must reject it
    auto evIdle = sync.evaluate(plan, t0 + 1000, epoch, false, 1, 0, epoch, false, 0, 0);
    CHECK(evIdle.cancelWorker && evIdle.dropKind == SyncDropKind::lateGpu);
    CHECK(sync.counters.dropLateGpu == 1);

    const Us t2 = t0 + period(72);
    CHECK(sync.admit(plan, {2, t2, t2}, t2, epoch, true, false).decision == Admission::generate);

    // Completed GPU result (workerBusy=false, activeId=0, activeEpoch=0) with missing resultEpoch (0) must be rejected
    auto evZeroEpoch = sync.evaluate(plan, plan.midDue, epoch, false, 2, 0, 0, false, 0, 0);
    CHECK(evZeroEpoch.cancelWorker && evZeroEpoch.dropKind == SyncDropKind::lateGpu);
    CHECK(evZeroEpoch.action == Kind::wait);
    CHECK(sync.counters.dropLateGpu == 2);

    // Completed GPU result from an older focus epoch (epoch - 1) must be rejected even if frameId matches
    auto evOldEpoch = sync.evaluate(plan, plan.midDue, epoch, false, 2, 0, epoch - 1, false, 0, 0);
    CHECK(evOldEpoch.cancelWorker && evOldEpoch.dropKind == SyncDropKind::lateGpu);
    CHECK(evOldEpoch.action == Kind::wait);
    CHECK(sync.counters.dropLateGpu == 3);

    // Stale rejection from an older epoch must not drop the active midpoint
    auto evOldReject = sync.evaluate(plan, t2 + 500, epoch, false, 0, 2, epoch - 1, false, 0, 0);
    CHECK(evOldReject.cancelWorker && plan.mid);
    CHECK(sync.counters.dropLateGpu == 4);

    // Matching frameId and preserved resultEpoch (with activeId=0, workerBusy=false) succeeds!
    auto evValid = sync.evaluate(plan, plan.midDue, epoch, false, 2, 0, epoch, false, 0, 0);
    CHECK(evValid.snapshot.slot == SlotState::ready);
    CHECK(evValid.action == Kind::mid);
    sync.recordDraw(plan, Kind::mid, Draw::ok, plan.midDue, plan.midDue + 300);
    CHECK(sync.counters.presentMid == 1);
}

void testCentralizedCoordination() {
    Plan plan = make40Plan();
    SyncEngine sync;
    constexpr Id epoch = 1;

    CHECK(sync.admit(plan, {1, t0, t0}, t0, epoch, true, false).decision == Admission::seed);
    CHECK(sync.evaluate(plan, t0, epoch, false, 0, 0, 0, false, 0, 0).action == Kind::real);
    sync.recordDraw(plan, Kind::real, Draw::ok, t0, t0 + 300);

    // 1. Missing launch credit handled centrally in SyncEngine::admit -> creditTimeout at cutoff
    const Us t2 = t0 + period(72);
    auto adNoCredit = sync.admit(plan, {2, t2, t2}, t2, epoch, true, false, /*hasLaunchCredit=*/false);
    CHECK(adNoCredit.decision == Admission::generate && adNoCredit.noLaunchCredit && plan.creditMissing);
    auto evCreditDrop = sync.evaluate(plan, plan.cutoff, epoch, false, 2, 0, epoch, false, 2, epoch);
    CHECK(evCreditDrop.cancelWorker && evCreditDrop.dropKind == SyncDropKind::creditTimeout);
    CHECK(sync.counters.dropCreditTimeout == 1);
    plan.grant();
    CHECK(sync.evaluate(plan, std::max(plan.cutoff, plan.realDue), epoch, false, 0, 0, 0, false, 0, 0).action == Kind::real);
    sync.recordDraw(plan, Kind::real, Draw::ok, plan.realDue, plan.realDue + 300);

    // 2. Early rejection classified centrally as SyncDropKind::rejected
    const Us t3 = t2 + period(72);
    CHECK(sync.admit(plan, {3, t3, t3}, t3, epoch, true, false).decision == Admission::generate);
    auto evRej = sync.evaluate(plan, t3 + 500, epoch, false, 0, 3, epoch, false, 0, 0);
    CHECK(evRej.cancelWorker && evRej.dropKind == SyncDropKind::rejected && !plan.mid);
    CHECK(sync.counters.dropRejected == 1);
    CHECK(sync.evaluate(plan, plan.realDue, epoch, false, 0, 0, 0, false, 0, 0).action == Kind::real);
    sync.recordDraw(plan, Kind::real, Draw::ok, plan.realDue, plan.realDue + 300);

    // 3. Retry limit drop handled centrally in SyncEngine::recordDraw
    {
        Plan retryPlan = make40Plan();
        SyncEngine retrySync;
        CHECK(retrySync.admit(retryPlan, {1, t0, t0}, t0, epoch, true, false).decision == Admission::seed);
        CHECK(retrySync.evaluate(retryPlan, t0, epoch, false, 0, 0, 0, false, 0, 0).action == Kind::real);
        retrySync.recordDraw(retryPlan, Kind::real, Draw::ok, t0, t0 + 300);

        const Us t4 = t0 + period(72);
        CHECK(retrySync.admit(retryPlan, {2, t4, t4}, t4, epoch, true, false).decision == Admission::generate);
        CHECK(retrySync.evaluate(retryPlan, retryPlan.midDue, epoch, false, 2, 0, epoch, false, 0, 0).action == Kind::mid);
        auto dr1 = retrySync.recordDraw(retryPlan, Kind::mid, Draw::drawing, retryPlan.midDue, retryPlan.midDue + 50);
        CHECK(!dr1.retryLimitDrop && retryPlan.mid);
        auto dr2 = retrySync.recordDraw(retryPlan, Kind::mid, Draw::drawing, retryPlan.retry, retryPlan.retry + 50);
        CHECK(dr2.retryLimitDrop && !retryPlan.mid && retrySync.counters.dropRetryLimit == 1);
    }
}
}

void testFractionalBudgetBounds() {
    FractionalBudget fb;
    const Us disp = period(144);
    // At display rate, credit resets and never grants midpoints
    CHECK(!fb.eligible(disp, disp));
    CHECK(fb.creditUs == 0);
    // At 120 FPS (8333 us), 1 in 5 pairs is eligible
    unsigned hits120 = 0;
    for (int i = 0; i < 100; ++i) {
        if (fb.eligible(period(120), disp)) {
            ++hits120;
            fb.consume(disp);
        }
        CHECK(fb.creditUs < disp);
    }
    CHECK(hits120 == 20);
    // Credit remains strictly bounded (< 2*displayPeriod) even if not consumed
    for (int i = 0; i < 10; ++i) {
        CHECK(fb.eligible(period(30), disp));
        CHECK(fb.creditUs <= 2 * disp - 1);
    }
}

void testStability41() {
    // Quantized WGC: 6.944 ms then 13.888 ms then 13.888 ms.
    // Preserve fractional opportunity through a single short interval.
    FractionalBudget b;
    const Us d=period(144);
    CHECK(!b.observe41(d+d/2,d));
    const Us prior=b.creditUs;
    CHECK(!b.observe41(d,d)&&b.creditUs==prior);
    CHECK(b.observe41(2*d,d));
    b.consume(d);
    CHECK(b.creditUs<d);
    for(int i=0;i<3;++i)CHECK(!b.observe41(d,d));
    CHECK(b.creditUs==0);
    CHECK(!b.observe41(200000,d)&&b.creditUs==0);

    for(unsigned cap:{30u,45u,60u}){
        Source src(cap,true,true);src.stability41=true;src.displayPeriod=d;
        Plan plan=make40Plan(true,cap);plan.stability41=true;
        SyncEngine sync;
        Us t=t0;unsigned made=0;
        for(int i=0;i<240;++i,t+=period(cap)){
            CHECK(src.accept(t,t)==Source::Take::frame);
            auto a=sync.admit(plan,{src.serial,t,t},t,1,true,false);
            if(a.decision==Admission::generate){
                CHECK(plan.cutoff>t&&plan.realDue>plan.midDue);
                const auto now=std::max(t+500,plan.midDue);
                CHECK(sync.evaluate(plan,now,1,false,src.serial,0,1,false,0,0).action==Kind::mid);
                sync.recordDraw(plan,Kind::mid,Draw::ok,now,now+100);
                ++made;
            }
            CHECK(sync.evaluate(plan,plan.realDue,1,false,0,0,0,false,0,0).action==Kind::real);
            sync.recordDraw(plan,Kind::real,Draw::ok,plan.realDue,plan.realDue+100);
        }
        CHECK(sync.counters.presentReal==240&&made>=230);
    }
    ProfileMeter meter;
    unsigned recommended=0;
    for(unsigned i=0;i<420;++i)recommended=meter.observe(t0+i*period(80),144);
    CHECK(recommended==60);
    CHECK(meter.recommendation(90)==45);
    meter.reset();CHECK(meter.recommendation(144)==0);
    for(unsigned i=0;i<300;++i)recommended=meter.observe(t0+i*period(50),144);
    CHECK(recommended==45);
}

int main() {
    testFractionalBudgetBounds();
    testStability41();
    for (unsigned fps : {30u, 60u, 72u, 80u, 90u, 120u, 144u, 240u}) {
        runRateScenario(fps, false, false);
    }
    runRateScenario(120u, false, false, /*explicitCap=*/60u);
    runRateScenario(0, true, false);
    runRateScenario(0, true, true);
    testEarlyAndLateGpuResults();
    testBusySlotAndGpuLatencies(18000);
    testBusySlotAndGpuLatencies(35000);
    for (Us stall : {Us(50000), Us(120000), Us(200000)}) {
        testStallRecovery(stall);
    }
    testPreemptionFocusAndShutdown();
    testCompletedResultIdentityAndEpochGuard();
    testCentralizedCoordination();
    std::cout << "sync_engine_test: 30/60/72/80/90/120/144/240 FPS (fractional FG), explicit 60 cap, 68-90 jitter @ 144 Hz, early/late GPU, full slot, 18/35 ms GPU, 50/120/200 ms stalls, cancel, shutdown, epoch/identity guard & centralized coordination passed\n";
    return 0;
}
