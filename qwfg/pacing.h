// SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <optional>
#include "budget29.h"
#include "adaptive_timing.h"
#include "dynamic_budget.h"
#include "presentation_scheduler.h"
#include "qw_engine.h"

namespace qw {
using Us=int64_t; // QPC microseconds, including projected WGC SystemRelativeTime
using Id=uint64_t;
// Capture evidence is diagnostic only; never use it to relax clock/sequence gates.
struct CaptureEvidence {
    Us rawSpan=0,hostSpan=0,wait=0,priorClose=0,priorWork=0,drain=0;
    unsigned batch=0;
    bool jumped=false,interrupted=false;
};
struct Frame { Id id{}; Us source{}, arrival{}; bool trusted=true; CaptureEvidence capture{}; Id rawId=0; };
enum class Kind {wait, real, mid, expired};
enum class Admission {seed, pressure, cadence, refresh, budget, generate, stale};
enum class Skip {none,replace,worker,credit,retry,cooldown,sequence,sourceFast,sourceSlow,
                 hostFast,hostSlow,budget,clock,pacing,presentPressure,count};
enum class Draw {ok, credit, drawing, late};
constexpr Us period(unsigned hz){return (1000000+hz/2)/hz;}
inline bool doubleRate(unsigned cap,unsigned refresh){
    // Windows can report 59, 119 or 143 for fractional modes.
    return refresh>=2*cap-1;
}

// Single producer gives each accepted frame a unique ID across focus resets.
// Only publish under the same mutex as cancel and arm. The worker can check
// wanted without holding that mutex while recording/draining a job.
struct Completion { Id ready=0,rejected=0; };
struct Publication {
    std::atomic<Id> wanted{0};
    Id ready=0,rejected=0;
    void arm(Id id){ready=rejected=0;wanted=id;}
    void cancel(){arm(0);}
    bool accepts(Id id)const{return id!=0 && wanted.load()==id;}
    bool finish(Id id,bool timely){
        if(!accepts(id))return false;
        ready=timely?id:0;
        rejected=timely?0:id;
        return true;
    }
};
// SystemRelativeTime is a WinRT TimeSpan (100 ns), already on the QPC clock.
// Bound modest positive skew by deferring the real, never shifting the clock.
inline Us qpcUs(Us ticks,Us freq){
    return ticks/freq*1000000+(ticks%freq)*1000000/freq;
}
inline Us wgcUs(Us ticks){return ticks/10;}
// A conservative host-side midpoint spacing guard, not a scanout clock.
// Half a display period leaves normal X2 cadence unchanged.
constexpr Us minPresentGap(unsigned hz){return hz?period(hz)/2:0;}
inline Us maxAge(Us step){return std::max<Us>(50000,2*step);} // Alpha 5.3 Rev 2: stale-frame age stays separate from 120ms source cadence limit
constexpr Us adaptiveMaxSpan=120000; // Alpha 5.3: supports 10-120 FPS (~8.3 Hz floor); real stalls caught by interrupted/jumped
constexpr Us adaptiveRetry=1000000; // at most one overload probe per second
constexpr Us transientRetry=250000; // first unqualified excursion
constexpr Us stableRetry=100000; // one early probe after a proven cheap run
constexpr unsigned stableSamples=6;
constexpr Us presentHistoryAge=250000;
inline unsigned autoCap(unsigned hz){return std::clamp((hz+1)/2,20u,144u);}
inline Us maxLead(Us step){return std::min<Us>(8000,step/2);}
inline bool inFocusEpoch(const Frame& f,Us since){return f.source>=since && f.arrival>=since;}
inline bool hideIdle(Us last,Us now){return last && now-last>=250000;}
struct Source {
    Us interval,last=0,target=0,accepted=0;
    Id serial=0;
    bool interrupted=false,trusted=true,jumped=false;
    bool adaptive;
    bool limiter29;
    bool paced31=false;
    bool uncapped=false; // diagnostic only; timestamp validation remains active
    bool stability41=false;
    Us displayPeriod=0;
    Us capInterval=0; // when nonzero, decouples rate-limit interval from timestamp validation interval
    unsigned fastRun=0;
    enum class Take {frame,invalid,limited};
    enum class Reject {none,zero,duplicate,backward,future,old};
    Reject reason=Reject::none;
    unsigned bad=0;
    explicit Source(unsigned cap,bool dynamic=false,bool optimize29=false):interval(period(cap)),adaptive(dynamic),limiter29(optimize29){}
    void gap(){interrupted=true;target=0;fastRun=0;}
    Take reject(Reject why){
        reason=why;
        if(why!=Reject::duplicate && why!=Reject::backward && bad<3)++bad;
        return Take::invalid;
    }
    Take accept(Us stamp,Us now){
        reason=Reject::none;jumped=false;
        // Never let a rejected timestamp poison the watermark or cap phase.
        if(stamp<=0)return reject(Reject::zero);
        if(stamp==last)return reject(Reject::duplicate);
        if(stamp<last)return reject(Reject::backward);
        if(stamp>now+maxLead(interval))return reject(Reject::future);
        if(now-stamp>=maxAge(interval))return reject(Reject::old);
        const Us rateInterval=capInterval?capInterval:interval;
        const Us raw=stamp-last;
        if(paced31)fastRun=last&&raw>=rateInterval*4/5&&raw<=rateInterval*6/5?std::min(4u,fastRun+1):0;
        last=stamp;
        // Allow at most one third of a period of phase lead at high rates.
        // A single short callback after a slow stream must not change policy.
        const bool fast=fastRun==4&&paced31&&limiter29&&rateInterval<=period(60)&&target&&accepted&&
                        stamp-accepted<=rateInterval*2;
        const Us tolerance=stability41&&displayPeriod>0?
            std::max(rateInterval/6,std::min(rateInterval/3,displayPeriod/2)):
            fast?rateInterval/3:limiter29?rateInterval/6:rateInterval/12;
        if(!uncapped && limiter29 && target && accepted && stamp-accepted<rateInterval*2/3)return Take::limited;
        if(!uncapped && target && stamp+tolerance<target)return Take::limited;
        // Only a confirmed break in accepted timestamps or a lost lease/focus
        // creates a sequence hole. Never replay old frames after a clock jump.
        jumped=accepted && stamp-accepted>(adaptive?adaptiveMaxSpan:rateInterval*3/2);
        if(jumped)target=0;
        if(serial && (jumped||interrupted))++serial;
        interrupted=false;
        // A bounded lead is common on WGC. Plan checks the two clocks
        // together once there is a pair. Never rewrite either timestamp.
        trusted=bad<3;
        bad=0;accepted=stamp;
        // Advance one whole slot even on an early acceptance. Keep only
        // 1/6 period of late credit, so a stall cannot fund a burst.
        if(stability41&&!jumped&&target)target=std::max(target,stamp-rateInterval/6);
        else if(fast&&!jumped)target=std::max(target,stamp-rateInterval/6);
        else if(!target || stamp-target>=(limiter29?rateInterval:rateInterval/2))target=stamp;
        else if(limiter29 && stamp>target && stamp-target>rateInterval/3)
            target+=std::min(stamp-target-rateInterval/3,rateInterval/8);
        target+=rateInterval;
        ++serial;
        return Take::frame;
    }
};

// A1 uses WGC's QPC domain. Only admission may set the phase of a
// ticket. Keep the largest recent capture lead, relaxing by 125 us per
// input. A rising lead needs immediate headroom before the next callback.
struct RealPhase {
    static constexpr Us limit=12000;
    Us lead=0,offset=0;
    // Only widen after a run of comparable source/arrival intervals.
    // A compressed or discontinuous interval immediately withdraws this
    // evidence. This avoids treating the display-derived cap as game FPS.
    Us cadence=0,candidate=0;
    unsigned cadenceRun=0;
    static constexpr unsigned confirmCadence=8;
    bool missed=false;
    const char* event="off";
    Us plan(Frame f,Frame last,Us step,Us now,Us lastEnd,Us gap,
            bool replacement,bool overload){
        bool seed=!last.id;
        Us skew=(f.source-f.arrival)-(last.source-last.arrival);
        bool swing=(f.source>f.arrival||last.source>last.arrival)&&
                   (skew>maxLead(step)||skew < -maxLead(step));
        bool broken=!f.trusted||(!seed&&(!last.trusted||f.id!=last.id+1||
                    swing||f.source-last.source>adaptiveMaxSpan||f.arrival<=last.arrival));
        bool recover=missed||replacement||broken;
        event=replacement?"replace":broken?"discontinuity":missed?"miss":
              seed?"seed":overload?"overload":"track";
        missed=false;
        lead=std::max({Us(0),f.source-f.arrival,recover||seed?Us(0):lead-125});
        Us span=seed||broken?0:std::min(f.source-last.source,f.arrival-last.arrival);
        if(recover||seed||span<step||span>adaptiveMaxSpan){
            cadence=candidate=0;cadenceRun=0;
        }else{
            Us tolerance=std::max<Us>(1000,candidate/12);
            if(!candidate||(span>candidate+tolerance||span<candidate-tolerance)){
                cadence=0;candidate=span;cadenceRun=1;
            }else{
                // Conservative lower envelope, never extrapolate beyond
                // the observed interval. Confirm again after a step change.
                candidate=std::min(candidate,span);
                cadenceRun=std::min(confirmCadence,cadenceRun+1);
                if(cadenceRun==confirmCadence)cadence=candidate;
            }
        }
        Us target=std::max<Us>(0,std::min(limit,step*3/4)-lead);
        if(cadence>step){
            // Real phase is source-relative; the observed WGC arrival lead
            // is part of the usable window, not extra post-source latency.
            // Preserve the 12 ms source-relative cap. The optional midpoint
            // still cannot extend its original cutoff or the real deadline.
            // Keep room for the next cap-rate arrival if FPS suddenly
            // rises; a longer observed period is not a guaranteed next one.
            constexpr Us nextArrivalGuard=1250;
            target=std::max<Us>(0,std::min({limit,cadence*3/4-lead,
                                            step-nextArrivalGuard-lead}));
        }
        // Reset after genuine real-output loss. Slew back over at most
        // 12 healthy tickets. No attempt to catch up missed slots.
        if(recover)offset=0;
        else if(overload)offset=std::max<Us>(0,offset-1000);
        else offset=seed?target:std::min(target,offset+1000);
        return std::max({now,f.source+offset,lastEnd+gap});
    }
};

// A2 is opt-in on the Legacy timeline. No inference from skipped jobs.
// The peak of the last six cheap published jobs is a separate bound for
// ONE recovery attempt. The normal high estimate and backoff stay intact.
struct BudgetRecovery {
    Us recent[stableSamples]{},peak=0,spikeAt=0;
    unsigned count=0,cursor=0,goodReals=0;
    void observe(Us duration,Us budget,Us now,bool fresh,bool expensive,bool published){
        if(!fresh)*this={};
        if(expensive){
            peak=0;
            if(count==stableSamples&&budget>0&&duration<=budget*3)
                for(Us x:recent)peak=std::max(peak,x);
            spikeAt=now;count=cursor=goodReals=0;
        }else if(published&&budget>0&&duration+350<=budget*2/3){
            peak=0;
            recent[cursor]=duration;
            cursor=(cursor+1)%stableSamples;
            count=std::min(stableSamples,count+1);
        }else *this={};
    }
    bool qualifies(Us now,Us window,Us budget,Us present,Us span,Us host)const{
        return peak&&goodReals>=2&&now-spikeAt>=40000&&now-spikeAt<stableRetry&&
               (peak+700)*3<=window*2&&window>=budget*7/8&&
               present>0&&present<=window/3&&std::max(span,host)<=std::min(span,host)*9/8;
    }
};

// A2.3: one bounded probe after a credible isolated worker-cost excursion.
// Preserve the expensive sample and ordinary A2 backoff. Never extend a
// generation cutoff, ignore a slow presenter or interpolate across an ID hole.
struct SpikeRecovery {
    static constexpr unsigned history=4;
    Us samples[history]{},peak=0,at=0,last=0,probeAt=0;
    unsigned count=0,cursor=0,goodReals=0;
    bool fitOutlier=false;
    void clear(){count=cursor=goodReals=0;peak=at=last=0;fitOutlier=false;}
    void observe(Us duration,Us budget,Us end,bool published){
        if(!last||end<=last||end-last>180000)clear();
        last=end;
        Us recentPeak=0;
        for(unsigned i=0;i<count;++i)recentPeak=std::max(recentPeak,samples[i]);
        // A slow result that still fit a long window can block the next
        // shorter one. Treat both fitting and overrun outliers the same.
        if(count==history&&recentPeak&&budget>0&&duration<=30000&&
           duration>=recentPeak*2+1000&&(published||duration+350>=budget)&&
           (!probeAt||end-probeAt>=150000)){
            peak=recentPeak;at=end;count=cursor=goodReals=0;fitOutlier=published&&duration+350<budget;
        }else if(published&&budget>0&&duration+700<=budget*2/3){
            peak=at=0;goodReals=0;fitOutlier=false;
            samples[cursor]=duration;cursor=(cursor+1)%history;
            count=std::min(history,count+1);
        }else clear();
    }
    void real(bool timely){
        if(!timely)clear();
        else if(peak)goodReals=std::min(2u,goodReals+1);
    }
    bool qualifies(Us now,Us available,Us present,Us span,Us host)const{
        return peak&&goodReals>=(fitOutlier?1u:2u)&&now-at>=(fitOutlier?15000:35000)&&now-at<180000&&
               (!probeAt||now-probeAt>=250000)&&
               available>=4500&&(peak+1000)*3<=available*2&&
               present>0&&present<=std::min<Us>(2500,available/3)&&
               std::max(span,host)<=std::min(span,host)*9/8;
    }
    void consume(Us now){clear();probeAt=now;}
};

// A2.7: bounded retry of *optional* work, based on actual completions.
// A high sample remains recorded; only a guarded probe can use a lower
// estimate. Never advance the real/mid deadline or bypass credit/worker gates.
struct Recovery27 {
    Us cheap=0,goodAt=0,lastBad=0,lastProbe=0;
    unsigned misses=0,goodReals=0;
    bool pendingProbe=false;
    void observe(Us duration,Us budget,Us end,bool published,bool changedScale){
        const bool cheapSuccess=published&&budget>0&&duration+700<=budget*2/3;
        if(cheapSuccess){
            cheap=(!goodAt||end-goodAt>1500000)?duration:std::max(duration,cheap*3/4);
            goodAt=end;misses=0;
        }else if(!published||duration+350>=budget){
            misses=std::min(6u,misses+1);lastBad=end;goodReals=0;
        }
        pendingProbe=false;
        // A different working extent has an unmeasured cost. Retain the
        // pressure/rate limit, invalidate the old cheap estimate.
        if(changedScale){cheap=goodAt=0;lastBad=end;goodReals=0;misses=std::min(1u,misses);}
    }
    void real(bool timely){goodReals=timely?std::min(2u,goodReals+1):0;}
    Us delay(Us now)const{
        const bool known=cheap&&goodAt&&now-goodAt<=1500000;
        return known?std::min<Us>(800000,40000ll<<std::min(5u,misses?misses-1:0)):
                     std::min<Us>(800000,80000ll<<std::min(4u,misses?misses-1:0));
    }
    Us probeEstimate(Us now,Us available,Us present,Us span,Us host,Us costAt,bool isolated=false)const {
        if(goodReals<2||pendingProbe||available<4500||present<=0||
           present>std::min<Us>(2500,available/3)||span<=0||host<=0||
           std::max(span,host)>std::min(span,host)*9/8)return 0;
        const Us reference=std::max({lastBad,lastProbe,costAt});
        const bool quick=isolated&&misses==1&&cheap&&now-goodAt<=transientRetry&&
                         cheap+1000<=available/2&&(!lastProbe||now-lastProbe>=transientRetry);
        if(!reference||now-reference<(quick?25000:delay(now)))return 0;
        // Unknown/new scale: more conservative, one trial after the bounded
        // wait. Known cheap history expires so it cannot cause endless probes.
        const Us estimate=cheap&&goodAt&&now-goodAt<=1500000?cheap+650:available*2/3;
        return estimate+350<available?estimate:0;
    }
    void consume(Us now){lastProbe=now;pendingProbe=true;}
    void aborted(){pendingProbe=false;} // a pre-submit cancel still charges the retry timer
};

// Request cost already includes worker dispatch, keys, queue and fence.
// Learn only the extra presenter wake margin from completed publications.
struct FrameBudget {
    Us wakePeak=0,last=0;
    unsigned run=0;
    bool isolated=false;
    void observe(Us end,Us collected,bool published,bool expensive,bool changedScale){
        if(changedScale||!last||end<=last||end-last>transientRetry)*this={};
        if(changedScale)return;
        last=end;
        isolated=expensive&&run>=stableSamples&&wakePeak<=200;
        if(!published||expensive){run=0;return;}
        wakePeak=std::max(collected-end,wakePeak*3/4);
        run=std::min(stableSamples,run+1);
    }
    Us margin(Us now,Us present)const{
        if(!run||now-last>=transientRetry)return 350;
        const Us floor=run==stableSamples&&present>0&&present<=1000?200:350;
        return std::clamp<Us>(wakePeak+125,floor,1000);
    }
};

// A stalled dispatch or D3D handoff can spend the budget after admission.
// Use the fastest of three recent fence intervals as a conservative floor.
// Never charge more than half a fresh ticket or extrapolate through a pause.
struct SubmitReserve {
    Us samples[3]{},last=0;
    unsigned count=0;
    void observe(Us fence,Us now){
        if(!last||now<=last||now-last>transientRetry)count=0;
        last=now;
        samples[2]=samples[1];samples[1]=samples[0];samples[0]=fence;
        count=std::min(count+1,3u);
    }
    Us margin(Us now,Us budget)const{
        if(count<3||now-last>transientRetry)return 300;
        const Us fastest=std::min({samples[0],samples[1],samples[2]});
        return std::max<Us>(300,std::min(budget/2,fastest*3/4));
    }
};

struct BudgetDecision {
    Us age=-1,estimate=0,slack=0,present=0;
    const char* reason="not_evaluated";
};

// A2.1 observes the input stream, independently of the last displayed real.
// A long previous interval is NOT a prediction of the next arrival. A
// bounded lower envelope prevents e.g. a 41.7 -> 20.8 ms cadence from
// scheduling the current real after the already-arriving next source.
struct CadenceGuard {
    static constexpr unsigned history=8;
    Frame previous{};
    Us samples[history]{};
    unsigned count=0,cursor=0;
    Us observe(Frame f,Us minimum,Us maxSkew){
        const Frame old=previous;
        previous=f;
        const Us source=f.source-old.source,host=f.arrival-old.arrival;
        const Us span=std::min(source,host);
        if(!old.id||!old.trusted||!f.trusted||f.id!=old.id+1||
           span<minimum||std::max(source,host)>adaptiveMaxSpan||
           std::max(source,host)-span>maxSkew){
            count=cursor=0;return 0;
        }
        samples[cursor]=span;cursor=(cursor+1)%history;
        count=std::min(history,count+1);
        Us floor=samples[0];
        for(unsigned i=1;i<count;++i)floor=std::min(floor,samples[i]);
        return floor;
    }
};
// A2.2 enables the early real deadline only for a confirmed mixed cadence.
// Separate source timestamps (classify cadence) from host arrival jitter
// (estimate a conservative next-arrival bound). A single short callback
// must not permanently shrink the regular high-rate budget.
struct MixedCadence {
    static constexpr unsigned history=8;
    Frame previous{};
    Us sourceSamples[history]{},arrivalSamples[history]{};
    unsigned count=0,cursor=0;
    Us average=0,lastValid=0;
    Us observe(Frame f,Us minimum,Us maxSkew,Us refreshSpan){
        const Frame old=previous;previous=f;
        const Us source=f.source-old.source,host=f.arrival-old.arrival;
        const Us span=std::min(source,host);
        if(!old.id||!old.trusted||!f.trusted||f.id!=old.id+1||
           span<minimum||std::max(source,host)>adaptiveMaxSpan||
           std::max(source,host)-span>maxSkew){
            // Don't interpolate through a discontinuity. Brief dropped
            // callbacks may retain the cadence *classification* only,
            // never a pending ticket or a previous-frame deadline.
            if(!old.id||!old.trusted||!f.trusted||span<=0||
               std::max(source,host)>100000||f.id-old.id>3||!lastValid||f.arrival-lastValid>180000||
               std::max(source,host)-span>maxSkew){
                count=cursor=0;average=lastValid=0;
            }
            return 0;
        }
        if(lastValid&&f.arrival-lastValid>180000)count=cursor=0;
        lastValid=f.arrival;
        sourceSamples[cursor]=source;arrivalSamples[cursor]=span;
        cursor=(cursor+1)%history;count=std::min(history,count+1);
        average=0;for(unsigned i=0;i<count;++i)average+=sourceSamples[i];
        average/=count;
        if(count<4||average*10<refreshSpan*19)return 0;
        Us ordered[history]{};
        std::copy_n(sourceSamples,count,ordered);std::sort(ordered,ordered+count);
        // Second-lowest/second-highest reject one isolated excursion.
        const Us shortSpan=ordered[1],longSpan=ordered[count-2];
        if(longSpan*100<shortSpan*155||average*100<shortSpan*130)return 0;
        Us shortArrival[history]{};unsigned n=0;
        for(unsigned i=0;i<count;++i)
            if(sourceSamples[i]*100<=shortSpan*115)shortArrival[n++]=arrivalSamples[i];
        if(n<2)return 0;
        std::sort(shortArrival,shortArrival+n);
        return std::min(shortArrival[1],std::max(shortArrival[0],shortSpan-std::max<Us>(2000,shortSpan/8)));
    }
};
// Bounded fractional slot budget for Alpha 4.0 dynamic midpoint scheduling.
// Accumulates spare display-slot time (span - displayPeriod) capped at one
// displayPeriod so high-rate streams (e.g. 80/90/120 FPS @ 144 Hz) generate
// only as many midpoints as spare display slots safely allow.
struct FractionalBudget {
    Us creditUs=0;
    bool eligible(Us span,Us displayPeriod){
        if(displayPeriod<=0||span<=displayPeriod+displayPeriod/16){
            creditUs=0;
            return false;
        }
        const Us spare=std::min(span-displayPeriod,displayPeriod);
        if(creditUs<displayPeriod)creditUs=std::min(displayPeriod*2-1,creditUs+spare);
        return creditUs>=displayPeriod;
    }
    unsigned shortRun=0;
    bool observe41(Us span,Us displayPeriod){
        if(displayPeriod<=0||span<=0||span>=adaptiveMaxSpan){*this={};return false;}
        if(span<=displayPeriod+displayPeriod/16){
            if(++shortRun>=3){creditUs=0;shortRun=3;}
            return false;
        }
        shortRun=0;
        creditUs=std::min(displayPeriod*2-1,creditUs+std::min(span-displayPeriod,displayPeriod));
        return creditUs>=displayPeriod;
    }
    void consume(Us displayPeriod){
        creditUs=displayPeriod>0&&creditUs>=displayPeriod?creditUs-displayPeriod:0;
    }
};
// Recent cadence & jitter window for Alpha 4.0 dynamic midpoint scheduling.
struct CadenceWindow {
    static constexpr unsigned history=8;
    Us samples[history]{};
    unsigned count=0,cursor=0;
    Us minSpan=0,maxSpan=0,jitter=0;
    void observe(Us span){
        if(span<=0)return;
        samples[cursor]=span;
        cursor=(cursor+1)%history;
        count=std::min(history,count+1);
        minSpan=maxSpan=samples[0];
        for(unsigned i=1;i<count;++i){
            minSpan=std::min(minSpan,samples[i]);
            maxSpan=std::max(maxSpan,samples[i]);
        }
        jitter=maxSpan-minSpan;
    }
};
// Exactly one ordered output ticket. The worker's result is identified by B.
// A worker completion cannot itself advance the presentation cursor.
struct Plan {
    Us step,midDue=0,cutoff=0,realDue=0,expiry=0,retry=0;
    Us cost=0,costAt=0,cool=0,lastRealPresent=0;
    Us sampleEnd=0;
    Us probeDelay=transientRetry,presentCost=0,presentAt=0;
    Us healthyCost=0,sampleBudget=0;
    unsigned healthyRun=0;
    unsigned failures=0,backoff=0;
    Frame last{}, pending{};
    Skip skip=Skip::none;
    bool mid=false,creditMissing=false,enabled,stopped=false,afterMid=false;
    bool adaptive; Us refreshSpan,minMidGap,displayPeriod;
    bool midDelayed=false,overBudget=false,recoveryProbe=false;
    RealPhase phase{};
    BudgetRecovery recovery{};
    BudgetDecision decision{};
    bool stable,a2,a21,a22,a23,a27,a28,a29;
    Budget29 budget29{};
    CadenceWindow cadence40{};
    FractionalBudget fractional40{};
    bool paced31=false; // configuration survives focus resets
    bool priority40=false; // configuration survives focus resets
    bool stability41=false;
    bool alpha50=false;
    unsigned maxGeneratedPerInterval=1;
    MultiplierMode requestedMultiplier=MultiplierMode::dynamic2x;
    unsigned effectiveMultiplier=1;
    float activePhase=0.5f;
    GenRejectReason lastRejectReason=GenRejectReason::none;
    bool cameraWarpAllowed=true;
    CadencePll pll50{};
    DynamicGpuBudget budget50{};
    IntervalSchedule schedule50{};
    Us lifetime()const{
        if(alpha50)return std::clamp<Us>(step*2,30000,60000);
        return a29?std::clamp<Us>(step*3/2,20000,50000):maxAge(step);
    }
    bool acceptsCapture()const{return !a29||!pending.id;}
    bool needsLaunchCredit()const{return !a29;}
    bool pairMatches(Id a,Id b)const{
        return mid&&a&&last.id==a&&pending.id==b&&b==a+1&&
            (!alpha50 ? !afterMid : schedule50.hasActiveSlot()&&
             schedule50.prevFrameId==a&&schedule50.currFrameId==b);
    }
    FrameBudget frameBudget{};
    Recovery27 recovery27{};
    CadenceGuard cadenceGuard{};
    MixedCadence mixedCadence{};
    SpikeRecovery spikeRecovery{};
    Us guardFloor=0,guardAdvance=0,balancedShift=0;
    explicit Plan(unsigned cap,unsigned hz,bool x2,bool dynamic=false,bool a1=false,bool fast=false,bool guarded=false,bool balanced=false,bool stutter=false,bool nextRecovery=false,bool dynamicBudget=false,bool pipeline=false):
        step(period(cap)),enabled(x2&&doubleRate(cap,hz)),adaptive(dynamic),
        refreshSpan(hz?period(hz)*2:step),minMidGap(minPresentGap(hz)),displayPeriod(hz?period(hz):0),stable(a1&&enabled&&dynamic),a2((fast||guarded||balanced||stutter)&&!stable&&enabled&&dynamic),a21(guarded&&a2),a22((balanced||stutter)&&a2),a23(stutter&&a2),a27(nextRecovery&&a23),a28(dynamicBudget&&a27),a29(pipeline){}
    void reset(){
        budget29={};cadence40={};fractional40={};frameBudget={};pll50={};budget50={};schedule50={};
        effectiveMultiplier=1;activePhase=0.5f;lastRejectReason=GenRejectReason::none;cameraWarpAllowed=true;
        phase={};recovery={};recovery27={};decision={};cadenceGuard={};mixedCadence={};spikeRecovery={};guardFloor=guardAdvance=balancedShift=0;last={};pending={};mid=creditMissing=afterMid=false;
        retry=cost=cool=sampleEnd=costAt=lastRealPresent=presentCost=presentAt=0;
        probeDelay=transientRetry;overBudget=recoveryProbe=false;
        healthyCost=sampleBudget=0;healthyRun=0;
        failures=backoff=0;midDelayed=false;
    }
    void stop(){reset();stopped=true;}
    void sample(Us duration,Us now,Us available=0,bool published=true,Us finished=0,bool changedScale=false,RequestCost stages={}){
        if(duration<=0)return;
        if(a29){
            const Us end=finished?finished:now;
            if(stages.total()!=duration)stages=RequestCost::split(duration,0,0,0);
            // Invalid or out-of-order measurements must not refresh the
            // scheduler's sample age or overwrite a valid request history.
            if(!changedScale&&(available<=0||end<=budget29.request.last||
               end>now||stages.dispatch<0||stages.compute<0||
               stages.residual<0||stages.host<0))return;
            sampleEnd=changedScale?0:end;
            budget29.observe(stages,available,end,changedScale,published);
            if(alpha50){
                budget50.observeJob(stages.measured?stages.compute:-1,stages.measured?stages.residual:-1,duration,available,end,published,changedScale,stages.measured);
                cost=budget50.estimateRequestCostUs(now);
            }else{
                cost=budget29.estimate(now);
            }
            costAt=now;
            return;
        }
        // Keep the real deadline, credit and fence gates unchanged. After
        // six recent low-cost samples a single spike gets one 100 ms probe;
        // uncertain or repeated overload keeps the conservative backoff.
        if(adaptive){
            Us budget=available>0?available:step*9/20;
            bool expensive=duration+350>=budget;
            bool fresh=costAt && now-costAt<transientRetry;
            const Us end=finished?finished:now;
            if(a28)frameBudget.observe(end,now,published,expensive,changedScale);
            if(a2)recovery.observe(duration,available,end,fresh&&sampleEnd&&end>=sampleEnd&&
                                   end-sampleEnd<transientRetry,expensive,published);
            if(a23)spikeRecovery.observe(duration,available,end,published);
            const bool probeSuccess=a27&&recovery27.pendingProbe&&published&&!expensive;
            if(a27)recovery27.observe(duration,budget,end,published,changedScale);
            sampleEnd=end;
            bool cheap=available>0 && duration+350<=budget*2/3;
            Us oldWindow=overBudget?probeDelay:adaptiveRetry;
            cost=probeSuccess||now-costAt>=oldWindow||(!expensive&&overBudget)
                ?duration:std::max(duration,cost*3/4);
            if(expensive){
                if(overBudget)probeDelay=std::min(adaptiveRetry,std::max(transientRetry,probeDelay*2));
                else probeDelay=fresh&&healthyRun>=stableSamples?stableRetry:transientRetry;
                healthyRun=0;
                if(probeDelay!=stableRetry)healthyCost=0;
            }else{
                probeDelay=transientRetry;
                if(cheap){
                    if(!fresh||!healthyRun)healthyCost=duration;
                    else healthyCost=std::max(duration,healthyCost*3/4);
                    healthyRun=fresh?std::min(stableSamples,healthyRun+1):1;
                }else{healthyRun=0;healthyCost=0;}
            }
            sampleBudget=budget;
            overBudget=expensive;
        }else cost=std::max(duration,cost*3/4);
        costAt=now;
    }
    void samplePresent(Us duration,Us now){
        if(!adaptive||duration<=0)return;
        if(a29){
            budget29.draw.add(duration,now);
            if(alpha50)budget50.observePresent(duration,now);
            presentCost=alpha50?budget50.estimatePresentCostUs(now):budget29.present(now);
            presentAt=now;return;
        }
        presentCost=now-presentAt>=presentHistoryAge?duration:std::max(duration,presentCost*3/4);
        presentAt=now;
    }
    void pressure(Us now){
        if(++failures>=2)cool=now+(stability41?std::max<Us>(50000,step*2):std::max<Us>(100000,step*4));
    }
    Admission take(Frame f,Us now,bool workerFree){
        if(stopped||!acceptsCapture()||!f.id||f.source<=0||f.source>now+maxLead(step)||
           now-f.source>=lifetime()||
           f.id<=std::max(last.id,pending.id)||f.source<=std::max(last.source,pending.source))
            return Admission::stale;
        decision={};
        guardAdvance=balancedShift=0;
        if(a22)guardFloor=mixedCadence.observe(f,std::max(step*2/3,refreshSpan*9/10),maxLead(step),refreshSpan);
        else if(a21)guardFloor=cadenceGuard.observe(f,std::max(step*2/3,refreshSpan*9/10),maxLead(step));
        skip=Skip::none;midDelayed=recoveryProbe=false;
        bool replacing=pending.id!=0;
        // A drawing retry belongs to a ticket, not the next real after
        // expiry. Native credit ownership is independent and stays latched.
        if(replacing&&now>=expiry)retry=backoff=0;
        // A real waiting for credit is not another failed interpolation.
        // Only an outstanding midpoint can be lost here.
        if(a2&&(replacing||!f.trusted||f.id!=last.id+1||f.source-last.source>adaptiveMaxSpan)){
            if(a28)frameBudget={};
            if(a27)recovery27.goodReals=0;
            recovery={};
            if(a23)spikeRecovery.clear();
        }
        if(replacing && mid)dropMid(now);
        pending=f;mid=afterMid=false;
        if(alpha50){schedule50.clear();effectiveMultiplier=0;activePhase=0.5f;lastRejectReason=GenRejectReason::none;}
        expiry=f.source+lifetime();
        realDue=std::max(now,f.source);
        midDue=cutoff=0;
        if(stable){
            // Observe prolonged backoff only. Never change the estimator
            // or its retry window. Ramp up before the next probe.
            bool overload=overBudget&&probeDelay>=500000&&now-costAt<probeDelay-150000;
            realDue=phase.plan(f,last,step,now,lastRealPresent,minMidGap,replacing,overload);
        }
        if(!last.id)return Admission::seed;
        // A long capture interruption is not a valid interpolation pair.
        // Keep the real ticket and the measured GPU budget; discard only
        // cadence evidence and obsolete optional-output retry pressure.
        if(a29&&(f.capture.interrupted||f.capture.jumped||
                 f.source-last.source>=adaptiveMaxSpan||
                 f.arrival-last.arrival>=adaptiveMaxSpan)){
            phase={};cadenceGuard={};mixedCadence={};guardFloor=0;
            if(stability41){fractional40={};cadence40={};}
            if(alpha50){pll50.onStall(f.source,f.id);schedule50.clear();}
            retry=backoff=failures=cool=0;
            realDue=std::max(now,f.source);
            skip=Skip::sourceSlow;
            return Admission::cadence;
        }
        if(!enabled)return Admission::refresh;
        bool slot41=false;
        if(alpha50){
            pll50.observe(f.source,f.id,f.trusted);
        }
        if(stability41){
            const Us d=f.source-last.source,h=f.arrival-last.arrival;
            if(f.trusted&&last.trusted&&f.id==last.id+1&&d>0&&d<adaptiveMaxSpan&&h>0){
                slot41=fractional40.observe41(d,displayPeriod);
                if(h>=d*2/3&&h<=d*3/2)cadence40.observe(std::min(d,h));
            }else{fractional40={};cadence40={};}
        }
        if(replacing)skip=Skip::replace;
        else if(!workerFree)skip=Skip::worker;
        else if(creditMissing&&needsLaunchCredit())skip=Skip::credit;
        else if(retry>now)skip=Skip::retry;
        else if(now<cool)skip=Skip::cooldown;
        if(skip!=Skip::none){
            // A short ordinary A2 cooldown may follow the isolated spike;
            // retain only its candidate, but never probe during cooldown.
            if(a23&&skip!=Skip::cooldown)spikeRecovery.clear();
            return Admission::pressure;
        }
        Us delta=f.source-last.source;
        Us host=f.arrival-last.arrival;
        if(!f.trusted||!last.trusted)skip=Skip::clock;
        else if(f.id!=last.id+1)skip=Skip::sequence;
        else if(priority40&&displayPeriod>0&&delta<displayPeriod+displayPeriod/16){if(!stability41)fractional40.creditUs=0;skip=Skip::sourceFast;}
        else if(!(priority40&&displayPeriod>0)&&delta<(adaptive?std::max(step*2/3,refreshSpan*9/10):step*2/3))skip=Skip::sourceFast;
        else if(delta>(adaptive?adaptiveMaxSpan:step*3/2))skip=Skip::sourceSlow;
        else if(host<(adaptive?delta*2/3:step/2))skip=Skip::hostFast;
        else if(host>(adaptive?delta*3/2:step*7/4))skip=Skip::hostSlow;
        // If either stamp leads, also require source and arrival intervals
        // to agree within the existing skew budget. Large swings reseed.
        else if((f.source>f.arrival || last.source>last.arrival) &&
                (delta-host>maxLead(step) || host-delta>maxLead(step)))skip=Skip::clock;
        if(skip!=Skip::none){
            if(a2)recovery={};
            if(a28)frameBudget={};
            if(a23)spikeRecovery.clear();
            return Admission::cadence;
        }
        // Base pacing on the source interval. Bound host lag and compressed
        // callbacks. Leave room for real even on a late or jittery tick.
        Us span=adaptive?std::min(delta,host):std::min({step,delta,host});
        if(priority40&&!stability41)cadence40.observe(span);
        if(priority40&&displayPeriod>0&&!(stability41?slot41:fractional40.eligible(span,displayPeriod))){
            skip=Skip::sourceFast;
            return Admission::cadence;
        }
        Us anchor=std::min(f.arrival,f.source+step/2);
        midDue=anchor+span/4;
        cutoff=midDue+span/5;
        Us targetReal=stable?realDue:
            ((alpha50&&displayPeriod>0)||(priority40&&span<refreshSpan*9/10))?std::max(f.source,anchor+span-std::max<Us>(900,span/8)):
            std::max(f.source,midDue+span/2);
        if(a29){
            const Admission ad=alpha50?scheduleAlpha50(now,span,targetReal):scheduleOptional(now,span,targetReal);
            if(priority40){
                if(ad==Admission::generate)fractional40.consume(displayPeriod);
                else if(displayPeriod>0)fractional40.creditUs=std::min(fractional40.creditUs,displayPeriod);
            }
            return ad;
        }
        if((a21||a22)&&guardFloor>0){
            // Reserve time for dispatch/Present before the earliest recently
            // observed next callback. Use only fresh Present costs. Never
            // extend a deadline or hold a source frame before its timestamp.
            const Us draw=presentAt&&now-presentAt<presentHistoryAge?presentCost:0;
            const Us reserve=std::clamp(draw+(a22?1750:1250),a22?Us(2500):Us(2000),Us(6000));
            const Us guardedReal=std::max({f.source,now,f.arrival+guardFloor-reserve});
            if(guardedReal<targetReal){
                guardAdvance=targetReal-guardedReal;
                targetReal=guardedReal;
                cutoff=std::min(cutoff,targetReal-minMidGap);
                if(!a22&&midDue>=cutoff){skip=Skip::pacing;return Admission::pressure;}
            }
            if(a22&&lastRealPresent){
                // Aim for the center of the actual last real and the
                // protected current real. Never extend the original cutoff.
                // Earlier work can use an otherwise idle long callback gap.
                // Later work remains bounded by cutoff and Present headroom.
                cutoff=std::min(cutoff,targetReal-minMidGap-draw);
                const Us latest=cutoff-500;
                const Us earliest=std::max(now,lastRealPresent+minMidGap);
                if(latest<earliest){skip=Skip::pacing;return Admission::pressure;}
                const Us center=lastRealPresent+(targetReal-lastRealPresent)/2;
                const Us balanced=std::clamp(center,earliest,latest);
                balancedShift=balanced-midDue;
                midDue=balanced;
            }
        }
        if(stable){
            // Aim between real slots, never later than the old mid target.
            // Completion and spacing still gate actual submission.
            Us center=lastRealPresent+(realDue-lastRealPresent)/2;
            midDue=std::min(midDue,std::max(f.arrival,center));
            // Leave a half refresh for the real. Only shorten optional work.
            cutoff=std::min(cutoff,realDue-minMidGap);
            if(midDue>=cutoff){skip=Skip::pacing;return Admission::pressure;}
        }
        // A late real may finish just before the next midpoint's original
        // due time. Shift only optional work within its original window.
        // Never extend the cutoff or push out the next real to fit a mid.
        if(adaptive&&lastRealPresent&&minMidGap){
            Us earliest=lastRealPresent+minMidGap;
            if(earliest>=cutoff){skip=Skip::pacing;return Admission::pressure;}
            if(earliest>midDue){midDue=earliest;midDelayed=true;}
        }
        decision.present=presentAt&&now-presentAt<presentHistoryAge?presentCost:0;
        if(a28&&decision.present){
            // Leave room to finish a midpoint draw before the real slot.
            // Only optional work moves, never the protected real target.
            cutoff=std::min(cutoff,targetReal-minMidGap-decision.present);
            if(midDue>=cutoff){
                decision.reason="present_pressure";
                skip=Skip::presentPressure;return Admission::pressure;
            }
        }
        const Us available=cutoff-now;
        const Us margin=a28?frameBudget.margin(now,decision.present):350;
        Us window=adaptive?(overBudget?probeDelay:adaptiveRetry):350000;
        // A cost measured under a longer source interval can eclipse a
        // tighter interval even without an overrun in its original job.
        // Re-evaluate once after 250 ms instead of suppressing it for 1 s.
        const bool tighter=adaptive&&!overBudget&&sampleBudget>available&&cost+margin>=available;
        if(tighter)window=transientRetry;
        // Only use the faster post-spike probe if the previous cheap run
        // would fit the current deadline. No deadline is extended.
        if(adaptive&&overBudget&&window==stableRetry&&healthyCost+350>=available)
            window=transientRetry;
        // Retain the ordinary eventual retry for long stalls or slow Present.
        // Escalate only on actual repeated overruns; do not let a fast trial
        // turn into continuous speculative work.
        if(a27&&recovery27.misses>=3)window=std::max(window,recovery27.delay(now));
        Us estimate=now-costAt<window ? cost : 0;
        decision.age=sampleEnd?std::max<Us>(0,now-sampleEnd):-1;
        const bool blocked=available<=std::max<Us>(800,estimate+margin);
        const bool early=!a27&&a2&&blocked&&overBudget&&window==stableRetry&&
            recovery.qualifies(now,available,sampleBudget,decision.present,delta,host);
        // Extra guard for dispatch jitter. Do not reset cost on a probe.
        const bool spikeProbe=!a27&&a23&&blocked&&!early&&(overBudget||tighter)&&
            spikeRecovery.qualifies(now,available,decision.present,delta,host);
        const Us boundedProbe=a27&&blocked?recovery27.probeEstimate(now,available,decision.present,delta,host,costAt,
                                                                  a28&&frameBudget.isolated):0;
        if(boundedProbe)estimate=boundedProbe;
        if(early)estimate=recovery.peak+350;
        if(spikeProbe)estimate=spikeRecovery.peak+650;
        decision.estimate=estimate;
        decision.slack=available-std::max<Us>(800,estimate+margin);
        if(decision.slack<=0){
            decision.reason=available<=800?"window_floor":tighter?"tighter":
                            overBudget?"overrun_backoff":"estimate";
            skip=Skip::budget;return Admission::budget;
        }
        // A long draw can occupy the presenter through the next real target
        // even when interpolation itself is cheap. Never move the real target.
        if(adaptive&&presentAt&&now-presentAt<presentHistoryAge&&
           std::max(midDue,now+std::max<Us>(800,estimate+margin))+presentCost>=targetReal){
            decision.reason="present_pressure";
            skip=Skip::presentPressure;return Admission::pressure;
        }
        recoveryProbe=boundedProbe||spikeProbe||early||(adaptive&&(overBudget||tighter)&&cost&&now-costAt>=window);
        decision.reason=boundedProbe?"bounded_probe":spikeProbe?"spike_probe":early?"early_probe":recoveryProbe?"retry_probe":!estimate?"cold":"fit";
        if(a2&&recoveryProbe)recovery={};
        if(a27&&recoveryProbe)recovery27.consume(now);
        if(a23&&(spikeProbe||early))spikeRecovery.consume(now);
        realDue=targetReal;
        mid=true;
        return Admission::generate;
    }
    // B is already committed. A midpoint may occupy only the free interval
    // before B. Later captures cannot move that interval or steal this pair.
    Admission scheduleAlpha50(Us now,Us span,Us targetReal){
        decision.present=budget50.estimatePresentCostUs(now);
        decision.age=sampleEnd?std::max<Us>(0,now-sampleEnd):-1;
        const Us draw=std::max<Us>(250,decision.present);
        const Us pllSpan=(pll50.locked&&pll50.safeIntervalUs()>0)?std::min(span,pll50.safeIntervalUs()):span;
        const Us capSpan=((alpha50&&displayPeriod>0)||(priority40&&pllSpan<refreshSpan*9/10))?
            (pllSpan-std::max<Us>(draw+300,pllSpan/8)):std::min(pllSpan*3/4,step);
        // Alpha 5.3: Cap excessive real-frame hold when the source span is larger than needed
        // for the requested generated slots (cuts 30 FPS / 20 FPS real_age latency).
        const unsigned reqGen=std::max(1u,maxGeneratedForMode(requestedMultiplier));
        // Alpha 5.3 Rev 4: Keep equal-interval spacing proportional to requested multiplier
        // instead of hard-capping hold to 14 ms (avoids asymmetric cadence at 20-30 FPS).
        const Us evenSlotHold=(span*Us(reqGen))/Us(reqGen+1u);
        const Us minSlotsHold=displayPeriod>0
            ? std::max(evenSlotHold,displayPeriod*Us(reqGen)+draw+minMidGap)
            : evenSlotHold;
        const Us lowLatencyHold=std::max<Us>(minSlotsHold,std::min<Us>(capSpan,14000));
        const Us effectiveCap=(alpha50&&span>20000)?std::min(capSpan,lowLatencyHold):capSpan;
        const Us limit=pending.arrival+effectiveCap;
        targetReal=std::max(pending.source,std::min({targetReal,limit,expiry-minMidGap}));
        if(guardFloor>0){
            const Us guarded=std::max(pending.source,pending.arrival+guardFloor-draw);
            guardAdvance=std::max<Us>(0,targetReal-guarded);
            targetReal=std::min(targetReal,guarded);
        }
        const Us earliest=std::max(now,lastRealPresent+minMidGap);
        const Us safeDeadline=targetReal-minMidGap-draw;
        if(earliest>=safeDeadline){
            effectiveMultiplier=0;
            lastRejectReason=GenRejectReason::deadlineTooTight;
            skip=Skip::presentPressure;decision.reason="present_pressure";
            return Admission::pressure;
        }
        unsigned budgetMaxGen=0;
        const Us available=safeDeadline-now;
        decision.estimate=budget50.estimateRequestCostUs(now);
        decision.slack=available-std::max<Us>(800,decision.estimate+DynamicGpuBudget::kMinSafetyMarginUs);
        if(!budget50.allowsGeneration(now,available,budgetMaxGen)){
            effectiveMultiplier=0;cameraWarpAllowed=false;
            lastRejectReason=(budget50.state==BudgetState::overloadHold)?GenRejectReason::budgetHold:GenRejectReason::deadlineTooTight;
            decision.reason=(budget50.state==BudgetState::overloadHold)?"overload_hold":
                            (available<=800)?"window_floor":"estimate";
            skip=Skip::budget;return Admission::budget;
        }
        cameraWarpAllowed=budget50.allowsCameraWarp(now,available);
        const unsigned maxReq=maxGeneratedForMode(requestedMultiplier);
        unsigned targetGen=std::min(maxReq,budgetMaxGen);
        if(displayPeriod>0){
            // QW-08: bounded 5% display-period tolerance prevents phase flapping from tiny
            // capture jitter (e.g., 20800 us vs 20833 us at 48 FPS / 144 Hz) without exceeding budget.
            const Us tol=std::max<Us>(1,displayPeriod/20);
            const unsigned whole=unsigned((span+tol)/displayPeriod);
            targetGen=std::min(targetGen,whole>1?whole-1:1u);
        }
        if(pll50.locked&&displayPeriod>0){
            if(pll50.spareDisplaySlots(displayPeriod)<=0.0){
                effectiveMultiplier=0;
                lastRejectReason=GenRejectReason::refreshLimited;
                skip=Skip::sourceFast;decision.reason="refresh_limited";
                return Admission::cadence;
            }
            const unsigned pllGen=pll50.targetGeneratedCount(displayPeriod,targetGen);
            targetGen=std::min(targetGen,std::max(1u,pllGen));
        }
        // Reserve room for the first submission as well as the later draws.
        // Rebuild uniform phases when a higher multiplier cannot fit.
        do {
            schedule50.build(last.id,pending.id,now,lastRealPresent,targetReal,expiry,
                             minMidGap,draw,targetGen,nullptr,displayPeriod);
            if(schedule50.count==targetGen && schedule50.hasActiveSlot() &&
               (targetGen==1 || schedule50.currentSlot()->safeDeadlineUs-now >
                decision.estimate+DynamicGpuBudget::kMinSafetyMarginUs)) break;
            schedule50.clear();
        } while(targetGen && --targetGen);
        if(!schedule50.hasActiveSlot()){
            effectiveMultiplier=0;
            lastRejectReason=GenRejectReason::deadlineTooTight;
            skip=Skip::presentPressure;decision.reason="present_pressure";
            return Admission::pressure;
        }
        const auto* slot=schedule50.currentSlot();
        effectiveMultiplier=schedule50.count;
        activePhase=slot->phase;
        lastRejectReason=GenRejectReason::none;
        balancedShift=slot->idealTimeUs-midDue;
        midDelayed=slot->idealTimeUs>midDue;
        midDue=slot->idealTimeUs;
        cutoff=slot->safeDeadlineUs;
        recoveryProbe=(budget50.state==BudgetState::recovering);
        decision.reason=recoveryProbe?"recovery_probe":decision.estimate?"fit":"cold";
        mid=true;realDue=targetReal;
        return Admission::generate;
    }
    Admission scheduleOptional(Us now,Us span,Us targetReal){
        decision.present=budget29.present(now);
        decision.age=sampleEnd?std::max<Us>(0,now-sampleEnd):-1;
        const Us draw=decision.present?decision.present:600;
        // Bound long or mixed input gaps. Charge the draw and spacing once
        // against the real target. No second Present check in the estimator.
        const Us capSpan=(priority40&&span<refreshSpan*9/10)?
            (span-std::max<Us>(draw+300,span/8)):std::min(span*3/4,step);
        const Us limit=pending.arrival+capSpan;
        targetReal=std::max(pending.source,std::min({targetReal,limit,expiry-minMidGap}));
        if(priority40&&!stability41&&displayPeriod>0&&cadence40.count>=3&&
           cadence40.jitter>displayPeriod/2&&cadence40.minSpan<refreshSpan*9/10){
            const Us jitterBound=pending.arrival+std::max<Us>(minMidGap,cadence40.minSpan-draw);
            targetReal=std::max(pending.source,std::min(targetReal,jitterBound));
        }
        if(guardFloor>0){
            const Us guarded=std::max(pending.source,pending.arrival+guardFloor-draw);
            guardAdvance=std::max<Us>(0,targetReal-guarded);
            targetReal=std::min(targetReal,guarded);
        }
        const Us earliest=std::max(now,lastRealPresent+minMidGap);
        if(stability41&&span<refreshSpan*9/10)
            cutoff=std::max(cutoff,std::min(pending.arrival+span*2/3,targetReal-minMidGap-draw));
        cutoff=std::min(cutoff,targetReal-minMidGap-draw);
        if(earliest>=cutoff){
            skip=Skip::presentPressure;decision.reason="present_pressure";
            return Admission::pressure;
        }
        // Aim between real submissions within the original optional window.
        const Us center=lastRealPresent+(targetReal-lastRealPresent)/2;
        const Us due=std::clamp(center,earliest,std::max(earliest,cutoff-250));
        balancedShift=due-midDue;midDelayed=due>midDue;midDue=due;
        const bool fast=paced31&&(stability41||step<=period(60))&&span<=20000&&
                        pending.source-last.source<=20000&&pending.arrival-last.arrival<=20000;
        decision.estimate=fast?budget29.fastEstimate(now):budget29.estimate(now);
        decision.slack=cutoff-now-std::max<Us>(800,decision.estimate+250);
        if(now<budget29.until||decision.slack<=0){
            decision.reason=now<budget29.until?(budget29.gpuOverload()?"gpu_overload":"request_overload"):
                            cutoff-now<=800?"window_floor":"estimate";
            skip=Skip::budget;return Admission::budget;
        }
        recoveryProbe=sampleEnd&&!decision.estimate;
        decision.reason=recoveryProbe?"retry_probe":decision.estimate?"fit":"cold";
        mid=true;realDue=targetReal;
        return Admission::generate;
    }
    // Earlier modes reserve an actual credit before launching optional work.
    // A missing credit is not an interpolation failure.
    void deferForCredit(Us now){
        if(a28)frameBudget={};
        if(a27)recovery27.aborted();
        if(a2)recovery={};
        if(a23)spikeRecovery.clear();
        mid=false;afterMid=false;retry=backoff=0;
        if(!stable)realDue=std::max(now,pending.source);
        creditMissing=true;skip=Skip::credit;
    }
    // A successor must never replace a committed real. Withdraw only
    // optional work, preserving DXGI credit state and the original expiry.
    bool prioritizeReal(Us now,bool queued){
        if(!queued||!a29||!mid||!pending.id||now>=expiry)return false;
        mid=false;retry=backoff=0;
        if(alpha50){schedule50.preemptForReal();lastRejectReason=GenRejectReason::realWaiting;}
        realDue=std::max(now,pending.source);
        return true;
    }
    void dropMid(Us now){
        if(!mid)return;
        pressure(now);mid=false;retry=backoff=0;
        if(alpha50){schedule50.clear();lastRejectReason=(now>=cutoff)?GenRejectReason::deadlineTooTight:GenRejectReason::lateGpu;}
        if(!stable)realDue=std::max(now,pending.source);
    }
    void grant(){creditMissing=false;}
    Kind action(Us now,Id completed,Id rejected=0){
        if(stopped||!pending.id)return Kind::wait;
        if(now>=expiry){if(a23)spikeRecovery.clear();phase.missed=true;pending={};mid=false;afterMid=false;retry=backoff=0;return Kind::expired;}
        // Once the worker has definitively rejected the active result,
        // stop waiting for that ID. A1 keeps its original real slot.
        if(mid&&(now>=cutoff||rejected==pending.id))dropMid(now);
        if(creditMissing||now<retry)return Kind::wait;
        if(a29&&mid&&completed==pending.id&&now>=midDue){
            // A late optional draw must still leave room for the real.
            const Us draw=alpha50?std::max<Us>(250,budget50.estimatePresentCostUs(now)):std::max<Us>(600,budget29.present(now));
            if(now+draw+minMidGap>=realDue)dropMid(now);
        }
        if(mid)return now>=midDue && completed==pending.id?Kind::mid:Kind::wait;
        return now>=realDue?Kind::real:Kind::wait;
    }
    Us sleep(Us now,Id ready=0)const{
        Us until=now+8000;
        if(pending.id){
            until=std::min(until,expiry);
            if(mid)until=std::min(until,cutoff);
            if(!creditMissing){
                Us due=std::max(retry,mid?midDue:realDue);
                if(due>now)until=std::min(until,due);
                else if(!mid||pending.id==ready)until=now;
                // If due but the worker has not finished, its event wakes us.
            }
        }
        return std::clamp<Us>(until-now,150,8000);
    }
    void result(Kind k,Draw r,Us now){
        if(a28&&r!=Draw::ok)frameBudget={};
        if(a2&&r!=Draw::ok)recovery={};
        if(a23&&r!=Draw::ok)spikeRecovery.clear();
        if(a27&&r!=Draw::ok)recovery27.goodReals=0;
        if(r==Draw::credit){creditMissing=true;return;}
        if(r==Draw::drawing){
            backoff=std::clamp(backoff*2,1u,8u);
            // Retry the prepared buffer without another copy or grant.
            // A short first retry leaves room inside a 120+ Hz slot.
            if(a29){
                // At most one retry for optional output. Leave a prepared
                // real intact across retries until expiry or focus loss.
                retry=now+std::clamp<Us>(minMidGap/3,400,1500)*backoff;
                if(k==Kind::mid&&(backoff>1||retry>=cutoff))dropMid(now);
                else if(k==Kind::real)retry=std::min(retry,expiry);
            }else retry=now+(a28?500:1000)*backoff;
            return;
        }
        retry=backoff=0;
        if(r==Draw::late){
            if(k==Kind::mid)dropMid(now);
            else {phase.missed=true;pending={};afterMid=false;}
            return;
        }
        if(k==Kind::mid){
            if(alpha50){
                schedule50.markPresented();
                if(schedule50.hasActiveSlot()){
                    const auto* nextSlot=schedule50.currentSlot();
                    midDue=nextSlot->idealTimeUs;
                    cutoff=nextSlot->safeDeadlineUs;
                    activePhase=nextSlot->phase;
                    mid=true;
                    afterMid=true;
                    return;
                }
            }
            mid=false;afterMid=true;
            // A slow native Present must not slide the real deadline.
            // A new grant is still required for the real.
        }else{
            if(afterMid){failures=0;cool=0;}
            phase.missed=now-realDue>=step/2;
            if(a28&&phase.missed)frameBudget={};
            if(a2){
                if(phase.missed)recovery={};
                else if(recovery.peak)recovery.goodReals=std::min(2u,recovery.goodReals+1);
            }
            if(a23)spikeRecovery.real(!phase.missed);
            if(a27)recovery27.real(!phase.missed);
            last=pending; lastRealPresent=now;pending={};afterMid=false;
        }
    }
};

inline bool compatibleLuid(bool valid,const void* a,const void* b){
    return valid&&std::memcmp(a,b,8)==0;
}
struct Import {
    bool importable,compatible,sample;
    unsigned maxW,maxH;
    bool accepts(unsigned w,unsigned h)const{
        return importable&&compatible&&sample&&w>=64&&h>=64&&w<=maxW&&h<=maxH;
    }
};
inline int memoryIndex(uint32_t image,uint32_t handle,uint32_t local){
    uint32_t mask=image&handle&local;
    for(unsigned i=0;i<32;++i)if(mask&(1u<<i))return int(i);
    return -1;
}
// The worker owns the two shared input slots. A B image becomes reusable
// only after all its D3D writes have been flushed and the key has returned
// to 0 (either by an aborted D3D transaction or a completed Vulkan fence).
// Frame serials do not repeat in a session, even across focus resets.
struct InputCache {
    unsigned front=0;
    Id id=0;
    bool fromCanceled=false;
    // QW-07: track both shared input slots (A & B) with epoch validation so extra phases
    // of the same (A, B) pair reuse both textures without redundant D3D copies/flushes.
    Id slotId[2]{0,0};
    Id slotEpoch[2]{0,0};
    bool slotCanceled[2]{false,false};

    bool hit(Id a)const{return id!=0&&id==a;}
    bool hitSlot(unsigned s,Id frameId,Id epoch)const{
        return s<2&&frameId!=0&&slotId[s]==frameId&&slotEpoch[s]==epoch;
    }
    bool hitPair(Id a,Id b,Id epoch)const{
        return a!=0&&b!=0&&
               ((hitSlot(0,a,epoch)&&hitSlot(1,b,epoch))||
                (hitSlot(1,a,epoch)&&hitSlot(0,b,epoch)));
    }
    bool slotOf(Id frameId,Id epoch,unsigned& outSlot)const{
        for(unsigned s=0;s<2;++s){
            if(hitSlot(s,frameId,epoch)){outSlot=s;return true;}
        }
        return false;
    }
    void publishSlot(unsigned slot,Id frameId,bool canceled,Id epoch){
        if(slot>=2)return;
        slotId[slot]=frameId;
        slotEpoch[slot]=epoch;
        slotCanceled[slot]=canceled;
        front=slot;
        id=frameId;
        fromCanceled=canceled;
    }
    void invalidateSlot(unsigned slot){
        if(slot>=2)return;
        if(id!=0&&slotId[slot]==id){id=0;fromCanceled=false;}
        slotId[slot]=0;
        slotEpoch[slot]=0;
        slotCanceled[slot]=false;
    }
    // GPT-01: publishA/publishB booleans ensure a slot is ONLY stamped when the
    // corresponding shared texture actually contains that source frame ID.
    void publishPair(unsigned slotA,Id idA,bool cancelA,unsigned slotB,Id idB,bool cancelB,Id epoch,
                     bool publishA=true,bool publishB=true){
        if(publishA&&slotA<2){slotId[slotA]=idA;slotEpoch[slotA]=epoch;slotCanceled[slotA]=cancelA;}
        if(publishB&&slotB<2){
            slotId[slotB]=idB;slotEpoch[slotB]=epoch;slotCanceled[slotB]=cancelB;
            front=slotB&1u;
            id=idB;
            fromCanceled=cancelB;
        }
    }
    void publishB(Id b,bool canceled,Id epoch=0){
        const unsigned next=front^1;
        slotId[next]=b;
        slotEpoch[next]=epoch;
        slotCanceled[next]=canceled;
        front=next;
        id=b;
        fromCanceled=canceled;
    }
};
inline bool copyBudget(Us now,Us deadline,Us margin=0){
    return deadline>now && deadline-now>margin;
}
// Counts only application-issued D3D11 image copies: not shader traffic,
// compositor traffic, physical bus bandwidth or allocation size.
struct CopyCounts {
    uint64_t capture=0,input=0,result=0,back=0;
    uint64_t total()const{return capture+input+result+back;}
    double logicalMiBs(uint64_t frameBytes,double seconds)const{
        return seconds>0?double(total())*double(frameBytes)/(1048576.*seconds):0.;
    }
};
struct Keys {
    uint64_t acquire[3],release[3];
    // [A, B, output]. An exact private scaled A is never accessed through
    // the imported image. Omit it from both ownership and key transfers.
    unsigned first;
    explicit Keys(bool cachedA,bool privateA=false,bool cachedB=false):
        acquire{cachedA?0u:1u,cachedB?0u:1u,0},release{0,0,1},first(privateA?1:0){}
    unsigned count()const{return 3-first;}
};
}
