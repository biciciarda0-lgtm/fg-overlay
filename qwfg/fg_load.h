// SPDX-License-Identifier: MIT
#pragma once
#include <cmath>
#include <cstdint>
namespace qwfg {
enum class Scale { native, half, balanced, adaptive };
// No new queue or timing policy. The controller operates on completed FG jobs.
// A deadline miss alone can be CPU/presenter pressure, hence require expensive
// Vulkan work for a downshift; use only measured costs, not assumed speedups.
struct LoadControl {
    bool half=false;
    unsigned hot=0,cool=0;
    bool observe(double gpu, double vulkan, double remaining, bool delivered) {
        if (!std::isfinite(gpu)||!std::isfinite(vulkan)||!std::isfinite(remaining)||
            gpu<=0||vulkan<=0||remaining<=0) { hot=cool=0; return false; }
        if(!half) {
            bool pressure=gpu>remaining*0.30 && (vulkan>remaining*0.70 || !delivered);
            hot=pressure?hot+1:0;
            if(hot<3) return false;
            half=true;hot=cool=0;return true;
        }
        // A recovery is a trial, not a promise. Require plenty of headroom
        // across consecutive completed jobs before risking the higher scale.
        bool headroom=delivered && vulkan<remaining*0.38 && gpu<remaining*0.16;
        cool=headroom?cool+1:0;
        if(cool<90) return false;
        half=false;hot=cool=0;return true;
    }
};
}
