// SPDX-License-Identifier: MIT
#include "dynamic_budget.h"
#include "pacing.h"
#include "qw_engine.h"
#include "qw_version.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace qw;

static void check(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}

static uint32_t gray(float v) {
    const uint32_t c = static_cast<uint32_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
    return 0xFF000000u | (c << 16) | (c << 8) | c;
}

static std::vector<uint32_t> makeBlockNoise(uint32_t w, uint32_t h, uint32_t cellPx, int shiftX, int shiftY) {
    std::vector<uint32_t> img(size_t(w) * h, 0xFF000000u);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const int sx = (int(x) - shiftX) / int(cellPx);
            const int sy = (int(y) - shiftY) / int(cellPx);
            uint32_t hash = uint32_t(sx * 73856093) ^ uint32_t(sy * 19349663) ^ 0x9E3779B9u;
            hash ^= hash >> 16;
            hash *= 0x7FEB352Du;
            hash ^= hash >> 15;
            const float val = 0.12f + 0.76f * (float(hash & 0xFFu) / 255.0f);
            img[size_t(y) * w + x] = gray(val);
        }
    }
    return img;
}

static std::vector<uint32_t> makeSinePattern(uint32_t w, uint32_t h, int shiftX, int shiftY, float freq) {
    std::vector<uint32_t> img(size_t(w) * h, 0xFF000000u);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const float sx = float(int(x) - shiftX);
            const float sy = float(int(y) - shiftY);
            const float v = 0.5f + 0.25f * std::sin(sx * freq) + 0.25f * std::cos(sy * freq * 0.9f);
            img[size_t(y) * w + x] = gray(v);
        }
    }
    return img;
}

static std::vector<uint32_t> makeFgBgScene(uint32_t w, uint32_t h, int bgDx, int fgDx, int fgDy) {
    auto img = makeBlockNoise(w, h, 8, bgDx, 0);
    const int cx = int(w) / 2 + fgDx;
    const int cy = int(h) / 2 + fgDy;
    const int rw = 20, rh = 20;
    for (int y = std::max(0, cy - rh); y < std::min(int(h), cy + rh); ++y) {
        for (int x = std::max(0, cx - rw); x < std::min(int(w), cx + rw); ++x) {
            const int lx = (x - cx) / 5;
            const int ly = (y - cy) / 5;
            uint32_t hsh = uint32_t(lx * 2654435761u) ^ uint32_t(ly * 1597334677u);
            img[size_t(y) * w + x] = gray(0.15f + 0.75f * float(hsh & 0xFFu) / 255.0f);
        }
    }
    return img;
}

static double meanInteriorFlowError(const QwEngineCpuReference& ref, float trueFullDx, float trueFullDy, int margin = 20) {
    const float trueHalfDx = trueFullDx * 0.5f;
    const float trueHalfDy = trueFullDy * 0.5f;
    double errSum = 0.0;
    uint64_t count = 0;
    const int m = std::max(1, margin / 2);
    for (uint32_t y = m; y + m < ref.halfH; ++y) {
        for (uint32_t x = m; x + m < ref.halfW; ++x) {
            const auto& fl = ref.flowHalf[size_t(y) * ref.halfW + x];
            errSum += std::hypot(fl.fx - trueHalfDx, fl.fy - trueHalfDy);
            ++count;
        }
    }
    return count ? (errSum / double(count)) : 999.0;
}

static double runMotionCase(uint32_t w, uint32_t h, const std::vector<uint32_t>& a, const std::vector<uint32_t>& b,
                            int dx, int dy, bool usePyramid, bool twoStepOptIn, float& outOccRatio) {
    QwEngineCpuReference ref;
    ref.cfg.experimentalCameraWarp = false;
    ref.cfg.usePyramidMotion = usePyramid;
    ref.cfg.useGuardedTwoStepFallback = twoStepOptIn;
    ref.cfg.motionSearchRadius = 4;
    ref.cfg.pyramidRefineRadius = 2;
    ref.resize(w, h);
    check(ref.preparePair(1, 2, a, b, false), "preparePair failed");
    outOccRatio = ref.analysis.occlusionRatio;
    return meanInteriorFlowError(ref, float(dx), float(dy), 32);
}

int main() {
    std::cout << "=== " << QWFG_VERSION_STR << " Regression Suite ===" << std::endl;

    // 1. Version identity check
    check(std::string(QWFG_VERSION_STR).find("Alpha 5.2 Revision") != std::string::npos, "version string must identify Alpha 5.2 Revision");

    // 2. Motion accuracy table: pyramid vs exhaustive (81) vs guarded 33-cand across H/V/D and beyond +-8 px
    struct Case { const char* name; int dx; int dy; int kind; }; // kind: 0=noise4, 1=noise8, 2=sine
    const Case cases[] = {
        {"noise4  (2,0)",   2,  0, 0},
        {"noise4  (6,4)",   6,  4, 0},
        {"noise4  (0,6)",   0,  6, 0},
        {"sine    (6,4)",   6,  4, 2},
        {"noise8  (8,0)",   8,  0, 1},
        {"noise8  (12,0)", 12,  0, 1},
        {"noise8  (0,12)",  0, 12, 1},
        {"noise8  (12,8)", 12,  8, 1},
        {"noise8  (16,0)", 16,  0, 1},
        {"noise8 (-16,8)",-16,  8, 1},
        {"noise8  (24,0)", 24,  0, 1},
    };
    const uint32_t W = 192, H = 128;
    std::cout << "\nMotion Accuracy (mean fwd flow error, half-res texels):\n";
    std::cout << std::left << std::setw(18) << "Case"
              << std::setw(14) << "Pyramid(L3-1)"
              << std::setw(14) << "Exh(81)"
              << std::setw(14) << "33-cand"
              << "PyramidOcc\n";
    for (const auto& c : cases) {
        std::vector<uint32_t> a, b;
        if (c.kind == 0) { a = makeBlockNoise(W, H, 4, 0, 0); b = makeBlockNoise(W, H, 4, c.dx, c.dy); }
        else if (c.kind == 1) { a = makeBlockNoise(W, H, 8, 0, 0); b = makeBlockNoise(W, H, 8, c.dx, c.dy); }
        else { a = makeSinePattern(W, H, 0, 0, 0.35f); b = makeSinePattern(W, H, c.dx, c.dy, 0.35f); }

        float occPyr = 0, occExh = 0, occ33 = 0;
        const double ePyr = runMotionCase(W, H, a, b, c.dx, c.dy, true, false, occPyr);
        const double eExh = runMotionCase(W, H, a, b, c.dx, c.dy, false, false, occExh);
        const double e33  = runMotionCase(W, H, a, b, c.dx, c.dy, false, true, occ33);
        std::cout << std::left << std::setw(18) << c.name
                  << std::fixed << std::setprecision(3)
                  << std::setw(14) << ePyr
                  << std::setw(14) << eExh
                  << std::setw(14) << e33
                  << std::setprecision(1) << (occPyr * 100.0f) << "%" << std::endl;

        // Within old +-8 px range, exhaustive MUST be near-exact and pyramid accurate.
        if (std::abs(c.dx) <= 8 && std::abs(c.dy) <= 8) {
            check(eExh < 0.25, "exhaustive 81-cand must solve <=8px motion");
            check(ePyr < 0.80, "pyramid must solve <=8px motion cleanly");
        }
        // Beyond old +-8 px range (12, 16, 24 px), pyramid MUST clearly outperform single-level exhaustive!
        if (std::abs(c.dx) >= 12 || std::abs(c.dy) >= 12) {
            check(ePyr < 1.0, "pyramid must accurately track >8px motion");
            check(ePyr < eExh * 0.5, "pyramid must substantially beat single-level +-8px search");
        }
    }

    // 3. Independently moving foreground & background + occlusion consistency
    {
        QwEngineCpuReference ref;
        ref.cfg.experimentalCameraWarp = false;
        ref.cfg.usePyramidMotion = true;
        ref.resize(160, 120);
        auto a = makeFgBgScene(160, 120, 0, 0, 0);
        auto b = makeFgBgScene(160, 120, 4, -12, 4);
        check(ref.preparePair(1, 2, a, b, false), "fg/bg preparePair");
        // Verify foreground and background vectors diverge cleanly and occlusion detects boundary
        const auto& bgFl = ref.flowHalf[size_t(10) * ref.halfW + 10];
        const auto& fgFl = ref.flowHalf[size_t(ref.halfH / 2 + 2) * ref.halfW + (ref.halfW / 2 - 6)];
        check(std::hypot(bgFl.fx - fgFl.fx, bgFl.fy - fgFl.fy) > 2.0f, "fg/bg distinct motion vectors");
        check(ref.analysis.occlusionRatio > 0.005f, "occlusion boundary detected on fg/bg scene");
    }

    // 4. Scene cut detection with Camera Warp disabled (AUD-05 / QW-03)
    {
        QwEngineCpuReference ref;
        ref.cfg.experimentalCameraWarp = false;
        ref.resize(64, 48);
        std::vector<uint32_t> dark(64 * 48, 0xFF101010u);
        std::vector<uint32_t> bright(64 * 48, 0xFFEEEEEEu);
        check(ref.preparePair(1, 2, dark, bright, false), "scene cut preparePair");
        check(ref.analysis.sceneCut, "scene cut detected with camera warp OFF");
        std::vector<uint32_t> mid;
        auto stats = ref.synthesize(0.25f, mid);
        check(stats.sceneCutFallback && mid == dark, "scene cut t<0.5 holds frame A");
        stats = ref.synthesize(0.75f, mid);
        check(stats.sceneCutFallback && mid == bright, "scene cut t>=0.5 holds frame B");
    }

    // 5. All 5 adaptive scales & odd dimensions (AUD-01 / AUD-02)
    {
        for (float s : AdaptiveResolutionControl::kScales) {
            for (auto [w, h] : std::vector<std::pair<uint32_t,uint32_t>>{{1922,1112},{1921,1111},{961,555},{1280,720}}) {
                uint32_t pw = 0, ph = 0;
                AdaptiveResolutionControl::alignedDimensions(w, h, s, pw, ph);
                check(pw >= 16 && ph >= 16 && pw <= w && ph <= h, "aligned dims in bounds");
                if (s < 0.999f) check((pw % 2u) == 0u && (ph % 2u) == 0u, "scaled dims are even");
                const uint32_t maxHalfW = std::max(1u, w / 2u);
                const uint32_t maxHalfH = std::max(1u, h / 2u);
                const uint32_t procHalfW = std::max(1u, pw / 2u);
                const uint32_t procHalfH = std::max(1u, ph / 2u);
                const uint32_t allocTiles = ((maxHalfW + 15) / 16) * ((maxHalfH + 15) / 16);
                const uint32_t reqTiles = ((procHalfW + 15) / 16) * ((procHalfH + 15) / 16);
                check(reqTiles <= allocTiles, "AUD-01 tile count always <= full-res allocation");
            }
        }
    }

    // 6. QW-04: invalid GPU timestamps and sustained deadline misses must NOT deadlock Compat fallback
    {
        AdaptiveResolutionControl ar;
        BackendRecovery rec;
        rec.missesToFallback = 3;
        rec.minQwDwellUs = 0;
        unsigned deferred = 0;
        constexpr unsigned kMaxDeferred = 6;
        int64_t t = 1000000;
        bool fellBackInvalidTs = false;
        for (int i = 0; i < 10; ++i) {
            t += 16667;
            const double gpuMs = 0.0; // invalid timestamp!
            const bool stepped = ar.observe(gpuMs, 8.0, 9.0, 6.0, false, t, false);
            bool defer = false;
            if (stepped) { defer = true; deferred = 0; }
            else if (gpuMs > 0.0 && ar.canStepDown() && deferred < kMaxDeferred) { ++deferred; defer = true; }
            if (!defer && rec.retire(true, t, false, "qw_deadlines_invalid_timestamp")) {
                fellBackInvalidTs = true;
                break;
            }
        }
        check(fellBackInvalidTs && rec.fallback, "QW-04 invalid GPU timestamp must fall back cleanly");
    }

    // 7. QW-R5: cheap reused synthesis phases must NOT trigger premature adaptive scale step-up
    {
        AdaptiveResolutionControl ar;
        ar.tier = 2; // 0.75x
        int64_t t = 5000000;
        for (unsigned i = 0; i < 60; ++i) {
            t += 16667;
            // Reused synthesis phases are very cheap (0.4ms)
            ar.observe(0.4, 0.2, 0.8, 8.0, true, t, true);
        }
        check(ar.tier == 2 && ar.cool == 0, "QW-R5 reused phases must not inflate recovery cool counter");
        check(ar.reusedObservations == 60 && ar.prepObservations == 0, "QW-R5 counters separated");
        // Expensive motion-prep jobs with real headroom DO recover
        for (unsigned i = 0; i < AdaptiveResolutionControl::kCoolToStepUp; ++i) {
            t += 60000;
            ar.observe(1.2, 0.5, 2.0, 8.0, true, t, false);
        }
        check(ar.tier == 1, "QW-R5 sustained healthy prep jobs recover resolution");
    }

    // 8. QW-07: InputCache multi-phase reuse + stale pair / epoch rejection
    {
        InputCache cache;
        cache.publishPair(0, 10, false, 1, 11, false, 7);
        check(cache.hitPair(10, 11, 7), "exact pair (10,11) epoch 7 hits");
        check(!cache.hitPair(10, 11, 8), "wrong epoch rejected");
        check(!cache.hitPair(10, 12, 7), "different B misses");
        unsigned sA = 9, sB = 9;
        check(cache.slotOf(10, 7, sA) && cache.slotOf(11, 7, sB) && sA == 0 && sB == 1, "correct slot mapping");
        // Next sequential pair (11, 12): A=11 hits slot 1, B=12 misses
        check(cache.hitSlot(1, 11, 7), "consecutive pair A hits slot 1");
        check(!cache.hitPair(11, 12, 7), "new pair misses full pair cache");
        Keys kBoth(true, false, true);
        check(kBoth.acquire[0] == 0 && kBoth.acquire[1] == 0 && kBoth.acquire[2] == 0 && kBoth.release[2] == 1,
              "both-cached Keys acquires A/B/out on key 0 and releases out on key 1");
    }

    // 9. QW-08: bounded 5% jitter tolerance in phase count (48 FPS @ 144 Hz = 20800 us -> 2 extra phases)
    {
        const int64_t display144 = period(144); // 6944 us
        const int64_t jitteredSpan = 20800;     // 32 us shy of 3 * 6944 = 20832 us
        const int64_t tol = std::max<int64_t>(1, display144 / 20);
        const unsigned wholeOld = unsigned(jitteredSpan / display144);
        const unsigned wholeNew = unsigned((jitteredSpan + tol) / display144);
        check(wholeOld == 2 && wholeNew == 3, "QW-08 tolerance prevents 3x->2x flap on 32us jitter");
    }

    std::cout << "\nalpha52_rev3_test: ALL Revision 3 suites passed!" << std::endl;
    return 0;
}
