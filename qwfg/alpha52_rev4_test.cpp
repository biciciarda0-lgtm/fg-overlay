// SPDX-License-Identifier: MIT
#include "pacing.h"
#include "qw_engine.h"
#include "qw_version.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace qw;

static void check(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}

// Simulates the exact interop.inl launch/cancel/finish InputCache state machine
// for GPT-01 verification, modeling actual pixel contents inside shared slots[2]
// independently of logical frame IDs.
struct SharedSlotModel {
    Id actualContent[2]{0, 0};
    InputCache cache{};
    Id epoch = 1;
    unsigned copiesIssued = 0;

    void resetForEpoch(Id newEpoch) {
        epoch = newEpoch;
        cache = {};
    }

    struct Tx {
        unsigned slotA = 0, slotB = 1;
        bool sharedAValid = false, sharedBValid = false;
        bool cachedA = false, cachedB = false;
        Id idA = 0, idB = 0;
        Id epoch = 0;
    };

    Tx runJob(Id idA, Id idB, bool useQwEngine, bool hasPrivateScaledA, bool canceledBeforeSubmit, bool canceledBeforeCopy) {
        Tx tx{};
        tx.idA = idA;
        tx.idB = idB;
        tx.epoch = epoch;
        unsigned slotA = cache.front;
        unsigned slotB = cache.front ^ 1;
        bool exactPairCached = false;
        if (cache.hitPair(idA, idB, epoch)) {
            cache.slotOf(idA, epoch, slotA);
            cache.slotOf(idB, epoch, slotB);
            exactPairCached = (slotA != slotB);
        }
        const bool privateA = !useQwEngine && hasPrivateScaledA;
        const bool sharedHitA = exactPairCached || cache.hitSlot(slotA, idA, epoch);
        const bool cachedA = exactPairCached || privateA || sharedHitA;
        const bool cachedB = exactPairCached;
        const bool sharedAValid = exactPairCached || sharedHitA || !cachedA;
        const bool sharedBValid = true;

        tx.slotA = slotA;
        tx.slotB = slotB;
        tx.cachedA = cachedA;
        tx.cachedB = cachedB;
        tx.sharedAValid = sharedAValid;
        tx.sharedBValid = sharedBValid;

        // If canceled before copy, nothing is written and nothing is published.
        if (canceledBeforeCopy) return tx;

        // Simulate D3D CopyResource into shared input slots only when not cached.
        if (!cachedB) {
            if (!cachedA) { actualContent[slotA] = idA; ++copiesIssued; }
            actualContent[slotB] = idB;
            ++copiesIssued;
        }

        // Verify invariant: whenever cache claims a slot holds a frame, actual GPU texture matches!
        auto assertNoFalseHit = [&]() {
            for (unsigned s = 0; s < 2; ++s) {
                if (cache.slotId[s] != 0) {
                    check(actualContent[s] == cache.slotId[s], "GPT-01 false cache hit detected!");
                }
            }
        };

        if (canceledBeforeSubmit) {
            cache.publishPair(slotA, idA, sharedHitA ? cache.slotCanceled[slotA] : true,
                              slotB, idB, true, epoch, sharedAValid, sharedBValid);
            assertNoFalseHit();
            return tx;
        }

        // Before executing on Vulkan, if we read from shared slot, actual content MUST match.
        if (!privateA) check(actualContent[slotA] == idA, "GPT-01 stale shared A read on launch!");
        check(actualContent[slotB] == idB, "GPT-01 stale shared B read on launch!");

        cache.publishPair(slotA, idA, false, slotB, idB, false, epoch, sharedAValid, sharedBValid);
        assertNoFalseHit();
        return tx;
    }
};

int main() {
    std::cout << "=== " << QWFG_VERSION_STR << " Stabilization Suite ===" << std::endl;
    check(std::string(QWFG_VERSION_STR).find("Alpha 5.") != std::string::npos, "version string must identify Alpha 5.x");

    // 1. GPT-01: Exact Compat private-scaled-A -> QW Engine shared-texture transition
    {
        SharedSlotModel m;
        // Pair (1, 2) on QW Engine populates slot 0 = 1, slot 1 = 2 (2 copies).
        m.runJob(1, 2, true, false, false, false);
        check(m.copiesIssued == 2, "initial pair copies 2 frames");

        // Switch to Compat for pair (10, 11) where 10 is in a PRIVATE scaled texture (NOT copied to shared slot 1!).
        auto txCompat = m.runJob(10, 11, false, true, false, false);
        check(!txCompat.sharedAValid && txCompat.sharedBValid, "GPT-01 privateA must NOT mark shared slot A valid");
        check(m.actualContent[txCompat.slotA] != 10, "shared slot A was untouched");
        check(m.cache.slotId[txCompat.slotA] != 10, "GPT-01 cache must NOT claim shared slot A holds frame 10");

        // Now switch BACK to QW Engine for (10, 11): MUST NOT get a false cache hit on A=10!
        m.copiesIssued = 0;
        auto txQw = m.runJob(10, 11, true, false, false, false);
        check(!txQw.cachedA && txQw.cachedB == false, "QW must re-copy missing shared A=10");
        check(m.copiesIssued >= 1 && m.actualContent[txQw.slotA] == 10 && m.actualContent[txQw.slotB] == 11,
              "QW sees real frame 10 and 11 after Compat transition");
    }

    // 2. GPT-01: Cancel after privateA copy does NOT corrupt cache
    {
        SharedSlotModel m;
        m.runJob(1, 2, true, false, false, false);
        m.runJob(20, 21, false, true, true /*canceledBeforeSubmit*/, false);
        check(m.cache.slotId[m.cache.front ^ 1] != 20, "canceled privateA must not stamp slot A");
        m.runJob(20, 21, true, false, false, false);
    }

    // 3. GPT-01: Repeated phases of the SAME pair skip ALL redundant copies (0 copies on phase 2 & 3)
    {
        SharedSlotModel m;
        m.runJob(5, 6, true, false, false, false);
        check(m.copiesIssued == 2, "phase 1 copies A and B");
        m.copiesIssued = 0;
        auto p2 = m.runJob(5, 6, true, false, false, false);
        auto p3 = m.runJob(5, 6, true, false, false, false);
        check(p2.cachedA && p2.cachedB && p3.cachedA && p3.cachedB, "extra phases hit both A and B");
        check(m.copiesIssued == 0, "0 copies issued on repeated phases of same pair");

        // Consecutive pair (6, 7): A=6 hits, B=7 copies (exactly 1 copy!)
        auto next = m.runJob(6, 7, true, false, false, false);
        check(next.cachedA && !next.cachedB && m.copiesIssued == 1, "consecutive pair copies only B");
    }

    // 4. GPT-01: Epoch restart invalidates stale cache entries safely
    {
        SharedSlotModel m;
        m.runJob(30, 31, true, false, false, false);
        m.resetForEpoch(2);
        check(!m.cache.hitPair(30, 31, 2), "new epoch rejects old pair");
        m.copiesIssued = 0;
        m.runJob(30, 31, true, false, false, false);
        check(m.copiesIssued == 2, "new epoch re-copies cleanly");
    }

    // 5. GPT-01: Cancel BEFORE copy never alters cache metadata
    {
        SharedSlotModel m;
        m.runJob(40, 41, true, false, false, false);
        const Id s0 = m.cache.slotId[0], s1 = m.cache.slotId[1];
        m.copiesIssued = 0;
        m.runJob(41, 42, true, false, false, true /*canceledBeforeCopy*/);
        check(m.copiesIssued == 0 && m.cache.slotId[0] == s0 && m.cache.slotId[1] == s1,
              "cancel before copy leaves cache intact");
    }

    // 6. GPT-04: Explicit slot invalidation & bounds guard
    {
        InputCache c;
        c.publishSlot(0, 100, false, 3);
        c.publishSlot(1, 101, false, 3);
        check(c.hitPair(100, 101, 3), "pair cached");
        c.invalidateSlot(0);
        check(!c.hitPair(100, 101, 3) && c.hitSlot(1, 101, 3), "invalidateSlot clears only slot 0");
        c.publishSlot(99, 999, false, 3); // out-of-bounds ignored safely
        check(c.slotId[1] == 101, "out-of-bounds slot ignored");
    }

    // 7. GPT-03: Theoretical scene-cut-only fast path check (Camera Warp OFF)
    {
        QwEngineCpuReference ref;
        ref.cfg.experimentalCameraWarp = false;
        ref.resize(64, 48);
        std::vector<uint32_t> a(64 * 48, 0xFF101010u);
        std::vector<uint32_t> b(64 * 48, 0xFFEEEEEEu);
        check(ref.preparePair(1, 2, a, b, false), "scene cut prepare");
        check(ref.analysis.sceneCut && !ref.analysis.cameraWarpActive, "scene cut active while Camera Warp OFF");
        check(ref.analysis.globalMotionX == 0.0f && ref.analysis.globalMotionY == 0.0f, "zero stale camMotion");
        std::vector<uint32_t> out;
        auto s1 = ref.synthesize(0.33f, out);
        auto s2 = ref.synthesize(0.67f, out);
        check(s1.sceneCutFallback && s2.sceneCutFallback, "scene cut preserved across reused phases");
    }

    std::cout << "alpha52_rev4_test: ALL GPT-01..04 stabilization suites passed!" << std::endl;
    return 0;
}
