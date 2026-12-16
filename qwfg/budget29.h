// SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>

namespace qw {
// Microseconds. Partition one measured enqueue-to-finish interval. GPU
// timestamps overlap the submit-through-fence span. Treat its unmeasured part
// (queue delay, external ownership and host wake) as a residual, never as
// a second GPU charge. Without timestamps the whole span is unclassified.
struct RequestCost {
    using Time=int64_t;
    Time dispatch=0,compute=0,residual=0,host=0;
    bool measured=false;
    Time total()const{return dispatch+compute+residual+host;}
    static RequestCost split(Time duration,Time dispatch,Time completion,Time gpu){
        if(duration<=0)return {};
        dispatch=std::clamp<Time>(dispatch,0,duration);
        completion=std::clamp<Time>(completion,0,duration-dispatch);
        // The CPU and GPU clocks can disagree slightly. Never count a zero
        // span as measured, and bound tolerance both absolutely and relatively.
        const bool valid=completion>0&&gpu>0&&
            gpu-completion<=std::min<Time>(250,completion/8);
        const Time compute=valid?std::min(gpu,completion):0;
        return {dispatch,compute,completion-compute,duration-dispatch-completion,valid};
    }
};

struct Budget29 {
    using Time=int64_t;
    // Use complete samples instead of adding independently observed peaks.
    // Trim at most one high tail, and only after four observations.
    struct History {
        std::array<Time,6> values{};
        unsigned n=0,index=0;
        Time last=0;
        void add(Time value,Time at){
            if(!last||at<last||at-last>=1000000)n=index=0;
            last=at;values[index]=value;index=(index+1)%6;n=std::min(6u,n+1);
        }
        Time estimate(Time now)const{
            if(!n||now<last||now-last>=500000)return 0;
            auto sorted=values;
            std::sort(sorted.begin(),sorted.begin()+n);
            return sorted[n-1-(n>=4)];
        }
    } request,draw;
    // Preserve the correlation of GPU time with fence residual. The three
    // disjoint moving averages give a floor when one stage starts drifting.
    Time dispatch=0,completion=0,host=0;
    Time until=0;
    unsigned misses=0,gpuMisses=0,level=0;
    unsigned healthy=0,gpuTail=0;
    bool gpuOverload()const{return (gpuMisses&(gpuMisses-1))!=0;}
    void observe(RequestCost sample,Time budget,Time end,bool changedScale,bool published=true){
        if(changedScale){
            request={};healthy=gpuTail=0;misses=gpuMisses=level=0;until=dispatch=completion=host=0;return;
        }
        if(sample.total()<=0||sample.dispatch<0||sample.compute<0||sample.residual<0||sample.host<0||budget<=0||end<=request.last){healthy=0;return;}
        const bool cold=!request.last||end-request.last>=1000000;
        if(cold){gpuTail=0;misses=gpuMisses=level=0;until=0;}
        auto update=[&](Time& avg,Time value){
            // Limit a single observation's influence on the floor. Repeated
            // slow jobs will also raise the untrimmed second-largest value.
            avg=cold?value:(3*avg+std::min(value,avg*2+250))/4;
        };
        update(dispatch,sample.dispatch);
        update(completion,sample.compute+sample.residual);
        update(host,sample.host);
        const Time previous=request.last;
        request.add(sample.total(),end);
        const bool late=sample.total()>=budget;
        misses=((misses<<1)|unsigned(late))&15u;
        // Timestamped compute must itself consume most of the window
        // before attributing a miss to GPU load. Queue and wake delays
        // alone are insufficient evidence, even with a long fence wait.
        const bool gpuLate=late&&sample.measured&&sample.compute*4>=budget*3;
        gpuMisses=((gpuMisses<<1)|unsigned(gpuLate))&15u;
        // Only discount old non-compute spikes after two close, measured
        // successes. Keep six raw samples and the independent EWMA floor.
        gpuTail=((gpuTail<<1)|unsigned(gpuLate))&63u;
        if(cold||end-previous>=100000)healthy=0;
        healthy=published&&sample.measured&&sample.compute>0&&sample.total()*20<=budget*13
            ?std::min(2u,healthy+1):0;
        if(late&&(misses&(misses-1))){
            // Two actual overruns in four jobs. A probe that also overruns
            // extends the hold. Skips never count as new measurements.
            until=end+((gpuOverload()?100000LL:50000LL)<<std::min(level,gpuOverload()?2u:1u));
            level=std::min(2u,level+1);
        }else if(!late){
            until=0;
            if(!misses)level=0;
        }
    }
    Time present(Time now)const{return draw.estimate(now);}
    Time estimate(Time now)const{
        // After a sustained-overload hold or a smaller window, allow a
        // bounded remeasurement. A new submission still needs real slack.
        if(now>=until&&(until||now-request.last>=50000))return 0;
        if(now<request.last)return 0;
        Time tail=request.estimate(now);
        if(!until&&healthy==2&&!gpuTail&&request.n>=4&&(misses&12u)){
            const Time recent=std::max(request.values[(request.index+5)%6],
                                       request.values[(request.index+4)%6]);
            tail=std::min(tail,recent+std::max<Time>(500,recent/4));
        }
        return std::max(tail,dispatch+completion+host);
    }
    // Two successful measured jobs can retire the influence of old queue
    // spikes even when the spikes fitted a previous, wider window.
    Time fastEstimate(Time now)const{
        const Time base=estimate(now);
        if(!base||until||gpuTail||misses||healthy<2||request.n<4)return base;
        const Time a=request.values[(request.index+5)%6];
        const Time b=request.values[(request.index+4)%6];
        const Time peak=std::max(a,b);
        const Time spread=peak-std::min(a,b);
        if(spread>peak/3)return base;
        const Time reserve=std::max<Time>({500,peak/4,spread*2});
        return std::min(base,std::max(dispatch+completion+host,peak+reserve));
    }
    Time required(Time now)const{
        // Single dispatch-to-publication estimate plus presenter wake slack.
        return std::max<Time>(800,estimate(now)+250);
    }
};
}
