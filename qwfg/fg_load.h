// SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
namespace qwfg {
enum class Scale { native, half, balanced, adaptive };
// Hysteresis over real completed jobs, including drained jobs. GPU work
// and fence time overlap; never add them. Downshift when reducing work
// could improve headroom, even when host fence waiting dominates.
struct LoadControl {
    bool half=false;
    unsigned hot=0,cool=0;
    uint32_t misses=0,tightJobs=0;
    const char* reason="none";
    bool observe(double gpu,double fence,double request,double budget,bool delivered) {
        reason="none";
        if(!std::isfinite(gpu)||!std::isfinite(fence)||!std::isfinite(request)||
           !std::isfinite(budget)||gpu<=0||fence<0||request<=0||budget<=0){
            misses=(misses<<1)&0xffff; tightJobs=(tightJobs<<1)&0xffff; hot=0;cool=0;return false;
        }
        if(!half){
            // Repeated missed deadlines with a GPU-side wait, or sustained
            // low headroom. No downshift for misses confined to capture/CPU.
            const bool gpuPressure=fence>=budget*.50 || gpu>=budget*.30;
            const bool missed=!delivered&&gpuPressure;
            const bool tight=request>=budget*.75&&gpuPressure;
            misses=((misses<<1)|unsigned(missed))&0xffff;
            tightJobs=((tightJobs<<1)|unsigned(tight))&0xffff;
            hot=std::popcount(tightJobs);
            if(std::popcount(misses)<2&&hot<6)return false;
            reason=missed?"deadline_fence_pressure":"sustained_gpu_pressure";
            half=true;hot=cool=0;misses=tightJobs=0;return true;
        }
        // Do not oscillate after switching. Return only after 90 consecutive
        // on-time jobs with ample end-to-end and GPU headroom.
        const bool headroom=delivered&&request<budget*.45&&fence<budget*.30&&gpu<budget*.18;
        cool=headroom?cool+1:0;
        if(cool<90)return false;
        reason="sustained_recovery";half=false;hot=cool=0;misses=tightJobs=0;return true;
    }
};
}
