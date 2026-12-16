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
    uint32_t sustained=0;
    int64_t lastCompletion=0;
    const char* reason="none";
    // Alpha 2.8. Count deadline misses independently of publication.
    // Replacement/focus cancellations before the deadline are inconclusive.
    // Use ratios so that a change of source cadence also changes headroom.
    bool observeDynamic(double gpu,double fence,double request,double budget,bool delivered,int64_t endUs,bool pipeline29=false,bool stability41=false){
        reason="none";
        if(!lastCompletion||endUs<=lastCompletion||endUs-lastCompletion>1500000){
            misses=tightJobs=sustained=hot=cool=0;
        }
        lastCompletion=endUs;
        const bool valid=std::isfinite(gpu)&&gpu>0&&std::isfinite(fence)&&fence>=0&&
                         std::isfinite(request)&&request>0&&std::isfinite(budget)&&budget>0;
        const bool late=valid&&request>=budget;
        const bool pressure=valid&&(gpu>=budget*.30||fence>=budget*.50);
        if(!valid||(!delivered&&!late))return false;
        auto push=[](uint32_t& window,bool hit){window=((window<<1)|unsigned(hit))&0xffff;};
        push(misses,late&&pressure);
        push(tightJobs,delivered&&pressure&&request>=budget*.75);
        push(sustained,delivered&&pressure&&request>=budget*.60);
        hot=std::popcount(tightJobs);
        if(!half){
            if(!pressure)return false;
            if(std::popcount(misses)>=2)reason="gpu_deadlines";
            else if(hot>=6)reason="tight_gpu_budget";
            else if(std::popcount(sustained)>=12)reason="sustained_gpu_load";
            else return false;
        }else{
            // Balanced processes ~2.25 times the pixels of Half. Require
            // headroom at that ratio. An isolated moderate job costs some
            // progress, while an overrun resets recovery completely.
            if(stability41){
                // Queue delay is already included in request. Charge only extra shader work
                // for moving from Half to Balanced; require sustained safe headroom.
                if(late||request+gpu*1.25>=budget*.65||gpu>=budget*.20)cool=0;
                else if(delivered&&request+gpu*1.25<budget*.55)++cool;
                else cool-=std::min(4u,cool);
            }else if(late||pressure||request>=budget*.60)cool=0;
            else if(pipeline29 ? (request+gpu*1.25<budget*.55&&fence<budget*.35&&gpu<budget*.18) :
                    (request<budget*.45&&fence<budget*.30&&gpu<budget*.18))++cool;
            else cool-=std::min(4u,cool);
            if(cool<90)return false;
            reason="recovered_headroom";
        }
        half=!half;misses=tightJobs=sustained=hot=cool=0;
        return true;
    }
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
