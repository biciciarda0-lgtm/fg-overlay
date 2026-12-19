// SPDX-License-Identifier: MIT
#include "qw_version.h"
#include "qw_engine.h"
#include "dynamic_budget.h"
#include "gpu_scheduling.h"
#include "pacing.h"
#include "sync_engine.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace qw;

static void check(bool ok, const char* msg) {
    if (!ok) throw std::runtime_error(std::string("FAIL: ") + msg);
}

// ---------- Synthetic Motion & Occlusion Cost/Quality Model ----------
struct SynthScene {
    uint32_t w = 160;
    uint32_t h = 96;
    std::vector<float> a;
    std::vector<float> b;
    std::vector<float> midTruth; // ground-truth t=0.5 for PSNR/MAE
};

static float patternAt(float x, float y) {
    const float checker = std::sin(x * 0.25f) * std::cos(y * 0.25f);
    const float wave = 0.5f * std::sin((x + y) * 0.10f);
    return std::clamp(0.5f + 0.30f * checker + 0.15f * wave, 0.0f, 1.0f);
}

static SynthScene makeStaticScene(uint32_t w = 160, uint32_t h = 96) {
    SynthScene s{w, h, std::vector<float>(w * h), std::vector<float>(w * h), std::vector<float>(w * h)};
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x)
            s.a[y * w + x] = s.b[y * w + x] = s.midTruth[y * w + x] = patternAt(float(x), float(y));
    return s;
}

static SynthScene makeTranslationScene(float dx, float dy, uint32_t w = 160, uint32_t h = 96) {
    SynthScene s{w, h, std::vector<float>(w * h), std::vector<float>(w * h), std::vector<float>(w * h)};
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            s.a[y * w + x] = patternAt(float(x), float(y));
            s.midTruth[y * w + x] = patternAt(float(x) - 0.5f * dx, float(y) - 0.5f * dy);
            s.b[y * w + x] = patternAt(float(x) - dx, float(y) - dy);
        }
    }
    return s;
}

static SynthScene makeOcclusionScene(float fgDx, uint32_t w = 160, uint32_t h = 96) {
    SynthScene s{w, h, std::vector<float>(w * h), std::vector<float>(w * h), std::vector<float>(w * h)};
    auto render = [&](float t) {
        std::vector<float> img(w * h);
        const float cx = 56.0f + t * fgDx;
        const float cy = 48.0f;
        for (uint32_t y = 0; y < h; ++y) {
            for (uint32_t x = 0; x < w; ++x) {
                float v = 0.25f + 0.15f * std::sin(float(x) * 0.2f);
                // Moving foreground box occludes/disoccludes background
                if (float(x) >= cx - 18.0f && float(x) <= cx + 18.0f &&
                    float(y) >= cy - 16.0f && float(y) <= cy + 16.0f) {
                    v = 0.85f * patternAt(float(x) - t * fgDx, float(y));
                }
                img[y * w + x] = v;
            }
        }
        return img;
    };
    s.a = render(0.0f);
    s.midTruth = render(0.5f);
    s.b = render(1.0f);
    return s;
}

static float sampleBilin(const std::vector<float>& img, uint32_t w, uint32_t h, float x, float y) {
    x = std::clamp(x, 0.0f, float(w - 1));
    y = std::clamp(y, 0.0f, float(h - 1));
    const uint32_t x0 = uint32_t(x), y0 = uint32_t(y);
    const uint32_t x1 = std::min(w - 1, x0 + 1), y1 = std::min(h - 1, y0 + 1);
    const float fx = x - float(x0), fy = y - float(y0);
    const float top = img[y0 * w + x0] * (1.0f - fx) + img[y0 * w + x1] * fx;
    const float bot = img[y1 * w + x0] * (1.0f - fx) + img[y1 * w + x1] * fx;
    return top * (1.0f - fy) + bot * fy;
}

static std::vector<float> downsample2(const std::vector<float>& src, uint32_t w, uint32_t h, uint32_t& ow, uint32_t& oh) {
    ow = std::max(1u, w / 2);
    oh = std::max(1u, h / 2);
    std::vector<float> dst(ow * oh);
    for (uint32_t y = 0; y < oh; ++y)
        for (uint32_t x = 0; x < ow; ++x)
            dst[y * ow + x] = 0.25f * (src[(2 * y) * w + (2 * x)] + src[(2 * y) * w + (2 * x + 1)] +
                                       src[(2 * y + 1) * w + (2 * x)] + src[(2 * y + 1) * w + (2 * x + 1)]);
    return dst;
}

static float sad3x3(const std::vector<float>& a, const std::vector<float>& b,
                    uint32_t w, uint32_t h, int x, int y, int dx, int dy) {
    float e = 0.0f;
    for (int j = -1; j <= 1; ++j) {
        for (int i = -1; i <= 1; ++i) {
            const int ax = std::clamp(x + i, 0, int(w) - 1);
            const int ay = std::clamp(y + j, 0, int(h) - 1);
            const int bx = std::clamp(x + i + dx, 0, int(w) - 1);
            const int by = std::clamp(y + j + dy, 0, int(h) - 1);
            e += std::abs(a[ay * w + ax] - b[by * w + bx]);
        }
    }
    return e + 0.0006f * float(dx * dx + dy * dy);
}

struct EvalStats {
    double l1EqCandidatesPerPixel = 0.0;
    double staticSkipPct = 0.0;
    double mae = 0.0;
    double psnrDb = 0.0;
};

static EvalStats runEngineModel(const SynthScene& scene, int variant) {
    // variant: 0 = Alpha 5.1 (L1 r=4 exhaustive)
    //          1 = Alpha 5.2 Rev4 (L3->L2->L1 with rLocal=3 + r=2 seed)
    //          2 = Alpha 5.3 (L3->L2->L1 with static early-out + adaptive r=1/r=2 seed)
    uint32_t w1, h1, w2, h2, w3, h3;
    auto a1 = downsample2(scene.a, scene.w, scene.h, w1, h1);
    auto b1 = downsample2(scene.b, scene.w, scene.h, w1, h1);
    auto a2 = downsample2(a1, w1, h1, w2, h2);
    auto b2 = downsample2(b1, w1, h1, w2, h2);
    auto a3 = downsample2(a2, w2, h2, w3, h3);
    auto b3 = downsample2(b2, w2, h2, w3, h3);

    uint64_t cands = 0;
    uint64_t staticSkipped = 0;
    uint64_t totalL1Px = uint64_t(w1) * h1;

    std::vector<std::pair<int, int>> f3(w3 * h3, {0, 0}), f2(w2 * h2, {0, 0}), f1(w1 * h1, {0, 0});

    if (variant == 0) {
        // Alpha 5.1: exhaustive L1 r=4
        for (uint32_t y = 0; y < h1; ++y) {
            for (uint32_t x = 0; x < w1; ++x) {
                float best = 1e9f; int bx = 0, by = 0;
                for (int dy = -4; dy <= 4; ++dy)
                    for (int dx = -4; dx <= 4; ++dx) {
                        ++cands;
                        float e = sad3x3(a1, b1, w1, h1, int(x), int(y), dx, dy);
                        if (e < best) { best = e; bx = dx; by = dy; }
                    }
                f1[y * w1 + x] = {bx, by};
            }
        }
    } else {
        const float kStatic = 0.012f;
        const float kStrong = 0.060f;
        // L3 exhaustive r=4
        for (uint32_t y = 0; y < h3; ++y) {
            for (uint32_t x = 0; x < w3; ++x) {
                float z = sad3x3(a3, b3, w3, h3, int(x), int(y), 0, 0);
                ++cands;
                if (variant == 2 && z < kStatic) { f3[y * w3 + x] = {0, 0}; continue; }
                float best = z; int bx = 0, by = 0;
                for (int dy = -4; dy <= 4; ++dy)
                    for (int dx = -4; dx <= 4; ++dx) {
                        if (dx == 0 && dy == 0) continue;
                        ++cands;
                        float e = sad3x3(a3, b3, w3, h3, int(x), int(y), dx, dy);
                        if (e < best) { best = e; bx = dx; by = dy; }
                    }
                f3[y * w3 + x] = {bx, by};
            }
        }
        auto runSeeded = [&](const std::vector<float>& ca, const std::vector<float>& cb,
                             uint32_t cw, uint32_t ch,
                             const std::vector<std::pair<int, int>>& coarse, uint32_t pw, uint32_t ph,
                             std::vector<std::pair<int, int>>& out, bool isL1) {
            for (uint32_t y = 0; y < ch; ++y) {
                for (uint32_t x = 0; x < cw; ++x) {
                    const auto c = coarse[(std::min(ph - 1, y / 2)) * pw + std::min(pw - 1, x / 2)];
                    const int sx = c.first * 2, sy = c.second * 2;
                    float z = sad3x3(ca, cb, cw, ch, int(x), int(y), 0, 0);
                    ++cands;
                    if (variant == 1) {
                        // Alpha 5.2 Rev4: unconditional rLocal=3 (7x7) + seed r=2 (5x5)
                        float best = z; int bx = 0, by = 0;
                        for (int dy = -3; dy <= 3; ++dy)
                            for (int dx = -3; dx <= 3; ++dx) {
                                if (dx == 0 && dy == 0) continue;
                                ++cands;
                                float e = sad3x3(ca, cb, cw, ch, int(x), int(y), dx, dy);
                                if (e < best) { best = e; bx = dx; by = dy; }
                            }
                        for (int dy = -2; dy <= 2; ++dy)
                            for (int dx = -2; dx <= 2; ++dx) {
                                int tx = sx + dx, ty = sy + dy;
                                if (std::abs(tx) <= 3 && std::abs(ty) <= 3) continue;
                                ++cands;
                                float e = sad3x3(ca, cb, cw, ch, int(x), int(y), tx, ty);
                                if (e < best) { best = e; bx = tx; by = ty; }
                            }
                        out[y * cw + x] = {bx, by};
                    } else {
                        // Alpha 5.3 Rev 2: static early-out + direct seed + confidence-gated safe fallback
                        const float kConfident = 0.030f;
                        if (z < kStatic && std::abs(sx) <= 1 && std::abs(sy) <= 1) {
                            if (isL1) ++staticSkipped;
                            out[y * cw + x] = {0, 0};
                            continue;
                        }
                        float best = z; int bx = 0, by = 0;
                        if (sx != 0 || sy != 0) {
                            ++cands;
                            float es = sad3x3(ca, cb, cw, ch, int(x), int(y), sx, sy);
                            if (es < best) { best = es; bx = sx; by = sy; }
                        }
                        if (best < kConfident) {
                            int cx = bx, cy = by;
                            for (int dy = -1; dy <= 1; ++dy)
                                for (int dx = -1; dx <= 1; ++dx) {
                                    if (dx == 0 && dy == 0) continue;
                                    int tx = cx + dx, ty = cy + dy;
                                    if (tx == 0 && ty == 0) continue;
                                    ++cands;
                                    float e = sad3x3(ca, cb, cw, ch, int(x), int(y), tx, ty);
                                    if (e < best) { best = e; bx = tx; by = ty; }
                                }
                        } else {
                            // Low-confidence safe fallback: shared-memory [-3..+3] + seed r=2
                            for (int dy = -3; dy <= 3; ++dy)
                                for (int dx = -3; dx <= 3; ++dx) {
                                    if (dx == 0 && dy == 0) continue;
                                    ++cands;
                                    float ez = sad3x3(ca, cb, cw, ch, int(x), int(y), dx, dy);
                                    if (ez < best) { best = ez; bx = dx; by = dy; }
                                }
                            for (int dy = -2; dy <= 2; ++dy)
                                for (int dx = -2; dx <= 2; ++dx) {
                                    int tx = sx + dx, ty = sy + dy;
                                    if (std::abs(tx) <= 3 && std::abs(ty) <= 3) continue;
                                    ++cands;
                                    float e = sad3x3(ca, cb, cw, ch, int(x), int(y), tx, ty);
                                    if (e < best) { best = e; bx = tx; by = ty; }
                                }
                        }
                        out[y * cw + x] = {bx, by};
                    }
                }
            }
        };
        runSeeded(a2, b2, w2, h2, f3, w3, h3, f2, false);
        runSeeded(a1, b1, w1, h1, f2, w2, h2, f1, true);
    }

    // Synthesize midpoint t=0.5 using forward flow and compute MAE / PSNR
    double sumAbs = 0.0, sumSq = 0.0;
    for (uint32_t y = 0; y < scene.h; ++y) {
        for (uint32_t x = 0; x < scene.w; ++x) {
            const auto fv = f1[std::min(h1 - 1, y / 2) * w1 + std::min(w1 - 1, x / 2)];
            const float fx = float(fv.first) * 2.0f;
            const float fy = float(fv.second) * 2.0f;
            const float va = sampleBilin(scene.a, scene.w, scene.h, float(x) - 0.5f * fx, float(y) - 0.5f * fy);
            const float vb = sampleBilin(scene.b, scene.w, scene.h, float(x) + 0.5f * fx, float(y) + 0.5f * fy);
            const float pred = 0.5f * (va + vb);
            const double diff = std::abs(double(pred) - double(scene.midTruth[y * scene.w + x]));
            sumAbs += diff;
            sumSq += diff * diff;
        }
    }
    const double n = double(scene.w) * double(scene.h);
    const double mse = sumSq / n;
    EvalStats st{};
    st.l1EqCandidatesPerPixel = double(cands) / double(totalL1Px);
    st.staticSkipPct = 100.0 * double(staticSkipped) / double(totalL1Px);
    st.mae = sumAbs / n;
    st.psnrDb = mse > 1e-12 ? (10.0 * std::log10(1.0 / mse)) : 99.9;
    return st;
}

int main() {
    std::cout << "=== " << QWFG_VERSION_STR << " Verification Suite ===\n";
    check(std::string(QWFG_VERSION_STR).find("Alpha 5.3") != std::string::npos, "version identifies Alpha 5.3");

    // 1. 10-120 FPS Timing Recovery (adaptiveMaxSpan = 120ms)
    {
        check(adaptiveMaxSpan == 120000, "adaptiveMaxSpan lifted to 120000 us");
        check(maxAge(period(60)) == 50000, "maxAge stale-frame limit kept separate at 50000 us floor");
        for (double fps : {10.0, 11.4, 20.0, 21.6, 30.0, 60.0, 87.5, 120.0}) {
            const Us span = static_cast<Us>(std::llround(1000000.0 / fps));
            Source s(144, true, true);
            s.uncapped = true;
            Plan p(72, 144, true, true, false, false, false, false, true, true, true, true);
            p.alpha50 = true;
            p.priority40 = true;
            p.stability41 = true;
            p.requestedMultiplier = MultiplierMode::dynamic2x;
            p.displayPeriod = period(144);
            Us t = 1000000;
            unsigned gen = 0, slowSkips = 0;
            for (int i = 0; i < 40; ++i, t += span) {
                if (s.accept(t, t) != Source::Take::frame) continue;
                auto ad = p.take({s.serial, t, t, s.trusted}, t, true);
                if (p.skip == Skip::sourceSlow) ++slowSkips;
                if (ad == Admission::generate) {
                    ++gen;
                    check(p.midDue <= p.realDue, "chronological order mid <= real");
                    p.result(Kind::mid, Draw::ok, p.midDue);
                    p.result(Kind::real, Draw::ok, p.realDue);
                } else if (p.pending.id) {
                    p.result(Kind::real, Draw::ok, p.realDue);
                }
            }
            std::cout << "  timing fps=" << std::setw(5) << fps
                      << " span_ms=" << std::setw(5) << (span / 1000.0)
                      << " gen=" << gen << "/39 slow_skips=" << slowSkips << " last_skip=" << int(p.skip) << std::endl;
            if (fps <= 70.0) {
                check(slowSkips == 0, "no sourceSlow skips across 10-60 FPS");
                check(gen >= 30, "active frame generation across 10-60 FPS");
            } else if (fps < 135.0) {
                check(slowSkips == 0, "no sourceSlow skips at fractional high FPS");
                check(gen > 0, "fractional spare display-slot generation active above 72 FPS");
            }
        }
        // Real stall (> 120ms) must still be rejected cleanly.
        Source s(144, true, true); s.uncapped = true;
        check(s.accept(1000000, 1000000) == Source::Take::frame, "seed frame accepted");
        check(s.accept(1150000, 1150000) == Source::Take::frame && s.jumped, "150ms stall marked jumped");
        std::cout << "[PASS] 10-120 FPS timing & stall separation\n";
    }

    // 2. Low-latency Real Frame Hold (30 FPS X2)
    {
        Plan p(60, 144, true, true, false, false, false, false, true, true, true, true);
        p.alpha50 = true;
        p.requestedMultiplier = MultiplierMode::dynamic2x;
        p.displayPeriod = period(144);
        const Us span = 33333;
        Us t = 2000000;
        check(p.take({1, t, t, true}, t, true) == Admission::seed, "seed");
        p.result(Kind::real, Draw::ok, t + 500);
        t += span;
        auto ad = p.take({2, t, t, true}, t, true);
        check(ad == Admission::generate, "30fps X2 generates");
        const Us holdUs = p.realDue - t;
        check(holdUs < 20000, "real frame hold bounded below 20ms at 30fps X2");
        check(p.midDue < p.realDue, "midpoint strictly precedes real");
        std::cout << "  30fps X2 real_hold_ms=" << (holdUs / 1000.0) << " (vs ~29ms uncapped)\n";
        std::cout << "[PASS] Low-latency real frame hold\n";
    }

    // 3. Fixed Pixel-Budget Motion Estimation
    {
        uint32_t pw = 0, ph = 0;
        const uint32_t kBudget = 960u * 540u; // 518,400 px
        for (const auto& [ow, oh] : std::vector<std::pair<uint32_t, uint32_t>>{
                {1920u, 1080u}, {1922u, 1112u}, {2560u, 1440u}, {3840u, 2160u}}) {
            AdaptiveResolutionControl::fixedBudgetDimensions(ow, oh, kBudget, pw, ph);
            const uint64_t px = uint64_t(pw) * uint64_t(ph);
            const double srcAsp = double(ow) / double(oh);
            const double dstAsp = double(pw) / double(ph);
            const double aspErrPct = 100.0 * std::abs(dstAsp - srcAsp) / srcAsp;
            const uint32_t p8w = std::max(1u, pw / 8u), p8h = std::max(1u, ph / 8u);
            check(px <= kBudget, "fixed pixel budget MUST NOT exceed 518,400 px");
            check((pw % 2u) == 0u && (ph % 2u) == 0u, "even alignment preserved");
            check(aspErrPct < 1.5, "aspect ratio preserved within 1.5%");
            check(p8w >= 2u && p8h >= 2u, "L3 pyramid bounds valid (>=2x2)");
            std::cout << "  budget " << ow << "x" << oh << " -> " << pw << "x" << ph
                      << " (" << px << " px, asp_err=" << std::fixed << std::setprecision(2)
                      << aspErrPct << "%, L3=" << p8w << "x" << p8h << ")" << std::endl;
        }
        AdaptiveResolutionControl::fixedBudgetDimensions(960, 540, 960 * 540, pw, ph);
        check(pw == 960 && ph == 540, "960x540 stays 1.00x");
        std::cout << "[PASS] Fixed pixel-budget dimensions\n";
    }

    // 4. Separated GPU Compute vs Queue Contention in AdaptiveResolutionControl
    {
        AdaptiveResolutionControl arc;
        Us t = 1000000;
        // High queue contention (fenceMs=4.5ms) with cheap GPU compute (0.8ms) in 6.9ms budget
        for (int i = 0; i < 20; ++i, t += 16667) {
            bool changed = arc.observe(0.8, 4.5, 4.9, 6.9, true, t, false);
            check(!changed, "queue contention alone must NOT collapse QW resolution");
        }
        check(arc.tier == 0 && arc.currentScale() == 1.00f, "QW stays at 1.00x under pure queue contention");
        // Now inject genuine heavy GPU compute (3.6ms in 6.9ms budget)
        t += 2100000;
        bool steppedDown = false;
        for (int i = 0; i < 16; ++i, t += 16667) {
            if (arc.observe(3.6, 3.8, 5.5, 6.9, true, t, false)) steppedDown = true;
        }
        check(steppedDown && arc.tier == 1, "heavy GPU compute steps down cleanly");
        std::cout << "[PASS] Separated GPU compute vs queue contention\n";
    }

    // 5. Cost-Aware BackendRecovery::probe (prevents Test #6 thrash)
    {
        BackendRecovery rec;
        rec.missesToFallback = 3;
        rec.recordQwCost(1840, 800, 6800); // QW cost = 1.84 ms GPU
        Us t = 1000000;
        check(!rec.retire(true, t, false), "miss 1");
        check(!rec.retire(true, t + 16000, false), "miss 2");
        check(rec.retire(true, t + 32000, false, "qw_queue_contention"), "miss 3 -> fallback");
        for (unsigned i = 0; i < 30; ++i) rec.retire(false, t + 50000 + i * 16000);
        // Budget = 2.4ms -> QW 1.84ms * 1.15 = 2.11ms > 1.68ms (70%) -> must block probe!
        check(!rec.probe(0, t + 6000000, 2400), "cost-aware probe blocks thrash into overloaded QW");
        check(rec.blockedProbeCount == 1, "blockedProbeCount incremented");
        // Budget expands to 16ms (30-60 FPS headroom) -> probe allowed!
        check(rec.probe(0, t + 12000000, 16000), "cost-aware probe allows return when budget fits");
        std::cout << "[PASS] Cost-aware BackendRecovery::probe\n";
    }

    // 6. Non-blocking CommandSlotRing<3>
    {
        CommandSlotRing<3> ring;
        size_t s0, s1, s2, s3;
        check(ring.acquire(s0, 1, 1, 100), "slot 0");
        check(ring.acquire(s1, 2, 1, 200), "slot 1");
        check(ring.acquire(s2, 3, 1, 300), "slot 2");
        check(!ring.acquire(s3, 4, 1, 400), "full ring blocks early reuse");
        check(ring.reuseBlockedCount == 1, "reuseBlockedCount tracked");
        size_t ret = ring.retireReady(500, [&](size_t idx) { return idx == s0; });
        check(ret == 1 && ring.inFlightCount() == 2, "non-blocking retirement of slot 0");
        check(ring.acquire(s3, 4, 1, 600) && s3 == s0, "reuses retired slot safely");
        ring.quarantine(s1);
        check(ring.quarantinedCount == 1, "quarantine tracked");
        std::cout << "[PASS] Non-blocking CommandSlotRing<3>\n";
    }

    // 7. Synthetic Motion & Occlusion Benchmark: Alpha 5.1 vs 5.2 Rev4 vs 5.3
    std::cout << "\n=== Synthetic Motion & Occlusion Comparison (L1-eq candidates/px | skip% | MAE | PSNR) ===\n";
    const std::vector<std::pair<std::string, SynthScene>> scenes = {
        {"Static", makeStaticScene()},
        {"Translate(4,2)", makeTranslationScene(4.0f, 2.0f)},
        {"FastPan(12,0)", makeTranslationScene(12.0f, 0.0f)},
        {"Occlusion(fg=10)", makeOcclusionScene(10.0f)},
    };
    const char* vNames[3] = {"A5.1", "A5.2r4", "A5.3"};
    for (const auto& [name, sc] : scenes) {
        std::cout << "  [" << name << "]\n";
        for (int v = 0; v < 3; ++v) {
            const auto st = runEngineModel(sc, v);
            std::cout << "    " << std::setw(6) << vNames[v]
                      << " cands=" << std::fixed << std::setprecision(2) << std::setw(6) << st.l1EqCandidatesPerPixel
                      << " static_skip=" << std::setprecision(1) << std::setw(5) << st.staticSkipPct << "%"
                      << " MAE=" << std::setprecision(4) << st.mae
                      << " PSNR=" << std::setprecision(2) << st.psnrDb << " dB\n";
            if (v == 2 && name == "Static") {
                check(st.l1EqCandidatesPerPixel < 10.0, "Alpha 5.3 static scene must skip heavily");
                check(st.psnrDb > 40.0, "Alpha 5.3 static PSNR > 40 dB");
            }
            if (v == 2 && name == "Translate(4,2)") {
                check(st.psnrDb >= 32.0, "Alpha 5.3 Rev2 Translate(4,2) PSNR >= 32 dB");
            }
            if (v == 2 && name == "FastPan(12,0)") {
                check(st.psnrDb >= 21.0, "Alpha 5.3 Rev2 FastPan(12,0) PSNR >= 21 dB");
            }
        }
    }

    std::cout << "\nalpha53_test: ALL Alpha 5.3 suites passed!\n";
    return 0;
}
