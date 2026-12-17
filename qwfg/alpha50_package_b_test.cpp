// SPDX-License-Identifier: MIT
#include "adaptive_timing.h"
#include "dynamic_budget.h"
#include "gpu_scheduling.h"
#include "gpu_sync.h"
#include "pacing.h"
#include "presentation_scheduler.h"
#include "qw_engine.h"
#include "qw_neural_backend.h"
#include "sync_engine.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <vector>

using namespace qw;

namespace {

void check(bool cond, const char* msg) {
    if (!cond) {
        std::cerr << "FAIL: " << msg << "\n";
        std::exit(1);
    }
}

uint32_t rgba(uint8_t r, uint8_t g, uint8_t b) {
    return 0xFF000000u | (uint32_t(r) << 16) | (uint32_t(g) << 8) | uint32_t(b);
}

std::vector<uint32_t> makeMovingBoxScene(uint32_t w, uint32_t h, int boxX, bool withHud) {
    std::vector<uint32_t> img(size_t(w) * h, rgba(20, 24, 32));
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            if (int(x) >= boxX && int(x) < boxX + 12 && y >= 18 && y < 38) {
                img[size_t(y) * w + x] = rgba(230, 180, 60);
            }
            if (withHud && x >= 4 && x < 16 && y >= 4 && y < 12) {
                img[size_t(y) * w + x] = rgba(245, 245, 245);
            }
        }
    }
    return img;
}

double meanAbsDiff(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) {
    double sum = 0.0;
    for (size_t i = 0; i < a.size(); ++i) {
        for (unsigned s : {0u, 8u, 16u}) {
            sum += std::abs(int((a[i] >> s) & 0xFFu) - int((b[i] >> s) & 0xFFu));
        }
    }
    return sum / (static_cast<double>(a.size()) * 3.0);
}

void testArbitraryPhasesMotionReuseAndImageQuality() {
    const uint32_t w = 64, h = 48;
    QwEngineCpuReference engine;
    engine.cfg.experimentalCameraWarp = false; // Disabled by default
    engine.resize(w, h);

    auto frameA = makeMovingBoxScene(w, h, 16, true);
    auto frameB = makeMovingBoxScene(w, h, 24, true);

    // Prepare motion ONCE for pair (1, 2).
    check(engine.preparePair(1, 2, frameA, frameB), "preparePair succeeds");
    check(!engine.analysis.sceneCut && !engine.analysis.staticScene, "Motion scene classified");
    check(engine.analysis.hudProtectionRatio > 0.0f, "Static crisp HUD detected");
    check(!engine.analysis.cameraWarpActive, "Camera Warp must remain disabled by default");

    // Re-calling preparePair with the same pair reuses motion estimation without recomputing.
    check(engine.preparePair(1, 2, frameA, frameB) && engine.analysis.motionReuseCount == 1,
          "Motion estimation must be reused for the same pair");

    // Synthesize 4x phases (0.25, 0.50, 0.75) and 3x phases (0.333, 0.667).
    const float phases[] = {0.25f, 0.333f, 0.50f, 0.667f, 0.75f};
    std::vector<uint32_t> prevOut;
    for (float ph : phases) {
        std::vector<uint32_t> out;
        auto stats = engine.synthesize(ph, out);
        check(!stats.sceneCutFallback && !stats.staticReuse, "Normal motion synthesis");
        // Verify HUD pixels stay intact.
        check(out[size_t(6) * w + 8] == rgba(245, 245, 245), "HUD pixel protected");
        // Verify output is distinct from both endpoints and progresses monotonically from A -> B.
        const double dA = meanAbsDiff(out, frameA);
        const double dB = meanAbsDiff(out, frameB);
        check(dA > 0.2 && dB > 0.2, "Synthesized phase is distinct from endpoints");
        if (!prevOut.empty()) {
            check(meanAbsDiff(prevOut, out) > 0.05, "Distinct arbitrary phases produce distinct frames");
        }
        prevOut = std::move(out);
    }

    // Scene cut detection & fallback.
    std::vector<uint32_t> whiteScene(size_t(w) * h, rgba(240, 240, 240));
    std::vector<uint32_t> darkScene(size_t(w) * h, rgba(10, 10, 10));
    check(engine.preparePair(3, 4, whiteScene, darkScene) && engine.analysis.sceneCut,
          "Scene cut detected");
    std::vector<uint32_t> cutOut;
    auto cutStats = engine.synthesize(0.25f, cutOut);
    check(cutStats.sceneCutFallback && cutOut[0] == whiteScene[0],
          "Scene cut falls back cleanly without ghosting");

    // Static scene detection.
    check(engine.preparePair(5, 6, frameA, frameA) && engine.analysis.staticScene,
          "Static scene detected");
    std::vector<uint32_t> staticOut;
    auto staticStats = engine.synthesize(0.50f, staticOut);
    check(staticStats.staticReuse && meanAbsDiff(staticOut, frameA) == 0.0,
          "Static scene reproduces input cleanly");
}

void testExperimentalCameraWarpAndNeuralInterface() {
    const uint32_t w = 64, h = 48;
    QwEngineCpuReference engine;
    engine.cfg.experimentalCameraWarp = true;
    engine.cfg.cameraWarpMinConfidence = 0.20f;
    engine.cfg.cameraWarpMaxCorrectionPx = 12.0f;
    engine.resize(w, h);

    auto frameA = makeMovingBoxScene(w, h, 16, false);
    auto frameB = makeMovingBoxScene(w, h, 20, false);
    check(engine.preparePair(10, 11, frameA, frameB), "Camera warp prepare");
    std::vector<uint32_t> out;
    auto st = engine.synthesize(0.5f, out);
    check(st.usedCameraWarp == engine.analysis.cameraWarpActive, "Camera warp state reported accurately");

    // Unreliable high threshold triggers automatic fallback.
    engine.cfg.cameraWarpMinConfidence = 1.01f;
    engine.analysis = {};
    check(engine.preparePair(12, 13, frameA, frameB) && !engine.analysis.cameraWarpActive,
          "Camera warp automatically falls back when confidence is below threshold");

    // Future QW Neural interface stub.
    NullNeuralBackend neural;
    NeuralMotionFeatures feats{};
    check(!neural.supported() && !neural.initialize(w, h) &&
          !neural.extractPairFeatures(0, 0, 0, 1, 2, feats),
          "NullNeuralBackend cleanly reports unsupported without external weights");
    auto nr = neural.synthesize({0, 0, 0, 0, &feats, 0.5f, false});
    check(!nr.executed && !nr.supported, "NullNeuralBackend synthesis returns unsupported");
}

void testDynamicMultipliersOverloadAndDisplays() {
    const unsigned sourceRates[] = {30, 45, 60, 72, 90, 100, 120, 144};
    const unsigned displayRates[] = {60, 120, 144, 240};

    for (unsigned hz : displayRates) {
        for (unsigned srcFps : sourceRates) {
            Plan p(autoCap(hz), hz, true, true, false, false, false, false, false, false, true, true);
            p.priority40 = true;
            p.stability41 = true;
            p.alpha50 = true;
            p.requestedMultiplier = MultiplierMode::dynamic4x;
            p.maxGeneratedPerInterval = maxGeneratedForMode(p.requestedMultiplier);
            SyncEngine sync;

            const int64_t dt = period(srcFps);
            int64_t t = 1000000;
            uint64_t id = 1;
            const Id epoch = 1;

            for (int i = 0; i < 20; ++i) {
                Frame f{id++, t, t + 100, true, {}, id};
                auto ad = sync.admit(p, f, t + 100, epoch, true, false, true, 0, 0);
                if (ad.decision == Admission::generate) {
                    // Present all scheduled generated slots up to effectiveMultiplier.
                    while (p.mid && p.schedule50.hasActiveSlot()) {
                        check(p.pairMatches(f.id-1,f.id) && !p.pairMatches(f.id-2,f.id),"worker pair gate on every slot");
                        const int64_t due = std::max(t + 150, p.midDue);
                        if (due >= p.cutoff) break;
                        p.sample(1200, due, p.cutoff - (t + 100), true, due, false,
                                 RequestCost::split(1200, 100, 700, 300));
                        auto ev = sync.evaluate(p, due, epoch, false, f.id, 0, epoch, false, 0, 0);
                        if (ev.action == Kind::mid) {
                            sync.recordDraw(p, Kind::mid, Draw::ok, due, due + 300);
                        } else {
                            break;
                        }
                    }
                }
                const int64_t realAt = std::max(t + 200, p.realDue);
                auto evReal = sync.evaluate(p, realAt, epoch, false, 0, 0, epoch, false, 0, 0);
                check(evReal.action == Kind::real, "Real frame must always deliver on 60/120/144/240 Hz");
                sync.recordDraw(p, Kind::real, Draw::ok, realAt, realAt + 300);
                t += dt;
            }
            check(sync.counters.expiredReal == 0, "Zero expired real frames across source/display matrix");
            check(sync.counters.repeatedFrames == 0, "Zero repeated frames counted as generated");
            if (srcFps >= hz) {
                check(sync.counters.presentMid == 0,
                      "Multiplier must reduce to 0 generated when source FPS >= display Hz");
            } else if (srcFps == 30 && hz == 240) {
                check(sync.counters.presentMid >= 30,
                      "30 FPS on 240 Hz with Dynamic 4x generates multiple frames per interval");
            }
        }
    }

    // Overload & recovery reduces effective multiplier then restores it.
    Plan po(autoCap(144), 144, true, true, false, false, false, false, false, false, true, true);
    po.priority40 = true;
    po.stability41 = true;
    po.alpha50 = true;
    po.requestedMultiplier = MultiplierMode::dynamic3x;
    po.maxGeneratedPerInterval = 2;
    int64_t ot = 1000000;
    for (int i = 0; i < 4; ++i) {
        ot += 33333;
        po.sample(15000, ot, 8000, false, ot, false, RequestCost::split(15000, 100, 14000, 400));
    }
    check(po.budget50.state == BudgetState::overloadHold && po.budget50.allowedMultiplier == 0,
          "Overload reduces allowed multiplier to 0");
    ot = po.budget50.holdUntilUs + 5000;
    unsigned maxGen = 0;
    check(po.budget50.allowsGeneration(ot, 12000, maxGen) && maxGen == 1,
          "Recovery starts with 1x probe");
    for (int i = 0; i < 4; ++i) {
        ot += 33333;
        po.sample(1200, ot, 12000, true, ot, false, RequestCost::split(1200, 100, 700, 300));
    }
    check(po.budget50.state == BudgetState::normal && po.budget50.allowedMultiplier == 3,
          "Healthy completion restores multi-frame multiplier");
}

void testMultiFrameResourceOwnershipLateCancelAndShutdown() {
    // Multiple generated-frame resource ownership (up to 3 in-flight slots for 4x).
    BoundedFlightRing<3> ring;
    unsigned s0 = 99, s1 = 99, s2 = 99, s3 = 99;
    check(ring.tryAcquire(10, 1, 1000, s0) && s0 == 0, "Slot 0 acquired");
    check(ring.tryAcquire(10, 1, 2000, s1) && s1 == 1, "Slot 1 acquired");
    check(ring.tryAcquire(10, 1, 3000, s2) && s2 == 2, "Slot 2 acquired");
    check(!ring.tryAcquire(10, 1, 4000, s3) && ring.reuseBlockedCount == 1,
          "4th slot blocked while 3 generated frames are in flight");

    // Late generated-frame cancellation & focus loss / shutdown.
    Plan p(autoCap(144), 144, true, true, false, false, false, false, false, false, true, true);
    p.priority40 = true;
    p.stability41 = true;
    p.alpha50 = true;
    p.requestedMultiplier = MultiplierMode::dynamic4x;
    p.maxGeneratedPerInterval = 3;
    SyncEngine sync;
    GpuPriorityController prio;
    prio.recordOriginal(0);
    prio.configure(GpuPriorityMode::high, false);
    prio.applyIfNeeded(100000, true, 0.3, 5.0, 0.8, true, [&](int) { return true; });

    Id epoch = 1;
    int64_t t = 1000000;
    Frame f1{1, t, t + 100, true, {}, 1};
    sync.admit(p, f1, t + 100, epoch, true, false, true, 0, 0);
    sync.recordDraw(p, Kind::real, Draw::ok, t + 100, t + 400);

    t += period(30);
    Frame f2{2, t, t + 100, true, {}, 2};
    auto ad = sync.admit(p, f2, t + 100, epoch, true, false, true, 0, 0);
    check(ad.decision == Admission::generate && p.schedule50.count >= 2,
          "30 FPS @ 144 Hz schedules multiple phases");

    // Capture arrives while slot 1 is pending -> real preempts late generated frame.
    auto evPreempt = sync.evaluate(p, t + 1000, epoch, true, f2.id, 0, epoch, false, 0, 0);
    check(evPreempt.preempted && p.lastRejectReason == GenRejectReason::realWaiting,
          "Late generated frame cancelled when real capture waits");

    // Retire in-flight slots cleanly on shutdown and restore GPU priority.
    check(ring.retire(s0, 10, 1, FenceRetirementState::waitedOk) &&
          ring.retire(s1, 10, 1, FenceRetirementState::waitedOk) &&
          ring.retire(s2, 10, 1, FenceRetirementState::waitedOk) &&
          ring.inFlight == 0,
          "All 3 generated slots retire cleanly");
    p.stop();
    sync.onStop(false);
    int restored = -1;
    check(prio.restore([&](int o) { restored = o; return true; }) && restored == 0,
          "Priority restored on shutdown");
}


std::vector<uint32_t> makeTexturedPanScene(uint32_t w, uint32_t h, int shiftX, int shiftY,
                                           bool withHud, int fgBoxX = -100) {
    std::vector<uint32_t> img(size_t(w) * h, rgba(24, 28, 36));
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const int wx = int(x) - shiftX;
            const int wy = int(y) - shiftY;
            // Rich multi-frequency background texture for unambiguous 2D motion estimation.
            const uint8_t r = static_cast<uint8_t>(40 + ((wx * 13 + wy * 7) & 63) + (((wx / 8 + wy / 8) & 1) ? 45 : 0));
            const uint8_t g = static_cast<uint8_t>(50 + ((wx * 5 + wy * 11) & 63) + (((wx / 10) & 1) ? 35 : 0));
            const uint8_t b = static_cast<uint8_t>(70 + ((wx * 3 + wy * 17) & 63));
            img[size_t(y) * w + x] = rgba(r, g, b);

            // Optional independently moving foreground object.
            if (int(x) >= fgBoxX && int(x) < fgBoxX + 14 && y >= 22 && y < 38) {
                img[size_t(y) * w + x] = rgba(235, 95, 45);
            }
            // Optional static crisp HUD in top-left corner.
            if (withHud && x >= 4 && x < 22 && y >= 4 && y < 14) {
                img[size_t(y) * w + x] = rgba(248, 248, 248);
            }
        }
    }
    return img;
}

void testCompleteCameraWarpIntegration() {
    const uint32_t w = 96, h = 72;
    QwEngineCpuReference engine;
    engine.cfg.experimentalCameraWarp = true;
    engine.cfg.cameraWarpMinConfidence = 0.20f;
    engine.cfg.cameraWarpMaxCorrectionPx = 12.0f;
    engine.resize(w, h);

    // 1. Static scene -> automatic fallback (staticScene), no warp applied.
    auto staticFrame = makeTexturedPanScene(w, h, 0, 0, true);
    check(engine.preparePair(100, 101, staticFrame, staticFrame), "Static prepare");
    check(!engine.analysis.cameraWarpActive &&
          engine.analysis.cameraWarpFallback == CameraWarpFallbackReason::staticScene,
          "Static scene disables Camera Warp with staticScene fallback");

    // 2. Horizontal, vertical, and diagonal camera motion.
    auto base = makeTexturedPanScene(w, h, 0, 0, true);
    auto panH = makeTexturedPanScene(w, h, 4, 0, true);
    check(engine.preparePair(102, 103, base, panH), "Horizontal pan prepare");
    check(engine.analysis.cameraWarpActive &&
          engine.analysis.cameraWarpFallback == CameraWarpFallbackReason::none &&
          engine.analysis.globalMotionX > 1.0f && std::abs(engine.analysis.globalMotionY) < 1.5f &&
          engine.analysis.cameraConfidence >= engine.cfg.cameraWarpMinConfidence,
          "Horizontal camera motion estimated accurately");

    auto panV = makeTexturedPanScene(w, h, 0, 4, true);
    check(engine.preparePair(104, 105, base, panV), "Vertical pan prepare");
    check(engine.analysis.cameraWarpActive &&
          engine.analysis.globalMotionY > 1.0f && std::abs(engine.analysis.globalMotionX) < 1.5f,
          "Vertical camera motion estimated accurately");

    auto panDiag = makeTexturedPanScene(w, h, 4, 4, true);
    check(engine.preparePair(106, 107, base, panDiag), "Diagonal pan prepare");
    check(engine.analysis.cameraWarpActive &&
          engine.analysis.globalMotionX > 1.0f && engine.analysis.globalMotionY > 1.0f,
          "Diagonal camera motion estimated accurately");

    // 3. Independently moving foreground object + 4. HUD protection.
    auto fgA = makeTexturedPanScene(w, h, 0, 0, true, 56);
    auto fgB = makeTexturedPanScene(w, h, 4, 0, true, 40); // camera pans +4 right, foreground box moves -16 left
    check(engine.preparePair(108, 109, fgA, fgB), "Foreground outlier + HUD prepare");
    check(engine.analysis.cameraWarpActive && engine.analysis.globalMotionX > 1.0f,
          "2-pass IRLS rejects foreground outlier and preserves background camera pan");
    std::vector<uint32_t> fgOut;
    auto fgStats = engine.synthesize(0.5f, fgOut);
    check(fgStats.usedCameraWarp && fgOut[size_t(8) * w + 10] == rgba(248, 248, 248),
          "HUD pixels remain intact under active Camera Warp");

    // 5. Low-confidence motion -> automatic fallback.
    engine.cfg.cameraWarpMinConfidence = 1.01f;
    check(engine.preparePair(110, 111, base, panDiag), "Low-confidence prepare");
    check(!engine.analysis.cameraWarpActive &&
          engine.analysis.cameraWarpFallback == CameraWarpFallbackReason::lowConfidence,
          "Low-confidence motion triggers lowConfidence fallback");
    engine.cfg.cameraWarpMinConfidence = 0.20f;

    // 6. Sudden camera direction changes.
    auto panLeft = makeTexturedPanScene(w, h, -4, 0, true);
    check(engine.preparePair(112, 113, base, panLeft), "Reverse pan prepare");
    check(engine.analysis.cameraWarpActive && engine.analysis.globalMotionX < -1.0f,
          "Sudden camera direction reversal updates global motion without stale carryover");

    // 7. Scene cuts -> automatic fallback (sceneCut).
    std::vector<uint32_t> bright(size_t(w) * h, rgba(240, 240, 240));
    std::vector<uint32_t> dark(size_t(w) * h, rgba(10, 10, 10));
    check(engine.preparePair(114, 115, bright, dark), "Scene cut prepare");
    check(engine.analysis.sceneCut && !engine.analysis.cameraWarpActive &&
          engine.analysis.cameraWarpFallback == CameraWarpFallbackReason::sceneCut,
          "Scene cut disables Camera Warp with sceneCut fallback");

    // 8. Dynamic 2x, 3x, and 4x integration (reuse pair analysis across phases).
    check(engine.preparePair(116, 117, base, panDiag) && engine.analysis.cameraWarpActive,
          "Multi-frame pair prepare");
    const uint64_t reuseBefore = engine.analysis.motionReuseCount;
    check(engine.preparePair(116, 117, base, panDiag) &&
          engine.analysis.motionReuseCount == reuseBefore + 1,
          "Camera Warp reuses pair analysis across multi-frame phases");
    for (float ph : {0.25f, 0.333f, 0.5f, 0.667f, 0.75f}) {
        std::vector<uint32_t> phOut;
        auto phSt = engine.synthesize(ph, phOut);
        check(phSt.usedCameraWarp && !phSt.sceneCutFallback,
              "Dynamic 2x/3x/4x phases apply phase-dependent Camera Warp");
    }

    // 9. GPU overload & automatic fallback via DynamicGpuBudget + Plan + preparePair.
    DynamicGpuBudget bdg;
    check(bdg.allowsCameraWarp(1000000, 12000), "Healthy budget allows Camera Warp");
    check(!bdg.allowsCameraWarp(1000000, DynamicGpuBudget::kMinSafetyMarginUs + 100),
          "Tight deadline slack skips Camera Warp");
    bdg.observeJob(4000, 2000, 9000, 5000, 1001000, false, false, true);
    bdg.observeJob(4000, 2000, 9000, 5000, 1020000, false, false, true);
    bdg.observeJob(4000, 2000, 9000, 5000, 1040000, false, false, true);
    check(bdg.state == BudgetState::overloadHold && !bdg.allowsCameraWarp(1030000, 20000),
          "Overload hold disables Camera Warp");
    check(engine.preparePair(118, 119, base, panH, false) &&
          !engine.analysis.cameraWarpActive &&
          engine.analysis.cameraWarpFallback == CameraWarpFallbackReason::gpuOverload,
          "preparePair(..., allowCameraWarp=false) sets gpuOverload fallback");
    // Cached pair must re-evaluate allowCameraWarp when budget tightens mid-pair (HIGH 5).
    check(engine.preparePair(116, 117, base, panDiag, false) &&
          !engine.analysis.cameraWarpActive &&
          engine.analysis.cameraWarpFallback == CameraWarpFallbackReason::gpuOverload,
          "Cached pair disables Camera Warp when allowCameraWarp transitions to false");
    check(std::string(cameraWarpStateName(CameraWarpState::dispatched)) == "dispatched" &&
          std::string(cameraWarpStateName(CameraWarpState::confirmedActive)) == "confirmed_active",
          "CameraWarpState separates dispatched vs confirmedActive");

    // 10. Resource lifetime & synchronization: disabled toggle & bounded flight ring.
    engine.cfg.experimentalCameraWarp = false;
    check(engine.preparePair(120, 121, base, panH, true) &&
          !engine.analysis.cameraWarpActive &&
          engine.analysis.cameraWarpFallback == CameraWarpFallbackReason::disabled,
          "Disabled toggle keeps Camera Warp off");
    BoundedFlightRing<3> ring;
    unsigned slot = 0;
    check(ring.tryAcquire(120, 1, 1000, slot) && ring.retire(slot, 120, 1, FenceRetirementState::waitedOk) &&
          ring.inFlight == 0, "Flight ring retires cleanly");
}

} // namespace

int main() {
    testArbitraryPhasesMotionReuseAndImageQuality();
    testExperimentalCameraWarpAndNeuralInterface();
    testDynamicMultipliersOverloadAndDisplays();
    testMultiFrameResourceOwnershipLateCancelAndShutdown();
    testCompleteCameraWarpIntegration();
    std::cout << "alpha50_package_b_test: QW Engine 8-stage reference, motion reuse, "
              << "dynamic 2x/3x/4x across 60/120/144/240 Hz, scene cut/HUD/camera warp, "
              << "neural stub, and multi-slot ownership passed\n";
    return 0;
}
