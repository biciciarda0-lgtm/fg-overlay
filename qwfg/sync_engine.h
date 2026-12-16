// SPDX-License-Identifier: MIT
#pragma once
#include "pacing.h"
#include <cstdint>

namespace qw {

enum class SlotState : uint8_t {
    idle,
    running,
    ready,
    rejected,
    draining
};

enum class SyncDropKind : uint8_t {
    none,
    realPriority,
    lateGpu,
    rejected,
    creditTimeout,
    cutoff
};

struct SyncCounters {
    uint64_t admitSeed = 0;
    uint64_t admitGenerate = 0;
    uint64_t admitCadence = 0;
    uint64_t admitPressure = 0;
    uint64_t admitBudget = 0;
    uint64_t admitRefresh = 0;
    uint64_t admitStale = 0;

    uint64_t preemptCaptureWaiting = 0;
    uint64_t dropCutoff = 0;
    uint64_t dropLateGpu = 0;
    uint64_t dropCreditTimeout = 0;
    uint64_t dropRejected = 0;
    uint64_t dropDrawLate = 0;
    uint64_t dropRetryLimit = 0;
    uint64_t dropFocus = 0;
    uint64_t dropStop = 0;

    uint64_t presentMid = 0;
    uint64_t presentReal = 0;
    uint64_t expiredReal = 0;
    uint64_t stallRecoveries = 0;
    uint64_t lateGeneratedAllowed = 0;
    uint64_t repeatedFrames = 0;
};

struct SyncSnapshot {
    Us now = 0;
    Id epoch = 0;
    Id frameId = 0;
    Us realDue = 0;
    Us midDue = 0;
    Us cutoff = 0;
    Us expiry = 0;
    Us retryAt = 0;
    bool midActive = false;
    bool afterMid = false;
    bool creditMissing = false;
    bool captureWaiting = false;
    SlotState slot = SlotState::idle;
    Id slotFrameId = 0;
    Id slotEpoch = 0;
    Id resultFrameId = 0;
    Id resultEpoch = 0;
    bool workerFree = false;
};

struct SyncAdmitResult {
    Admission decision = Admission::stale;
    bool replacing = false;
    bool preempted = false;
    bool noLaunchCredit = false;
    bool creditJustGranted = false;
    SyncSnapshot snapshot{};
};

struct SyncEvalResult {
    Kind action = Kind::wait;
    bool cancelWorker = false;
    bool preempted = false;
    bool wasMid = false;
    SyncDropKind dropKind = SyncDropKind::none;
    const char* dropReason = nullptr;
    SyncSnapshot snapshot{};
};

struct SyncDrawResult {
    bool retryLimitDrop = false;
    bool paired = false;
    SyncSnapshot snapshot{};
};

// Single coordinator for the Alpha 4.0 priority path.
// Plan remains the sole owner of timing deadlines (realDue, midDue, cutoff,
// expiry, retry); SyncEngine centralizes admission, slot/epoch validation,
// preemption, drop classification, and draw outcome transitions on one snapshot.
struct SyncEngine {
    SyncCounters counters{};
    SyncSnapshot lastSnapshot{};

    bool acceptsCapture(const Plan& plan) const {
        return plan.acceptsCapture();
    }

    Us sleepUs(const Plan& plan, Us now, Id readyId) const {
        return plan.sleep(now, readyId);
    }

    static SlotState classifySlot(Id activeFrameId, Id epoch, bool midActive,
                                  Id readyId, Id rejectedId, Id resultEpoch,
                                  bool workerBusy, Id slotFrameId, Id slotEpoch) {
        if (readyId != 0 && readyId == activeFrameId && resultEpoch == epoch && midActive)
            return SlotState::ready;
        if (rejectedId != 0 && rejectedId == activeFrameId && resultEpoch == epoch)
            return SlotState::rejected;
        if (workerBusy) {
            if (activeFrameId != 0 && slotFrameId == activeFrameId && slotEpoch == epoch && midActive)
                return SlotState::running;
            return SlotState::draining;
        }
        return SlotState::idle;
    }

    static SyncSnapshot captureSnapshot(const Plan& plan, Us now, Id epoch, bool captureWaiting,
                                        Id readyId, Id rejectedId, Id resultEpoch,
                                        bool workerBusy, Id slotFrameId, Id slotEpoch) {
        SyncSnapshot s{};
        s.now = now;
        s.epoch = epoch;
        s.frameId = plan.pending.id;
        s.realDue = plan.realDue;
        s.midDue = plan.midDue;
        s.cutoff = plan.cutoff;
        s.expiry = plan.expiry;
        s.retryAt = plan.retry;
        s.midActive = plan.mid;
        s.afterMid = plan.afterMid;
        s.creditMissing = plan.creditMissing;
        s.captureWaiting = captureWaiting;
        s.slotFrameId = slotFrameId;
        s.slotEpoch = slotEpoch;
        s.resultFrameId = readyId ? readyId : rejectedId;
        s.resultEpoch = s.resultFrameId ? resultEpoch : 0;
        s.workerFree = !workerBusy;
        s.slot = classifySlot(s.frameId, epoch, s.midActive, readyId, rejectedId, resultEpoch,
                              workerBusy, slotFrameId, slotEpoch);
        return s;
    }

    SyncAdmitResult admit(Plan& plan, const Frame& frame, Us now, Id epoch,
                          bool workerFree, bool captureWaiting,
                          bool hasLaunchCredit = true,
                          Id slotFrameId = 0, Id slotEpoch = 0) {
        SyncAdmitResult out{};
        out.replacing = plan.pending.id != 0;

        const bool stallGap = plan.last.id != 0 &&
            (frame.capture.interrupted || frame.capture.jumped ||
             frame.source - plan.last.source >= adaptiveMaxSpan ||
             frame.arrival - plan.last.arrival >= adaptiveMaxSpan);

        out.decision = plan.take(frame, now, workerFree);
        if (out.decision == Admission::generate && plan.prioritizeReal(now, captureWaiting)) {
            ++counters.preemptCaptureWaiting;
            out.decision = Admission::pressure;
            out.preempted = true;
        }

        if (out.decision == Admission::generate) {
            if (!hasLaunchCredit) {
                out.noLaunchCredit = true;
                if (!plan.creditMissing)
                    plan.creditMissing = true;
            } else if (plan.creditMissing) {
                out.creditJustGranted = true;
            }
        }

        switch (out.decision) {
            case Admission::seed: ++counters.admitSeed; break;
            case Admission::generate: ++counters.admitGenerate; break;
            case Admission::cadence:
                ++counters.admitCadence;
                if (stallGap) ++counters.stallRecoveries;
                break;
            case Admission::pressure: ++counters.admitPressure; break;
            case Admission::budget: ++counters.admitBudget; break;
            case Admission::refresh: ++counters.admitRefresh; break;
            case Admission::stale: ++counters.admitStale; break;
        }

        const Id activeSlotId = (out.decision == Admission::generate) ? plan.pending.id : slotFrameId;
        const Id activeSlotEpoch = (out.decision == Admission::generate) ? epoch : slotEpoch;
        const bool busyAfter = !workerFree || (out.decision == Admission::generate);
        out.snapshot = captureSnapshot(plan, now, epoch, captureWaiting, 0, 0, 0,
                                       busyAfter, activeSlotId, activeSlotEpoch);
        if (out.decision != Admission::stale)
            lastSnapshot = out.snapshot;
        return out;
    }

    SyncEvalResult evaluate(Plan& plan, Us now, Id epoch, bool captureWaiting,
                            Id readyId, Id rejectedId, Id resultEpoch,
                            bool workerBusy, Id slotFrameId, Id slotEpoch) {
        SyncEvalResult out{};
        out.snapshot = captureSnapshot(plan, now, epoch, captureWaiting, readyId, rejectedId, resultEpoch,
                                       workerBusy, slotFrameId, slotEpoch);
        out.wasMid = out.snapshot.midActive;

        if (!out.snapshot.frameId) {
            if (readyId != 0 || rejectedId != 0) {
                ++counters.dropLateGpu;
                out.cancelWorker = true;
                out.dropKind = SyncDropKind::lateGpu;
                out.dropReason = "late_gpu";
            }
            lastSnapshot = out.snapshot;
            return out;
        }

        // Guard against late or cross-frame/cross-epoch GPU results.
        Id effectiveReady = readyId;
        if (readyId != 0) {
            const bool validTarget = (readyId == out.snapshot.frameId) &&
                                     (resultEpoch == epoch) &&
                                     out.snapshot.midActive &&
                                     now < out.snapshot.cutoff &&
                                     !captureWaiting;
            if (!validTarget) {
                ++counters.dropLateGpu;
                effectiveReady = 0;
                out.cancelWorker = true;
                out.dropKind = SyncDropKind::lateGpu;
                out.dropReason = "late_gpu";
            }
        }

        Id effectiveRejected = 0;
        if (rejectedId != 0) {
            if (rejectedId == out.snapshot.frameId && resultEpoch == epoch) {
                effectiveRejected = rejectedId;
            } else {
                ++counters.dropLateGpu;
                out.cancelWorker = true;
            }
        }

        if (plan.prioritizeReal(now, captureWaiting)) {
            ++counters.preemptCaptureWaiting;
            out.preempted = true;
            out.cancelWorker = true;
            out.dropKind = SyncDropKind::realPriority;
            out.dropReason = "real_priority";
        }

        out.action = plan.action(now, effectiveReady, effectiveRejected);
        if (plan.alpha50 && out.action == Kind::mid && now > out.snapshot.midDue) {
            ++counters.lateGeneratedAllowed;
        }

        if (out.wasMid && !plan.mid && !out.preempted) {
            out.cancelWorker = true;
            const bool earlyReject = (effectiveRejected == out.snapshot.frameId && now < out.snapshot.cutoff);
            if (earlyReject) {
                ++counters.dropRejected;
                out.dropKind = SyncDropKind::rejected;
                out.dropReason = "rejected";
            } else if (plan.creditMissing) {
                ++counters.dropCreditTimeout;
                plan.lastRejectReason = GenRejectReason::noCredit;
                out.dropKind = SyncDropKind::creditTimeout;
                out.dropReason = "credit_timeout";
            } else {
                ++counters.dropCutoff;
                plan.lastRejectReason = GenRejectReason::deadlineTooTight;
                out.dropKind = SyncDropKind::cutoff;
                out.dropReason = "cutoff";
            }
        }

        if (out.action == Kind::expired) {
            ++counters.expiredReal;
            if (out.wasMid) out.cancelWorker = true;
        }

        out.snapshot = captureSnapshot(plan, now, epoch, captureWaiting, effectiveReady, effectiveRejected,
                                       (effectiveReady || effectiveRejected) ? epoch : 0,
                                       workerBusy, slotFrameId, slotEpoch);
        lastSnapshot = out.snapshot;
        return out;
    }

    SyncDrawResult recordDraw(Plan& plan, Kind kind, Draw result, Us drawStart, Us drawEnd) {
        SyncDrawResult out{};
        const bool wasMid = (kind == Kind::mid);
        out.paired = !wasMid && plan.afterMid;
        if (result == Draw::ok)
            plan.samplePresent(drawEnd - drawStart, drawEnd);
        plan.result(kind, result, drawEnd);

        if (result == Draw::ok) {
            if (wasMid) ++counters.presentMid;
            else ++counters.presentReal;
        } else if (result == Draw::late) {
            if (wasMid) { ++counters.dropDrawLate; plan.lastRejectReason = GenRejectReason::deadlineTooTight; }
        } else if (wasMid && result == Draw::drawing && !plan.mid) {
            out.retryLimitDrop = true;
            ++counters.dropRetryLimit;
        }

        lastSnapshot.midActive = plan.mid;
        lastSnapshot.afterMid = plan.afterMid;
        lastSnapshot.creditMissing = plan.creditMissing;
        lastSnapshot.retryAt = plan.retry;
        lastSnapshot.frameId = plan.pending.id;
        out.snapshot = lastSnapshot;
        return out;
    }

    void onFocusReset() {
        if (lastSnapshot.midActive) ++counters.dropFocus;
        lastSnapshot = {};
    }

    void onStop(bool hadMid) {
        if (hadMid) ++counters.dropStop;
        lastSnapshot = {};
    }
};

}
